import { describe, expect, test } from "bun:test";
import { DeterministicTestProvider } from "@cloud-chrome/identity";
import type { CommandEnvelope, ControlView } from "@cloud-chrome/contracts";
import { SpaceAuthorizationService } from "../src/authorization";
import { SpaceAclService } from "../src/auth/space_acl";
import { ProductGateway } from "../src/auth/product-gateway";
import { LeaseService } from "../src/leases";
import { InMemoryStore } from "../src/store";
import { SpaceRegistry } from "../src/spaces";
import { TaskRegistry } from "../src/tasks";
import { NativeControlAckRegistry } from "../src/native-control-ack";
import type { ActionObserver, NativeCommandResult } from "../src/local-command-transport";

const ISSUER = "https://issuer.test";
const AGENT_SUBJECT = ISSUER + "#agent-a";
const OWNER = { subjectId: "owner-a", teamId: "team-a" };
const SPACE_ID = "space-gw";
const GENERATION = 3;
const BRIDGE = "test-native-bridge-token";
const NATIVE = {
  localSpaceId: "local-a", profileRef: "native-profile-a", nativeInstanceId: "browser-process-a"
};

type Mode = "native" | "cloud";

async function setup(mode: Mode) {
  const nowMs = 1_000;
  const provider = new DeterministicTestProvider({ nowMs });
  provider.capabilities.issuer = ISSUER;
  const signIn = async (subjectId: string) => {
    const login = provider.beginLogin({ redirectUri: "cloud-chrome://login" });
    const code = provider.approveLogin({ flowId: login.flowId, subjectId });
    return provider.completeLogin({
      flowId: login.flowId, state: login.state, redirectUri: "cloud-chrome://login", code
    });
  };
  const ownerSession = await signIn(OWNER.subjectId);
  const agentSession = await signIn(AGENT_SUBJECT);

  const spaces = new SpaceRegistry();
  const space = spaces.create({
    id: SPACE_ID, teamId: OWNER.teamId, ownerId: OWNER.subjectId, profileRef: "worker-profile-a",
    location: mode === "native" ? "local" : "cloud", runtimeGeneration: GENERATION
  });
  const memberships = new SpaceAuthorizationService(spaces);
  memberships.grantOwner(space, nowMs);
  memberships.grant({
    spaceId: SPACE_ID, subjectId: AGENT_SUBJECT, teamId: OWNER.teamId, role: "agent", nowMs
  }, OWNER);
  const store = new InMemoryStore();
  const leases = new LeaseService(store, memberships);
  leases.grant({
    spaceId: SPACE_ID, principalId: OWNER.subjectId, holder: "human",
    runtimeGeneration: GENERATION, nowMs, ttlMs: 600_000
  }, OWNER);

  // The cloud-style runtime stands in for the worker's Chromium.
  const effects: string[] = [];
  const held = new Map<string, { started: () => void; promise: Promise<NativeCommandResult> }>();
  const runtime = {
    runtimeGenerationFor: (spaceId: string) => spaceId === SPACE_ID ? GENERATION : undefined,
    apply: async (command: CommandEnvelope, assertAuthority?: () => void, observer?: ActionObserver) => {
      assertAuthority?.();
      if (command.method === "page.click") {
        await observer?.targetResolved({ x: 40, y: 60, viewportWidth: 800, viewportHeight: 600 });
        assertAuthority?.();
      }
      const gate = held.get(command.requestId);
      if (gate !== undefined) {
        effects.push(command.method + ":" + command.requestId);
        gate.started();
        return gate.promise;
      }
      if (command.method !== "pages.list" && command.method !== "page.snapshot") {
        effects.push(command.method + ":" + command.requestId);
      }
      return { result: command.method === "pages.list" ? { pages: [] } : {} };
    }
  };
  const hold = (requestId: string) => {
    let started!: () => void;
    let release!: () => void;
    const startedPromise = new Promise<void>((resolve) => { started = resolve; });
    const promise = new Promise<NativeCommandResult>((resolve) => { release = () => resolve({}); });
    held.set(requestId, { started, promise });
    return { started: startedPromise, release };
  };

  const nativeControl = new NativeControlAckRegistry();
  const clock = { now: nowMs };
  const gateway = new ProductGateway(
    provider, new SpaceAclService(memberships), leases, mode === "cloud" ? runtime : undefined,
    () => clock.now, {
      memberships, leaseTtlMs: 600_000, tasks: new TaskRegistry(store), owner: OWNER,
      ...(mode === "native" ? { nativeControl, nativeBridgeToken: BRIDGE } : {}),
      takeoverDrainWaitMs: 60
    }
  );
  const post = async (path: string, body: Record<string, unknown>, who: "owner" | "agent" = "owner") => {
    const response = await gateway.handle(path, new Request("https://worker.test" + path, {
      method: "POST",
      headers: {
        authorization: "Bearer " + (who === "owner" ? ownerSession : agentSession).sessionId,
        "x-cloud-chrome-native-bridge": BRIDGE, "content-type": "application/json"
      },
      body: JSON.stringify(body)
    }), body);
    return { status: response.status, body: await response.json() as Record<string, any> };
  };

  let channelToken = "";
  if (mode === "native") {
    const bind = await post("/product/native-spaces/bind", {
      spaceId: SPACE_ID, ...NATIVE, profileRef: NATIVE.profileRef, expectedChannelToken: "",
      runtimeGeneration: GENERATION
    });
    expect(bind.status).toBe(201);
    channelToken = bind.body.channelToken as string;
  }
  const profile = () => ({ channelToken, ...NATIVE });

  /** The browser process: applies lease transitions it is given and acknowledges them. */
  const browserAcknowledges = async (transitionId: string) => {
    for (let attempt = 0; attempt < 200; attempt++) {
      const pending = await post("/product/native-spaces/pending", profile());
      if ((pending.body.transitions as { transitionId: string }[]).some((t) => t.transitionId === transitionId)) {
        return post("/product/native-spaces/ack", { ...profile(), transitionId });
      }
      await Bun.sleep(2);
    }
    throw new Error("the browser never saw transition " + transitionId);
  };
  /** The browser process: takes the next queued command. */
  const browserTakes = async (): Promise<{ requestId: string; command: CommandEnvelope }> => {
    for (let attempt = 0; attempt < 200; attempt++) {
      const next = await post("/product/native-spaces/commands/next", profile());
      if (next.body.command !== null) return next.body.command;
      await Bun.sleep(2);
    }
    throw new Error("the browser was given no command");
  };
  const browserReports = (requestId: string, extra: Record<string, unknown> = {}) =>
    post("/product/native-spaces/commands/result", {
      ...profile(), requestId, result: { result: {}, ...extra }
    });

  const control = async (operation: string, extra: Record<string, unknown> = {}) => {
    const lease = leases.get(SPACE_ID)!;
    const body = {
      spaceId: SPACE_ID, operation, expectedEpoch: lease.epoch, expectedRuntimeGeneration: GENERATION,
      transitionId: `${operation}-${lease.epoch}`, ...extra
    };
    const request = post("/product/control", body);
    return { body, request, transitionId: body.transitionId };
  };
  const view = async (extra: Record<string, unknown> = {}) =>
    (await post("/product/control/view", { spaceId: SPACE_ID, ...extra })).body.controlView as ControlView;
  const agentCommand = (method: string, params: unknown = {}, extra: Partial<CommandEnvelope> = {}) => {
    const lease = leases.get(SPACE_ID)!;
    return {
      protocolVersion: "v1", requestId: crypto.randomUUID(), spaceId: SPACE_ID, pageId: "page-1",
      expectedEpoch: lease.epoch, expectedRuntimeGeneration: GENERATION, method, params,
      deadlineMs: clock.now + 30_000, ...extra
    } as Record<string, unknown>;
  };

  /** Owner delegates to the agent; for a paired browser, the browser acknowledges. */
  const delegate = async () => {
    const delegating = await control("delegate", { subjectId: AGENT_SUBJECT });
    if (mode === "native") await browserAcknowledges(delegating.transitionId);
    const done = await delegating.request;
    expect(done.status).toBe(200);
    return done.body;
  };

  return {
    mode, leases, post, view, control, delegate, agentCommand, browserTakes, browserReports,
    browserAcknowledges, hold, effects, store, gateway, clock
  };
}

