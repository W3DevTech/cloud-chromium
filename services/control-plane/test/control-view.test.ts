import { describe, expect, test } from "bun:test";
import type { CommandEnvelope, Receipt } from "@cloud-chrome/contracts";
import {
  ControlViewService,
  InMemoryStore,
  LeaseService,
  LocalCommandTransport,
  SpaceAuthorizationService,
  SpaceRegistry,
  TaskRegistry,
  type ActionObserver,
  type NativeCommandResult,
  type NativeCommandRuntime
} from "../src";

const SPACE = "space-cv";
const GENERATION = 4;
const OWNER = { subjectId: "owner-1", teamId: "team-1" };
const AGENT = { subjectId: "agent-1", teamId: "team-1" };

interface Gate {
  started: Promise<void>;
  release(result?: NativeCommandResult): void;
  fail(error: Error): void;
}

/** A fake browser runtime that can hold one command in the middle, like a click under way. */
class FakeRuntime implements NativeCommandRuntime {
  readonly effects: string[] = [];
  readonly held = new Map<string, Gate>();
  targets = new Map<string, { x: number; y: number }>();
  nextResult: NativeCommandResult = {};

  hold(requestId: string): Gate {
    let markStarted!: () => void;
    const started = new Promise<void>((resolve) => { markStarted = resolve; });
    let resolve!: (value: NativeCommandResult) => void;
    let reject!: (error: Error) => void;
    const promise = new Promise<NativeCommandResult>((res, rej) => { resolve = res; reject = rej; });
    const gate = {
      started,
      release: (result: NativeCommandResult = {}) => resolve(result),
      fail: (error: Error) => reject(error),
      promise, markStarted
    };
    this.held.set(requestId, gate as unknown as Gate & { promise: Promise<NativeCommandResult>; markStarted(): void });
    return gate;
  }

  runtimeGenerationFor(): number { return GENERATION; }

  async apply(
    command: CommandEnvelope, assertAuthority?: () => void, observer?: ActionObserver
  ): Promise<NativeCommandResult> {
    assertAuthority?.();
    const target = this.targets.get(command.requestId);
    if (target !== undefined) {
      await observer?.targetResolved(target);
      assertAuthority?.();
    }
    const held = this.held.get(command.requestId) as unknown as
      { promise: Promise<NativeCommandResult>; markStarted(): void } | undefined;
    if (held !== undefined) {
      // The effect has begun: from here the action cannot be taken back.
      this.effects.push(command.method + ":" + command.requestId);
      held.markStarted();
      return held.promise;
    }
    if (command.method !== "page.snapshot" && command.method !== "pages.list") {
      this.effects.push(command.method + ":" + command.requestId);
    }
    return this.nextResult;
  }
}

function fixture(options: { nowMs?: () => number; glideWaitMs?: number } = {}) {
  let nowMs = 10_000;
  const clock = options.nowMs ?? (() => nowMs);
  const spaces = new SpaceRegistry();
  const space = spaces.create({
    id: SPACE, teamId: OWNER.teamId, ownerId: OWNER.subjectId, profileRef: "p", location: "cloud",
    runtimeGeneration: GENERATION
  });
  const memberships = new SpaceAuthorizationService(spaces);
  memberships.grantOwner(space, 1);
  memberships.grant({ spaceId: SPACE, subjectId: AGENT.subjectId, teamId: AGENT.teamId, role: "agent", nowMs: 1 }, OWNER);
  const store = new InMemoryStore();
  const leases = new LeaseService(store, memberships);
  const tasks = new TaskRegistry(store);
  const views = new ControlViewService({
    leases, views: store.controlViews, tasks, nowMs: clock, glideWaitMs: options.glideWaitMs ?? 300
  });
  const runtime = new FakeRuntime();
  const transportFor = (principal: typeof OWNER) => new LocalCommandTransport(leases, principal, {
    nativeRuntime: runtime, tasks, nowMs: clock, controlView: views
  });
  const grant = (principal: typeof OWNER, holder: "human" | "agent") => leases.grant({
    spaceId: SPACE, principalId: principal.subjectId, holder, runtimeGeneration: GENERATION,
    nowMs: clock(), ttlMs: 600_000
  }, OWNER);
  let counter = 0;
  const command = (
    epoch: number, method: string, params: unknown = {}, extra: Partial<CommandEnvelope> = {}
  ): CommandEnvelope => ({
    protocolVersion: "v1", requestId: extra.requestId ?? `req-${++counter}`, spaceId: SPACE, pageId: "page-1",
    expectedEpoch: epoch, expectedRuntimeGeneration: GENERATION, method, params,
    deadlineMs: clock() + 30_000, ...extra
  });
  return {
    leases, views, tasks, runtime, grant, command, agent: transportFor(AGENT), owner: transportFor(OWNER),
    advance: (ms: number) => { nowMs += ms; }
  };
}

