import { describe, expect, test } from "bun:test";
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import type { CommandEnvelope } from "@cloud-chrome/contracts";
import { WorkerActivity } from "../src/activity";
import { LeaseService } from "../src/leases";
import { LocalCommandTransport } from "../src/local-command-transport";
import { ChromiumSpaceRuntimeManager, type ManagedChromiumRuntime } from "../src/space-runtime-manager";
import { SpaceAuthorizationService } from "../src/authorization";
import { SpaceRegistry } from "../src/spaces";
import { createStandaloneControlPlane } from "../src/standalone-server";
import { InMemoryStore } from "../src/store";
import { ViewerFrameSamplers, type ViewerFrameKind } from "../src/viewer-frame-scope";
import { parseViewerInputEvents, ViewerPageInput } from "../src/viewer-input";
import { viewerHistoryWindow, ViewerPageState } from "../src/viewer-state";

describe("viewer input", () => {
  test("accepts at most 32 well-formed events", () => {
    const move = { type: "mouse", action: "move", x: 0, y: 0.5 };
    expect(parseViewerInputEvents(Array(32).fill(move))).toHaveLength(32);
    expect(parseViewerInputEvents([])).toEqual([]);
    for (const events of [
      Array(33).fill(move), [{ ...move, x: 1 }], [{ ...move, action: "down" }], [{ ...move, modifiers: 16 }],
      [{ type: "key", action: "down", key: "a", code: "KeyA", windowsVirtualKeyCode: 65, commands: ["a;b"] }],
      [{ type: "text", text: "" }], [{ type: "wheel", x: 0, y: 0, deltaX: 0, deltaY: 20_000 }], [{ type: "drop" }]
    ]) {
      expect(() => parseViewerInputEvents(events)).toThrow();
    }
  });

  test("tracks what is held and releases it once", async () => {
    const input = new ViewerPageInput();
    const sent: Array<[string, any]> = [];
    const send = async (method: string, params: any) => { sent.push([method, params]); };
    await input.dispatch(parseViewerInputEvents([
      { type: "mouse", action: "down", button: "left", x: 0.5, y: 0.5 },
      { type: "key", action: "down", key: "Shift", code: "ShiftLeft", windowsVirtualKeyCode: 16, modifiers: 8 }
    ]), { width: 200, height: 100 }, send, new Promise<void>(() => {}), () => {});
    expect(input.holding).toBe(true);
    sent.length = 0;
    await input.release(send);
    expect(sent.map(([, params]) => [params.type, params.button ?? params.key])).toEqual(
      [["mouseReleased", "left"], ["keyUp", "Shift"]]);
    expect(input.holding).toBe(false);
    sent.length = 0;
    await input.release(send);
    expect(sent).toEqual([]);
  });

  test("a held button is released even when the client reports no buttons", async () => {
    const input = new ViewerPageInput();
    await input.dispatch(parseViewerInputEvents([
      { type: "mouse", action: "down", button: "left", buttons: 0, x: 0, y: 0 }
    ]), { width: 1, height: 1 }, async () => {}, new Promise<void>(() => {}), () => {});
    expect(input.holding).toBe(true);
  });

  test("a dialog ends a batch that the page no longer answers", async () => {
    const input = new ViewerPageInput();
    let open!: () => void;
    const dialog = new Promise<void>((resolve) => { open = resolve; });
    const sent: string[] = [];
    const done = input.dispatch(parseViewerInputEvents([
      { type: "mouse", action: "down", button: "left", x: 0, y: 0 },
      { type: "text", text: "never" }
    ]), { width: 1, height: 1 }, (method) => { sent.push(method); return new Promise(() => {}); }, dialog, () => {});
    open();
    await done;
    expect(sent).toEqual(["Input.dispatchMouseEvent"]);
  });
});

test("a long poll wakes on change and history is windowed around the current entry", async () => {
  const state = new ViewerPageState();
  const waiting = state.changedSince(state.revision, 5_000);
  state.bump();
  await waiting;
  await state.changedSince(state.revision - 1, 5_000);
  const entries = Array.from({ length: 80 }, (_, id) => ({ id, url: "https://e/" + id, title: "t" }));
  const window = viewerHistoryWindow(79, entries, (url) => url);
  expect([window.entries.length, window.entries[window.index]!.id]).toEqual([50, 79]);
  expect(viewerHistoryWindow(2, entries, (url) => url)).toMatchObject({ index: 2 });
});

test("long polls on one page are limited; the oldest answers early", async () => {
  const state = new ViewerPageState();
  let answered = 0;
  const polls = Array.from({ length: 17 }, () => state.changedSince(1, 5_000).then(() => { answered += 1; }));
  await Bun.sleep(20);
  expect(answered).toBe(1);
  state.wake();
  await Promise.all(polls);
});

test("a stream of input does not push captures past 15 a second", async () => {
  const samplers = new ViewerFrameSamplers();
  let captures = 0;
  const reader = samplers.open("page", async () => new Uint8Array([++captures])).getReader();
  const reading = (async () => { while (!(await reader.read()).done); })();
  try {
    const end = performance.now() + 1_000;
    while (performance.now() < end) {
      samplers.refresh("page");
      await Bun.sleep(5);
    }
    expect(captures).toBeGreaterThan(5);
    expect(captures).toBeLessThanOrEqual(17);
  } finally {
    await reader.cancel();
    samplers.stop();
    await reading;
  }
});