for (const mode of ["native", "cloud"] as const) {
  describe(`${mode === "native" ? "local (paired browser)" : "cloud-style (worker runtime)"} Space control journey`, () => {
    test("the agent fills a form, the person takes over mid-click, finishes a step, hands back, and the agent must look again", async () => {
      const t = await setup(mode);
      const sendAgent = (command: Record<string, unknown>) => t.post("/product/commands", command, "agent");
      const agentApplies = async (method: string, params: unknown, extra: Partial<CommandEnvelope> = {}) => {
        const command = t.agentCommand(method, params, extra);
        if (mode === "native" && !method.startsWith("task.")) {
          const sending = sendAgent(command);
          const delivered = await t.browserTakes();
          expect(delivered.command.method).toBe(method);
          await t.browserReports(delivered.requestId);
          return (await sending).body;
        }
        return (await sendAgent(command)).body;
      };

      // 1. The person delegates; the agent opens a named Task and fills the form.
      const delegated = await t.delegate();
      expect(delegated).toMatchObject({ holder: "agent", controlView: { phase: "agent", agentPrincipalId: AGENT_SUBJECT } });
      const created = await agentApplies("task.create", { name: "Book the 9am train" }, { pageId: undefined });
      expect(created.status).toBe("applied");
      const taskId = created.result.task.id as string;
      expect(await agentApplies("page.fill", { selector: { kind: "role", role: "textbox", name: "Passenger name" }, value: "A. Traveller" }, { taskId }))
        .toMatchObject({ status: "applied" });
      expect(await t.view()).toMatchObject({
        phase: "agent", taskName: "Book the 9am train", taskId,
        action: { kind: "type", label: "Typing in Passenger name", outcome: "applied" }
      });
      expect(JSON.stringify(await t.view())).not.toContain("A. Traveller");

      // 2. A click is under way when the person presses Take over.
      const clickId = "click-continue";
      const clickGate = mode === "cloud" ? t.hold(clickId) : undefined;
      const clickCommand = t.agentCommand("page.click", { selector: { kind: "role", role: "button", name: "Continue" } },
        { requestId: clickId, taskId });
      const clicking = sendAgent(clickCommand);
      let delivered: { requestId: string } | undefined;
      if (mode === "native") delivered = await t.browserTakes(); else await clickGate!.started;
      if (mode === "cloud") {
        // The runtime told the control plane where the click lands.
        expect((await t.view()).action).toMatchObject({ position: { x: 40, y: 60, viewportWidth: 800, viewportHeight: 600 } });
      }

      const firstTakeover = await t.control("takeover");
      const waiting = await firstTakeover.request;
      expect(waiting.status).toBe(202);
      expect(waiting.body).toMatchObject({
        status: "pending", controlView: { phase: "click_in_flight", clickWasInFlight: true, inFlight: 1 }
      });
      // New agent actions are already refused, with the reason.
      const refusedWhilePending = (await sendAgent(t.agentCommand("page.fill", { selector: "#x", value: "y" }, { taskId }))).body;
      expect(refusedWhilePending).toMatchObject({
        status: "failed", errorCode: "LEASE_STALE", refusal: { reason: "takeover_pending" }
      });

      // 3. The click finishes; the agent hears that it applied. Only then is the person in control.
      if (mode === "native") {
        // The browser says where the click landed; a forged target is dropped, never echoed to the agent.
        await t.browserReports(delivered!.requestId, { target: { x: 33, y: 44 } });
      } else clickGate!.release();
      const clickReceipt = (await clicking).body;
      expect(clickReceipt).toMatchObject({ status: "applied" });
      expect(JSON.stringify(clickReceipt)).not.toContain("target");
      if (mode === "native") expect((await t.view()).action?.position).toEqual({ x: 33, y: 44 });
      const retry = await t.control("takeover", { transitionId: firstTakeover.transitionId, expectedEpoch: firstTakeover.body.expectedEpoch });
      if (mode === "native") {
        // The lease moved, but the bar may not say "you are in control" before the browser acknowledged it.
        for (let i = 0; i < 100 && t.leases.get(SPACE_ID)!.holder !== "human"; i++) await Bun.sleep(2);
        expect(await t.view()).toMatchObject({ phase: "takeover_requested", clickWasInFlight: true });
        expect((await t.browserAcknowledges(firstTakeover.transitionId)).status).toBe(200);
      }
      const takenOver = await retry.request;
      expect(takenOver.status).toBe(200);
      expect(takenOver.body).toMatchObject({
        holder: "human", controlView: { phase: "person", clickWasInFlight: true, inFlight: 0, pausedTaskIds: [taskId] }
      });
      expect(t.store.tasks.get(taskId)?.state).toBe("interrupted");

      // 4. While the person is in control nothing from the agent lands.
      const effectsBefore = t.effects.length;
      for (const method of ["page.click", "page.fill", "page.goto", "page.snapshot"]) {
        const refused = (await sendAgent(t.agentCommand(method, { selector: "#x", value: "z", url: "https://e.test" }, { taskId }))).body;
        expect(refused).toMatchObject({ status: "failed", refusal: { reason: "person_in_control" } });
      }
      expect(t.effects.length).toBe(effectsBefore);

      // 5. The person finishes a step of their own, then hands back.
      const owner = t.leases.get(SPACE_ID)!;
      expect(owner).toMatchObject({ holder: "human", principalId: OWNER.subjectId });
      const handback = await t.control("handback");
      if (mode === "native") await t.browserAcknowledges(handback.transitionId);
      const handed = await handback.request;
      expect(handed.status).toBe(200);
      expect(handed.body).toMatchObject({
        holder: "agent", principalId: AGENT_SUBJECT,
        controlView: { phase: "handed_back", snapshotRequired: true, pausedTaskIds: [] }
      });
      expect(t.store.tasks.get(taskId)?.state).toBe("active");

      // 6. The agent has to look first: a click is refused, naming the epoch to use.
      const newEpoch = handed.body.epoch as number;
      const tooSoon = (await sendAgent(t.agentCommand("page.click", { selector: "#x" }, { taskId }))).body;
      expect(tooSoon).toMatchObject({
        status: "failed", errorCode: "LEASE_STALE",
        refusal: { reason: "snapshot_required", currentEpoch: newEpoch }
      });
      const oldEpoch = (await sendAgent(t.agentCommand("page.click", { selector: "#x" }, { taskId, expectedEpoch: newEpoch - 2 }))).body;
      expect(oldEpoch.refusal).toMatchObject({ reason: "snapshot_required", currentEpoch: newEpoch });
      expect(t.effects.length).toBe(effectsBefore);

      expect(await agentApplies("page.snapshot", {}, { taskId })).toMatchObject({ status: "applied" });
      expect(await t.view()).toMatchObject({ phase: "agent", snapshotRequired: false });
      expect(await agentApplies("page.click", { selector: { kind: "role", role: "button", name: "Pay" } }, { taskId }))
        .toMatchObject({ status: "applied" });
      expect(await t.view()).toMatchObject({ action: { label: "Clicking Pay" } });
    });

    test("only web addresses can be opened: an address is not a way to run a script", async () => {
      const t = await setup(mode);
      await t.delegate();
      for (const url of ["javascript:alert(1)", "\tjava\nscript:alert(1)", "data:text/html,x", "file:///etc/passwd", "chrome://settings", "x", 7]) {
        for (const method of ["page.goto", "pages.create"]) {
          expect((await t.post("/product/commands", t.agentCommand(method, { url }), "agent")).status, method + " " + url).toBe(400);
        }
      }
      // A paired browser would only queue these.
      for (const url of mode === "cloud" ? ["https://example.com/", "about:blank"] : []) {
        expect((await t.post("/product/commands", t.agentCommand("pages.create", { url }), "agent")).status).not.toBe(400);
      }
    });

    if (mode === "native") {
      test("element commands are refused as unsupported instead of being queued for the paired browser", async () => {
        const t = await setup(mode);
        await t.delegate();
        const refused = (await t.post("/product/commands",
          t.agentCommand("page.element_click", { target: { selector: "#x" } }), "agent")).body;
        expect(refused).toMatchObject({ status: "failed", failure: { reason: "unsupported_runtime" } });
        const evaluate = await t.post("/product/commands", t.agentCommand("page.evaluate", { expression: "1" }), "agent");
        expect(evaluate.status).toBe(400);
      });
    }

    test("Stop ends the session: the Task is cancelled and the person keeps the browser", async () => {
      const t = await setup(mode);
      await t.delegate();
      const stopping = await t.control("stop");
      if (mode === "native") await t.browserAcknowledges(stopping.transitionId);
      const stopped = await stopping.request;
      expect(stopped.status).toBe(200);
      expect(stopped.body).toMatchObject({ holder: "human", controlView: { phase: "none" } });
      const refused = (await t.post("/product/commands", t.agentCommand("page.click", { selector: "#x" }), "agent")).body;
      expect(refused.status).toBe("failed");
      expect(["NOT_AUTHORIZED", "LEASE_STALE"]).toContain(refused.errorCode);
    });

    test("a takeover that cannot be applied leaves the agent working", async () => {
      const t = await setup(mode);
      await t.delegate();
      const stale = await t.post("/product/control", {
        spaceId: SPACE_ID, operation: "takeover", expectedEpoch: 999, expectedRuntimeGeneration: GENERATION,
        transitionId: "takeover-stale"
      });
      expect(stale.status).toBe(409);
      expect((await t.view()).phase).toBe("agent");
      const command = t.agentCommand("page.click", { selector: "#x" });
      if (mode === "native") {
        const sending = t.post("/product/commands", command, "agent");
        const delivered = await t.browserTakes();
        await t.browserReports(delivered.requestId);
        expect((await sending).body.status).toBe("applied");
      } else {
        expect((await t.post("/product/commands", command, "agent")).body.status).toBe("applied");
      }
    });

    test("handing back with no agent session, or before taking over, is refused", async () => {
      const t = await setup(mode);
      const nothing = await t.control("handback");
      expect((await nothing.request).status).toBe(400);
      await t.delegate();
      const early = await t.control("handback");
      expect((await early.request).status).toBe(409);
      expect((await t.view()).phase).toBe("agent");
    });

    test("only a member can read the view; an unrelated session cannot", async () => {
      const t = await setup(mode);
      const stranger = await t.post("/product/control/view", { spaceId: "no-such-space" });
      expect(stranger.status).toBeGreaterThanOrEqual(400);
    });
  });
}