const button = (name: string) => ({ selector: { kind: "role", role: "button", name } });

async function takeOver(f: ReturnType<typeof fixture>): Promise<void> {
  f.views.requestTakeover(SPACE);
  expect(await f.views.waitForDrain(SPACE, 1_000)).toBe(true);
  f.grant(OWNER, "human");
  f.views.completeTakeover(SPACE);
}

describe("agent actions carry what the control view shows", () => {
  test("a click shows its task name, label and position, and stays out of the receipt", async () => {
    const f = fixture();
    f.grant(OWNER, "human");
    const lease = f.grant(AGENT, "agent");
    const created = await f.agent.send(f.command(lease.epoch, "task.create", { name: "  Book a\nflight " }, { pageId: undefined }));
    expect(created.status).toBe("applied");
    const task = (created.result as { task: { id: string; name: string } }).task;
    expect(task.name).toBe("Book a flight");

    f.runtime.targets.set("click-1", { x: 120, y: 48 });
    const gate = f.runtime.hold("click-1");
    const pending = f.agent.send(f.command(lease.epoch, "page.click", button("Continue"),
      { requestId: "click-1", taskId: task.id }));
    await gate.started;
    const during = f.views.get(SPACE);
    expect(during).toMatchObject({
      phase: "agent", taskId: task.id, taskName: "Book a flight", inFlight: 1,
      action: { actionId: "click-1", kind: "click", label: "Clicking Continue", position: { x: 120, y: 48 } }
    });
    gate.release();
    const receipt = await pending;
    expect(receipt.status).toBe("applied");
    expect(JSON.stringify(receipt)).not.toContain("Continue");
    expect(f.views.get(SPACE)).toMatchObject({ inFlight: 0, action: { actionId: "click-1", outcome: "applied" } });
  });

  test("a coordinate click and a fill never put the typed value into the view", async () => {
    const f = fixture();
    f.grant(OWNER, "human");
    const lease = f.grant(AGENT, "agent");
    const secret = "correct-horse-battery-staple";
    await f.agent.send(f.command(lease.epoch, "page.fill",
      { selector: { kind: "role", role: "textbox", name: "Password" }, value: secret }));
    expect(f.views.get(SPACE).action?.label).toBe("Typing in Password");
    expect(JSON.stringify(f.views.get(SPACE))).not.toContain(secret);
    await f.agent.send(f.command(lease.epoch, "page.mouse_click", { x: 7, y: 9 }));
    expect(f.views.get(SPACE).action).toMatchObject({ kind: "click", position: { x: 7, y: 9 } });
  });

  test("the person's own commands are not shown as agent actions", async () => {
    const f = fixture();
    const lease = f.grant(OWNER, "human");
    await f.owner.send(f.command(lease.epoch, "page.click", button("Mine")));
    expect(f.views.get(SPACE)).toMatchObject({ phase: "none", inFlight: 0 });
    expect(f.views.get(SPACE).action).toBeUndefined();
  });

  test("a frame snapshot lets the next click name its target", async () => {
    const f = fixture();
    f.grant(OWNER, "human");
    const lease = f.grant(AGENT, "agent");
    f.runtime.nextResult = { result: { nodes: [{ ref: "r7", role: "button", label: "Place\u202e order" }], truncated: false } };
    await f.agent.send(f.command(lease.epoch, "page.frame_snapshot", { selector: "#f" }));
    f.runtime.nextResult = {};
    await f.agent.send(f.command(lease.epoch, "page.frame_click", { ref: "r7" }));
    expect(f.views.get(SPACE).action?.label).toBe("Clicking Place order");
  });
});