test("frames are fast while the page moves, sharp when still, and not repeated", async () => {
  const samplers = new ViewerFrameSamplers();
  const captured: ViewerFrameKind[] = [];
  let content = 1;
  const stream = samplers.open("page", async (kind = "sharp") => {
    captured.push(kind);
    return new Uint8Array([kind === "fast" ? 1 : 2, content]);
  }, () => true);
  const reader = stream.getReader();
  const received: number[][] = [];
  const reading = (async () => {
    for (;;) {
      const next = await reader.read();
      if (next.done) return;
      received.push([...next.value]);
    }
  })();
  try {
    await Bun.sleep(600);
    expect(received).toEqual([[1, 1], [2, 1]]);
    content = 2;
    samplers.refresh("page");
    await Bun.sleep(600);
    expect(received.slice(2)).toEqual([[1, 2], [2, 2]]);
    // A change nobody caused is found by the sharp capture and sent sharp.
    content = 3;
    await Bun.sleep(700);
    expect(received.slice(4)).toEqual([[2, 3]]);
  } finally {
    await reader.cancel();
    samplers.stop();
    await reading;
  }
});

describe("the cheap viewer command path", () => {
  const actor = { subjectId: "owner", teamId: "team" };
  async function world() {
    const spaces = new SpaceRegistry();
    const authorization = new SpaceAuthorizationService(spaces);
    const store = new InMemoryStore();
    const leases = new LeaseService(store, authorization);
    const space = spaces.create({ id: "s", profileRef: "p", location: "local", teamId: actor.teamId, ownerId: actor.subjectId });
    authorization.grantOwner(space, Date.now());
    leases.grant({ spaceId: "s", principalId: actor.subjectId, holder: "human", runtimeGeneration: 1,
      nowMs: Date.now(), ttlMs: 60_000 }, actor);
    let navigated = () => {};
    let captures = 0;
    const applied: string[] = [];
    const runtime: ManagedChromiumRuntime = {
      userDataDir: "", cdpPort: 1,
      apply: async (command) => { applied.push(command.method); return command.method === "page.viewer_state" ? { result: {} } : {}; },
      onNavigation: (listener) => { navigated = listener; return () => {}; },
      captureTabCheckpoint: async (spaceId, runtimeGeneration, profileRef) => {
        captures += 1;
        return { spaceId, runtimeGeneration, profileRef, pages: [], activePageId: null, nextPageNumber: 1 };
      }
    };
    const root = await mkdtemp(join(tmpdir(), "cloud-chrome-cheap-path-"));
    const manager = new ChromiumSpaceRuntimeManager({
      runtime: { executablePath: "x", headless: true, noSandbox: true, viewportWidth: 1, viewportHeight: 1, startupTimeoutMs: 1 },
      userDataRoot: root, defaultProfileRef: "p", onTabCheckpointChanged: () => {}
    }, async () => runtime);
    await manager.open(spaces.require("s"));
    let saved = 0;
    const transport = new LocalCommandTransport(leases, actor, { nativeRuntime: manager, onApplied: () => { saved += 1; } });
    const command = (method: string, params: unknown, requestId: string = crypto.randomUUID()): CommandEnvelope => ({
      protocolVersion: "v1", requestId, spaceId: "s", pageId: "page-1", method, params,
      expectedEpoch: 1, expectedRuntimeGeneration: 1, deadlineMs: Date.now() + 5_000
    });
    return { manager, transport, command, applied, root, navigate: () => navigated(),
      counts: () => ({ captures, saved, kept: transport.appliedCommands.length }) };
  }

  test("input batches, state and sizing leave no receipt, checkpoint or state save", async () => {
    const w = await world();
    try {
      const input = w.command("page.viewer_input", { type: "events" }, "same-id");
      for (const next of [input, input, w.command("page.viewer_resize", {}), w.command("page.viewer_state", {})]) {
        expect(await w.transport.send(next)).toMatchObject({ status: "applied" });
      }
      expect(w.applied).toHaveLength(4);
      expect(w.counts()).toEqual({ captures: 0, saved: 0, kept: 0 });
      await w.transport.send(w.command("page.viewer_input", { type: "text", text: "a" }));
      expect(w.counts()).toEqual({ captures: 1, saved: 1, kept: 1 });
    } finally {
      await w.manager.stop();
      await rm(w.root, { recursive: true, force: true });
    }
  });

  test("navigations save the tabs at most every 2 s", async () => {
    const w = await world();
    try {
      w.navigate();
      await Bun.sleep(100);
      expect(w.counts().captures).toBe(1);
      w.navigate();
      w.navigate();
      await Bun.sleep(500);
      expect(w.counts().captures).toBe(1);
      await Bun.sleep(1_700);
      expect(w.counts().captures).toBe(2);
    } finally {
      await w.manager.stop();
      await rm(w.root, { recursive: true, force: true });
    }
  });
});

test("refused requests do not keep a worker running", async () => {
  let now = 0;
  const activity = new WorkerActivity(() => now);
  const server = createStandaloneControlPlane({ hostname: "127.0.0.1", port: 0, authToken: "activity-token", activity });
  try {
    now = 60_000;
    const call = (token: string) => fetch(new URL("/viewer/command", server.commandUrl), {
      method: "POST", headers: { authorization: "Bearer " + token }, body: "{}"
    });
    expect((await call("wrong")).status).toBe(401);
    expect(activity.idleForMs()).toBe(60_000);
    await call("activity-token");
    expect(activity.idleForMs()).toBe(0);
  } finally {
    await server.stop();
  }
});