describe("native results", () => {
  test("a result target that is not a point is ignored", async () => {
    const t = await setup("native");
    await t.delegate();
    const sending = t.post("/product/commands", t.agentCommand("page.click", { selector: "#x" }), "agent");
    const delivered = await t.browserTakes();
    await t.browserReports(delivered.requestId, { target: { x: "left", y: null } });
    expect((await sending).body.status).toBe("applied");
    expect((await t.view()).action?.position).toBeUndefined();
  });
});

describe("worker credentials of the cloud-style path", () => {
  test("a takeover revokes the agent's worker token; after hand back a new one still needs a snapshot", async () => {
    const t = await setup("cloud");
    const delegated = await t.delegate();
    const workerToken = async (operation: string) => {
      const issued = await t.post("/product/worker-tokens", {
        spaceId: SPACE_ID, operation, runtimeGeneration: GENERATION
      }, "agent");
      expect(issued.status).toBe(201);
      return issued.body.token as string;
    };
    const viaWorker = async (token: string, method: string, epoch: number) => {
      const command = t.agentCommand(method, { selector: "#x" }, { expectedEpoch: epoch });
      const response = await t.gateway.handle("/product/worker-command", new Request("https://worker.test/product/worker-command", {
        method: "POST", headers: { authorization: "Bearer " + token, "content-type": "application/json" },
        body: JSON.stringify(command)
      }), command);
      return { status: response.status, body: await response.json() as Record<string, any> };
    };
    const first = await workerToken("page.click");
    expect((await viaWorker(first, "page.click", delegated.epoch)).body.status).toBe("applied");

    const takeover = await t.control("takeover");
    const taken = await takeover.request;
    expect(taken.status).toBe(200);
    expect((await viaWorker(first, "page.click", delegated.epoch)).status).toBe(403);

    const handback = await t.control("handback");
    const handed = await handback.request;
    expect(handed.body.controlView.phase).toBe("handed_back");
    const click = await workerToken("page.click");
    const snapshot = await workerToken("page.snapshot");
    const refused = await viaWorker(click, "page.click", handed.body.epoch);
    expect(refused.body).toMatchObject({ status: "failed", refusal: { reason: "snapshot_required" } });
    expect((await viaWorker(snapshot, "page.snapshot", handed.body.epoch)).body.status).toBe("applied");
    expect((await viaWorker(click, "page.click", handed.body.epoch)).body.status).toBe("applied");
  });
});