describe("takeover", () => {
  test("with nothing under way the agent is refused at once and the person is in control after the lease moves", async () => {
    const f = fixture();
    f.grant(OWNER, "human");
    const lease = f.grant(AGENT, "agent");
    f.views.requestTakeover(SPACE);
    const refused = await f.agent.send(f.command(lease.epoch, "page.click", button("Pay")));
    expect(refused).toMatchObject({
      status: "failed", errorCode: "LEASE_STALE",
      refusal: { reason: "takeover_pending", retryable: true }
    });
    expect(f.runtime.effects).toEqual([]);
    expect(f.views.get(SPACE).phase).toBe("takeover_requested");
    // The bar must not say the person is in control while the lease is still the agent's.
    expect(f.views.completeTakeover(SPACE).phase).toBe("takeover_requested");
    f.grant(OWNER, "human");
    expect(f.views.completeTakeover(SPACE)).toMatchObject({ phase: "person", clickWasInFlight: false });
  });

  test("a click already under way finishes, the agent hears it applied, and the person is told", async () => {
    const f = fixture();
    f.grant(OWNER, "human");
    const lease = f.grant(AGENT, "agent");
    const gate = f.runtime.hold("click-a");
    const clicking = f.agent.send(f.command(lease.epoch, "page.click", button("Continue"), { requestId: "click-a" }));
    await gate.started;

    const requested = f.views.requestTakeover(SPACE);
    expect(requested).toMatchObject({ phase: "click_in_flight", clickWasInFlight: true, inFlight: 1 });
    // The agent cannot start the next thing, and the person is not yet in control.
    expect(await f.agent.send(f.command(lease.epoch, "page.fill", { selector: "#a", value: "x" })))
      .toMatchObject({ status: "failed", refusal: { reason: "takeover_pending" } });
    expect(await f.views.waitForDrain(SPACE, 20)).toBe(false);
    expect(f.views.completeTakeover(SPACE).phase).toBe("click_in_flight");

    const drained = f.views.waitForDrain(SPACE, 1_000);
    gate.release();
    expect((await clicking).status).toBe("applied");
    expect(await drained).toBe(true);
    expect(f.views.get(SPACE)).toMatchObject({ phase: "takeover_requested", clickWasInFlight: true, inFlight: 0 });

    f.grant(OWNER, "human");
    expect(f.views.completeTakeover(SPACE)).toMatchObject({ phase: "person", clickWasInFlight: true });
    expect(f.runtime.effects).toEqual(["page.click:click-a"]);
  });

  test("no agent action lands while the person is in control, whatever epoch it carries", async () => {
    const f = fixture();
    f.grant(OWNER, "human");
    const lease = f.grant(AGENT, "agent");
    await takeOver(f);
    const effectsBefore = f.runtime.effects.length;
    for (const method of ["page.click", "page.fill", "page.goto", "page.key_press", "page.mouse_click", "page.frame_click"]) {
      for (const epoch of [lease.epoch, lease.epoch + 1, lease.epoch + 2]) {
        const receipt = await f.agent.send(f.command(epoch, method, { selector: "#a", value: "x", url: "https://e.test", key: "a", x: 1, y: 1, ref: "r" }));
        expect(receipt.status).toBe("failed");
        expect(receipt.refusal?.reason).toBe("person_in_control");
        expect(receipt.errorCode).toBe("NOT_AUTHORIZED");
      }
    }
    expect(f.runtime.effects.length).toBe(effectsBefore);
    // The person keeps their own commands.
    const ownerLease = f.leases.get(SPACE)!;
    expect((await f.owner.send(f.command(ownerLease.epoch, "page.click", button("Mine")))).status).toBe("applied");
  });

  test("a takeover that fails to move the lease lets the agent carry on", async () => {
    const f = fixture();
    f.grant(OWNER, "human");
    const lease = f.grant(AGENT, "agent");
    f.views.requestTakeover(SPACE);
    f.views.cancelTakeover(SPACE);
    expect((await f.agent.send(f.command(lease.epoch, "page.click", button("Go")))).status).toBe("applied");
  });

  test("an old-style takeover straight through the lease still shows the person in control", async () => {
    const f = fixture();
    f.grant(OWNER, "human");
    const lease = f.grant(AGENT, "agent");
    f.grant(OWNER, "human");
    expect(f.views.get(SPACE).phase).toBe("person");
    const refused = await f.agent.send(f.command(lease.epoch, "page.click", button("Go")));
    expect(refused.refusal?.reason).toBe("person_in_control");
  });
});