describe("the view endpoint", () => {
  test("a long poll returns when the view changes, and window reports reach the agent's pace", async () => {
    const t = await setup("cloud");
    await t.delegate();
    const current = await t.view();
    const waiting = t.post("/product/control/view", { spaceId: SPACE_ID, sinceSequence: current.sequence, waitMs: 5_000 });
    await Bun.sleep(10);
    await t.post("/product/control", {
      spaceId: SPACE_ID, operation: "takeover", expectedEpoch: t.leases.get(SPACE_ID)!.epoch,
      expectedRuntimeGeneration: GENERATION
    });
    const changed = await waiting;
    expect(changed.body.controlView.sequence).toBeGreaterThan(current.sequence);
    expect(changed.body.controlView.phase).toMatch(/takeover_requested|person/);

    const reported = await t.post("/product/control/view", { spaceId: SPACE_ID, watching: true, reducedMotion: false });
    expect(reported.body.watched).toBe(true);
    const hidden = await t.post("/product/control/view", { spaceId: SPACE_ID, watching: false });
    expect(hidden.body.watched).toBe(false);
  });

  test("the agent can read its own view but cannot make itself look watched", async () => {
    const t = await setup("cloud");
    await t.delegate();
    const own = await t.post("/product/control/view", { spaceId: SPACE_ID, watching: true }, "agent");
    expect(own.status).toBe(200);
    expect(own.body.controlView.phase).toBe("agent");
    expect(own.body.watched).toBe(false);
  });

  test("the spaces list names the control phase and the native pending poll carries the view", async () => {
    const t = await setup("native");
    await t.delegate();
    const list = await t.post("/product/spaces", {});
    expect((list.body as unknown as { id: string; lease: { controlPhase: string } }[])
      .find((space) => space.id === SPACE_ID)?.lease.controlPhase).toBe("agent");
    const pending = await t.post("/product/native-spaces/pending", {
      channelToken: (await t.post("/product/native-spaces/bind", {
        spaceId: SPACE_ID, ...NATIVE, expectedChannelToken: "", runtimeGeneration: GENERATION
      })).body.channelToken, ...NATIVE
    });
    expect(pending.body.controlView).toMatchObject({ spaceId: SPACE_ID, phase: "agent" });
  });
});