describe("hand back", () => {
  async function handedBack() {
    const f = fixture();
    f.grant(OWNER, "human");
    const first = f.grant(AGENT, "agent");
    await takeOver(f);
    const back = f.grant(AGENT, "agent");
    return { f, first, back };
  }

  test("the agent must look at the page again before it acts, and is told how", async () => {
    const { f, first, back } = await handedBack();
    expect(f.views.get(SPACE)).toMatchObject({ phase: "handed_back", snapshotRequired: true, leaseEpoch: back.epoch });
    const effects = f.runtime.effects.length;
    // With the old epoch and with the new one: the same clear error, and the new epoch is named.
    for (const epoch of [first.epoch, back.epoch]) {
      const receipt = await f.agent.send(f.command(epoch, "page.click", button("Continue")));
      expect(receipt).toMatchObject({
        status: "failed", errorCode: "LEASE_STALE",
        refusal: { reason: "snapshot_required", currentEpoch: back.epoch, retryable: true }
      });
      expect(receipt.refusal?.nextStep).toContain("snapshot");
    }
    expect(f.runtime.effects.length).toBe(effects);
    expect(f.views.get(SPACE).phase).toBe("handed_back");
  });

  test("a snapshot with the current epoch clears the requirement; a failed one does not", async () => {
    const { f, back } = await handedBack();
    const stale = await f.agent.send(f.command(back.epoch - 2, "page.snapshot"));
    expect(stale.refusal?.reason).toBe("snapshot_required");
    expect(f.views.get(SPACE).phase).toBe("handed_back");

    const gate = f.runtime.hold("snap-fail");
    const failing = f.agent.send(f.command(back.epoch, "page.snapshot", {}, { requestId: "snap-fail" }));
    await gate.started;
    gate.fail(new Error("target closed"));
    expect((await failing).status).toBe("failed");
    expect(f.views.get(SPACE)).toMatchObject({ phase: "handed_back", snapshotRequired: true });

    expect((await f.agent.send(f.command(back.epoch, "page.snapshot"))).status).toBe("applied");
    expect(f.views.get(SPACE)).toMatchObject({ phase: "agent", snapshotRequired: false });
    expect((await f.agent.send(f.command(back.epoch, "page.click", button("Continue")))).status).toBe("applied");
  });

  test("a screenshot counts as looking, and reads never need a snapshot", async () => {
    const { f, back } = await handedBack();
    expect((await f.agent.send(f.command(back.epoch, "pages.list", {}, { pageId: undefined }))).status).toBe("applied");
    expect(f.views.get(SPACE).phase).toBe("handed_back");
    expect((await f.agent.send(f.command(back.epoch, "page.screenshot"))).status).toBe("applied");
    expect(f.views.get(SPACE).phase).toBe("agent");
  });

  test("the person can take over again before the agent has looked", async () => {
    const { f, back } = await handedBack();
    await takeOver(f);
    expect(f.views.get(SPACE).phase).toBe("person");
    const refused = await f.agent.send(f.command(back.epoch, "page.snapshot"));
    expect(refused.refusal?.reason).toBe("person_in_control");
  });

  test("a refusal is not remembered: the same request id works after the agent looked", async () => {
    const { f, back } = await handedBack();
    const click = f.command(back.epoch, "page.click", button("Continue"), { requestId: "retry-me" });
    expect((await f.agent.send(click)).refusal?.reason).toBe("snapshot_required");
    await f.agent.send(f.command(back.epoch, "page.snapshot"));
    expect((await f.agent.send(click)).status).toBe("applied");
  });
});

describe("animation never holds back an agent nobody watches", () => {
  const timed = async (run: () => Promise<Receipt>) => {
    const start = performance.now();
    const receipt = await run();
    return { receipt, ms: performance.now() - start };
  };

  test("no window reported, or a hidden one: the click does not wait", async () => {
    const f = fixture({ glideWaitMs: 400 });
    f.grant(OWNER, "human");
    const lease = f.grant(AGENT, "agent");
    f.runtime.targets.set("c1", { x: 1, y: 1 });
    const none = await timed(() => f.agent.send(f.command(lease.epoch, "page.click", button("Go"), { requestId: "c1" })));
    expect(none.receipt.status).toBe("applied");
    expect(none.ms).toBeLessThan(150);

    f.views.report(SPACE, { watching: false });
    f.runtime.targets.set("c2", { x: 1, y: 1 });
    const hidden = await timed(() => f.agent.send(f.command(lease.epoch, "page.click", button("Go"), { requestId: "c2" })));
    expect(hidden.ms).toBeLessThan(150);
    expect(f.views.isWatched(SPACE)).toBe(false);
  });

  test("a visible window makes the click wait for the cursor, but never longer than the limit", async () => {
    const f = fixture({ glideWaitMs: 250 });
    f.grant(OWNER, "human");
    const lease = f.grant(AGENT, "agent");
    f.views.report(SPACE, { watching: true });
    f.runtime.targets.set("c1", { x: 5, y: 6 });
    const slow = await timed(() => f.agent.send(f.command(lease.epoch, "page.click", button("Go"), { requestId: "c1" })));
    expect(slow.receipt.status).toBe("applied");
    expect(slow.ms).toBeGreaterThanOrEqual(200);
    expect(slow.ms).toBeLessThan(900);

    f.runtime.targets.set("c2", { x: 5, y: 6 });
    const pending = timed(() => f.agent.send(f.command(lease.epoch, "page.click", button("Go"), { requestId: "c2" })));
    await Bun.sleep(30);
    f.views.report(SPACE, { presentedActionId: "c2" });
    const prompt = await pending;
    expect(prompt.receipt.status).toBe("applied");
    expect(prompt.ms).toBeLessThan(200);
  });

  test("reduced motion means no wait, and a window that stops reporting stops counting", async () => {
    let now = 50_000;
    const f = fixture({ nowMs: () => now, glideWaitMs: 400 });
    f.grant(OWNER, "human");
    const lease = f.grant(AGENT, "agent");
    f.views.report(SPACE, { watching: true, reducedMotion: true });
    f.runtime.targets.set("c1", { x: 1, y: 1 });
    expect((await timed(() => f.agent.send(f.command(lease.epoch, "page.click", button("Go"), { requestId: "c1" })))).ms)
      .toBeLessThan(150);

    f.views.report(SPACE, { watching: true, reducedMotion: false });
    expect(f.views.isWatched(SPACE)).toBe(true);
    now += 60_000;
    expect(f.views.isWatched(SPACE)).toBe(false);
    f.runtime.targets.set("c2", { x: 1, y: 1 });
    expect((await timed(() => f.agent.send(f.command(lease.epoch, "page.click", button("Go"), { requestId: "c2" })))).ms)
      .toBeLessThan(150);
  });

  test("a takeover during the glide stops the click before it has any effect", async () => {
    const f = fixture({ glideWaitMs: 2_000 });
    f.grant(OWNER, "human");
    const lease = f.grant(AGENT, "agent");
    f.views.report(SPACE, { watching: true });
    f.runtime.targets.set("c1", { x: 1, y: 1 });
    const clicking = f.agent.send(f.command(lease.epoch, "page.click", button("Pay now"), { requestId: "c1" }));
    await Bun.sleep(30);
    expect(f.views.get(SPACE).action?.position).toEqual({ x: 1, y: 1 });
    f.views.requestTakeover(SPACE);
    f.views.report(SPACE, { presentedActionId: "c1" });
    const receipt = await clicking;
    expect(receipt).toMatchObject({ status: "failed", refusal: { reason: "takeover_pending" } });
    expect(f.runtime.effects).toEqual([]);
    expect(await f.views.waitForDrain(SPACE, 200)).toBe(true);
  });
});

describe("watching the view", () => {
  test("waitForChange answers at once with something newer and otherwise waits for a change", async () => {
    const f = fixture();
    f.grant(OWNER, "human");
    const lease = f.grant(AGENT, "agent");
    const now = f.views.get(SPACE);
    expect((await f.views.waitForChange(SPACE, now.sequence - 1, 5_000)).sequence).toBe(now.sequence);
    const waiting = f.views.waitForChange(SPACE, now.sequence, 5_000);
    await Bun.sleep(10);
    f.views.requestTakeover(SPACE);
    const changed = await waiting;
    expect(changed.phase).toBe("takeover_requested");
    expect(changed.sequence).toBeGreaterThan(now.sequence);
    const timedOut = await f.views.waitForChange(SPACE, changed.sequence, 30);
    expect(timedOut.sequence).toBe(changed.sequence);
    void lease;
  });

  test("views survive a restart as the lease says, and a half-done takeover does not", async () => {
    const f = fixture();
    f.grant(OWNER, "human");
    f.grant(AGENT, "agent");
    f.views.requestTakeover(SPACE);
    const saved = f.views.snapshot();
    expect(saved[0]?.phase).toBe("takeover_requested");
    const store = new InMemoryStore();
    store.leases.set(SPACE, f.leases.get(SPACE)!);
    store.controlViews.set(SPACE, saved[0]!);
    const restarted = new ControlViewService({ leases: new LeaseService(store), views: store.controlViews });
    // The takeover never reached the lease, so the agent is still the holder.
    expect(restarted.get(SPACE).phase).toBe("agent");
  });
});
