import { expect, test } from "bun:test";
import { DeterministicTestProvider } from "@cloud-chrome/identity";
import { ProductGateway } from "../src/auth/product-gateway";
import { SpaceAclService } from "../src/auth/space_acl";
import { TaskRegistry } from "../src/tasks";
import { NativeTabTransfers } from "../src/native-tab-transfers";
import { NativeCommandBridge } from "../src/native-command-bridge";
import { NativeControlAckRegistry } from "../src/native-control-ack";
import type { TransferRecord } from "@cloud-chrome/contracts";
import {
  ChromiumTransferCoordinator,
  InMemoryStore,
  LeaseService,
  SpaceAuthorizationService,
  SpaceRegistry,
  TransferOutcomeUnknownError,
  TransferService,
  type ChromiumTransferTabs,
  type TransferEffectFence,
  type TransferSourceTab
} from "../src";

const actor = { subjectId: "operator", teamId: "team" };
const owner = { subjectId: "owner", teamId: "team" };

class Tabs implements ChromiumTransferTabs {
  allocations = new Map<string, string>();
  opened = false;
  closed = false;
  sourceGeneration = 7;
  log: string[] = [];
  afterOpen?: () => void;
  beforeClose?: () => void;
  disconnect?: "allocate" | "open" | "close";
  refuseClose = false;
  async allocateTransferTab(id: string, fence: TransferEffectFence): Promise<string> {
    fence();
    this.allocations.set(id, this.allocations.get(id) ?? "destination-page");
    this.log.push("allocate");
    if (this.disconnect === "allocate") {
      this.disconnect = undefined;
      throw new TransferOutcomeUnknownError();
    }
    return this.allocations.get(id)!;
  }
  async openTransferTab(_transfer: TransferRecord, fence: TransferEffectFence): Promise<void> {
    fence();
    this.opened = true;
    this.log.push("ready");
    this.afterOpen?.();
    if (this.disconnect === "open") {
      this.disconnect = undefined;
      throw new TransferOutcomeUnknownError();
    }
  }
  async transferSourceTab(): Promise<TransferSourceTab> {
    return { spaceId: "source", pageId: "source-page", runtimeGeneration: 1,
      tabGeneration: this.sourceGeneration, lifecycleState: this.closed ? "closed" : "open" };
  }
  async closeTransferSource(transfer: TransferRecord, fence: TransferEffectFence): Promise<void> {
    await Promise.resolve();
    this.beforeClose?.();
    fence();
    expect(this.opened).toBe(true);
    expect(transfer.destinationTabId).toBe("destination-page");
    expect(transfer.result.destinationReady).toBe(true);
    if (this.refuseClose) {
      throw new Error("source_close_refused");
    }
    this.closed = true;
    this.log.push("close");
    if (this.disconnect === "close") {
      this.disconnect = undefined;
      throw new TransferOutcomeUnknownError();
    }
  }
}

function fixture(
  url = "https://example.test/",
  checkpoint?: (transfer: TransferRecord) => void
) {
  const spaces = new SpaceRegistry();
  const store = new InMemoryStore();
  const authorization = new SpaceAuthorizationService(spaces);
  const leases = new LeaseService(store, authorization);
  let now = 100;
  for (const id of ["source", "destination"]) {
    const space = spaces.create({ id, teamId: actor.teamId, ownerId: owner.subjectId,
      profileRef: id, location: "local" });
    authorization.grantOwner(space, now);
    authorization.grant({ spaceId: id, subjectId: actor.subjectId, teamId: actor.teamId,
      role: "agent", capabilities: ["observe", "control", "manage"], nowMs: now }, owner);
    leases.grant({ spaceId: id, principalId: actor.subjectId, holder: "human",
      runtimeGeneration: 1, nowMs: now, ttlMs: 1_000 }, actor);
  }
  const transfers = new TransferService(store, { spaces, authorization });
  transfers.request({ transferId: "move", sourceSpaceId: "source", destinationSpaceId: "destination",
    sourcePageId: "source-page", sourceTabGeneration: 7, sourceRuntimeGeneration: 1,
    url, actor, nowMs: now });
  const tabs = new Tabs();
  const generations = new Map([["source", 1], ["destination", 1]]);
  const coordinator = new ChromiumTransferCoordinator(transfers, spaces, authorization, leases, {
    runtimeGenerationFor: (id) => generations.get(id),
    withTransferRuntime: async (_id, _generation, operation) => operation(tabs),
    withTransferRuntimes: async (_source, _destination, operation) => operation(tabs, tabs)
  }, () => now, checkpoint === undefined ? undefined : async () => {
    checkpoint(transfers.get("move")!);
  });
  const authority = { actor, sourceEpoch: 1, destinationEpoch: 1,
    destinationRuntimeGeneration: 1, deadlineMs: 5_000 };
  return { tabs, transfers, spaces, leases, authorization, generations, authority,
    execute: () => coordinator.execute("move", authority), setNow: (value: number) => { now = value; } };
}

test("async runtime integration persists ready destination before close and coalesces concurrent retries", async () => {
  const f = fixture();
  const results = await Promise.all([f.execute(), f.execute(), f.execute()]);
  expect(results.every((result) => result.phase === "completed")).toBe(true);
  expect(f.tabs.log).toEqual(["allocate", "ready", "ready", "close"]);
  expect((await f.execute()).destinationTabId).toBe("destination-page");
  expect(f.tabs.allocations.size).toBe(1);
});

test("failed persistence before source close retains the tab and allows a checkpointed retry", async () => {
  let failCheckpoint = true;
  const f = fixture(undefined, (transfer) => {
    if (transfer.phase === "source_close_requested" && failCheckpoint) {
      expect(transfer.destinationTabId).toBe("destination-page");
      throw new Error("simulated_snapshot_write_failure");
    }
  });
  const interrupted = await f.execute();
  expect(interrupted.result.retryable).toBe(true);
  expect(f.tabs.closed).toBe(false);
  expect(f.tabs.allocations.size).toBe(1);
  failCheckpoint = false;
  expect((await f.execute()).phase).toBe("completed");
  expect(f.tabs.closed).toBe(true);
  expect(f.tabs.allocations.size).toBe(1);
});

for (const phase of ["allocate", "open", "close"] as const) {
  test(`async ${phase} response loss resumes same destination and reconciles close`, async () => {
    const f = fixture();
    f.tabs.disconnect = phase;
    expect((await f.execute()).result.retryable).toBe(true);
    const resumed = await f.execute();
    expect(resumed.phase).toBe("completed");
    expect(f.tabs.allocations.size).toBe(1);
    expect(f.tabs.log.filter((value) => value === "close")).toHaveLength(1);
  });
}

test("known source-close refusal leaves both tabs and reports a partial result", async () => {
  const f = fixture();
  f.tabs.refuseClose = true;
  const result = await f.execute();
  expect(result.result).toMatchObject({ outcome: "partial", destinationReady: true,
    sourceClosed: false, sourceRetained: true, sourceState: "open", retryable: false });
  expect(f.tabs.closed).toBe(false);
  expect(f.tabs.opened).toBe(true);
});

test("source navigation while destination opens prevents close", async () => {
  const f = fixture();
  f.tabs.afterOpen = () => { f.tabs.sourceGeneration += 1; };
  expect((await f.execute()).failureReason).toBe("REF_STALE");
  expect(f.tabs.closed).toBe(false);
});

for (const change of ["takeover", "expiry", "runtime", "deletion", "acl"] as const) {
  test(`${change} after async close preparation is fenced before browser effect`, async () => {
    const f = fixture();
    f.tabs.beforeClose = () => {
      if (change === "takeover") {
        f.leases.grant({ spaceId: "source", principalId: actor.subjectId, holder: "human",
          runtimeGeneration: 1, nowMs: 101, ttlMs: 1_000 }, actor);
      } else if (change === "expiry") {
        f.setNow(1_200);
      } else if (change === "runtime") {
        f.generations.set("source", 2);
      } else if (change === "deletion") {
        f.spaces.requestDelete("destination", owner.subjectId, 101);
      } else {
        f.authorization.revoke("destination", actor.subjectId, actor);
      }
    };
    const result = await f.execute();
    expect(result.phase).toBe("failed");
    expect(result.failureReason).toBe(change === "takeover" || change === "expiry"
      ? "LEASE_STALE" : change === "runtime" ? "RUNTIME_REPLACED" : "NOT_AUTHORIZED");
    expect(result.result.destinationReady).toBe(true);
    expect(result.result.sourceClosed).toBe(false);
    expect(f.tabs.closed).toBe(false);
  });
}

test("wrong team is denied before allocation", async () => {
  const f = fixture();
  f.authority.actor = { subjectId: actor.subjectId, teamId: "other-team" };
  expect(() => f.execute()).toThrow();
  expect(f.tabs.log).toEqual([]);
});

for (const url of ["https://user:secret@example.test/", "javascript:alert(1)", "file:///etc/passwd"]) {
  test("unsupported or credential-bearing URL is rejected before destination effects", () => {
    const f = fixture(url);
    expect(() => f.execute()).toThrow();
    expect(f.tabs.log).toEqual([]);
  });
}

test("cancellation while destination opens retains the source", async () => {
  const f = fixture();
  f.tabs.afterOpen = () => { f.transfers.cancel("move", "user_cancelled", actor, 101); };
  expect((await f.execute()).phase).toBe("cancelled");
  expect(f.tabs.closed).toBe(false);
});

test("cancellation cannot acknowledge source retention after atomic close starts", async () => {
  const f = fixture();
  f.tabs.beforeClose = () => {
    expect(() => f.transfers.cancel("move", "user_cancelled", actor, 101))
      .toThrow("Source close has started");
  };
  expect((await f.execute()).phase).toBe("completed");
  expect(f.tabs.closed).toBe(true);
});

test("destination replacement after readiness prevents source close", async () => {
  const f = fixture();
  f.tabs.afterOpen = () => { f.generations.set("destination", 2); };
  expect((await f.execute()).failureReason).toBe("RUNTIME_REPLACED");
  expect(f.tabs.closed).toBe(false);
});

function nativeFixture() {
  const spaces = new SpaceRegistry();
  const store = new InMemoryStore();
  const authorization = new SpaceAuthorizationService(spaces);
  const leases = new LeaseService(store, authorization);
  for (const id of ["source", "destination"]) {
    const space = spaces.create({ id, teamId: owner.teamId, ownerId: owner.subjectId, profileRef: id,
      ...(id === "source" ? { location: "local", runtimeHost: "native-client" } : { location: "cloud" }) });
    authorization.grantOwner(space, 100);
    leases.grant({ spaceId: id, principalId: owner.subjectId, holder: "human",
      runtimeGeneration: 1, nowMs: 100, ttlMs: 60000 }, owner);
  }
  const registry = new NativeControlAckRegistry();
  const binding = registry.bind({ spaceId: "source", localSpaceId: "local", profileRef: "source",
    nativeInstanceId: "browser", runtimeGeneration: 1 });
  const commands = new NativeCommandBridge(() => 100);
  const tabs = new Tabs();
  const transfers = new TransferService(store, { spaces, authorization });
  const native = new NativeTabTransfers(transfers, spaces, authorization, leases, {
    runtimeGenerationFor: id => id === "destination" ? 1 : undefined,
    withTransferRuntime: async (id, generation, operation) => {
      expect([id, generation]).toEqual(["destination", 1]);
      return operation(tabs);
    },
    withTransferRuntimes: async () => { throw new Error("unexpected paired worker lock"); }
  }, () => 100);
  const input = { sourceHandle: "opaque", destinationSpaceId: "destination", transferId: "move" };
  const ctx = { binding, registry, commands, actor: owner, assertSessionActive() {} };
  const snapshot = { lifecycleState: "open", pageId: "page", tabGeneration: 1,
    documentIdentity: "doc", url: "https://example.test/" };
  async function respond(method: string, result: unknown) {
    for (let i = 0; i < 50; i++) {
      const queued = commands.next(binding);
      if (queued) {
        expect(queued.command.method).toBe(method);
        expect(queued.command.params).toMatchObject(input);
        expect(commands.complete(binding, queued.requestId, { result }, undefined)).toBe("accepted");
        return queued.command.params;
      }
      await Bun.sleep(1);
    }
    throw new Error("Expected native command " + method);
  }
  return { ctx, input, snapshot, native, respond, tabs, transfers, authorization, leases, store };
}

test("a native selection opens one worker tab and closes only its original document after readiness", async () => {
  const f = nativeFixture();
  const start = () => f.native.handle({ ...f.input, action: "start" }, f.ctx);
  const first = start();
  const duplicate = start();
  await f.respond("transfer.sourceSnapshot", f.snapshot);
  await f.respond("transfer.sourceSnapshot", f.snapshot);
  expect(f.tabs.opened).toBe(true);
  await f.respond("transfer.sourceSnapshot", f.snapshot);
  const params = await f.respond("transfer.closeIfUnchanged", { closed: true });
  expect(params).toMatchObject({ pageId: "page", tabGeneration: 1, documentIdentity: "doc", url: f.snapshot.url });
  expect((await first).phase).toBe("completed");
  expect((await duplicate).phase).toBe("completed");
  expect(f.tabs.allocations.size).toBe(1);
  expect((await f.native.handle({ ...f.input, action: "status" }, f.ctx)).phase).toBe("completed");
  await expect(f.native.handle({ ...f.input, sourceHandle: "different", action: "retry" }, f.ctx))
    .rejects.toMatchObject({ code: "NOT_AUTHORIZED" });
});

test("a native source rejects privileged URLs before allocating a worker tab", async () => {
  const f = nativeFixture();
  const pending = f.native.handle({ ...f.input, action: "start" }, f.ctx);
  await f.respond("transfer.sourceSnapshot", { ...f.snapshot, url: "chrome://settings/" });
  await expect(pending).rejects.toMatchObject({ code: "INVALID_ARGUMENT" });
  expect(f.tabs.allocations.size).toBe(0);
});

test("cancelling while native selection is pending never closes the source", async () => {
  const f = nativeFixture();
  const started = f.native.handle({ ...f.input, action: "start" }, f.ctx);
  const cancel = f.native.handle({ ...f.input, action: "cancel" }, f.ctx);
  await f.respond("transfer.sourceSnapshot", f.snapshot);
  expect((await cancel).phase).toBe("cancelled");
  expect((await started).phase).toBe("cancelled");
  expect(f.ctx.commands.next(f.ctx.binding)).toBeUndefined();
});

test("replacing the selected document retains the native tab after destination readiness", async () => {
  const f = nativeFixture();
  const started = f.native.handle({ ...f.input, action: "start" }, f.ctx);
  await f.respond("transfer.sourceSnapshot", f.snapshot);
  await f.respond("transfer.sourceSnapshot", { ...f.snapshot, documentIdentity: "replacement" });
  const result = await started;
  expect(result.phase).toBe("failed");
  expect(result.result.destinationReady).toBe(true);
  expect(f.ctx.commands.next(f.ctx.binding)).toBeUndefined();
});

test("retiring the native binding prevents pending transfer delivery", async () => {
  const f = nativeFixture();
  const started = f.native.handle({ ...f.input, action: "start" }, f.ctx);
  f.ctx.registry.bind({ ...f.ctx.binding, nativeInstanceId: "replacement-browser" });
  expect(f.ctx.commands.next(f.ctx.binding)).toBeUndefined();
  await expect(started).rejects.toMatchObject({ code: "RUNTIME_REPLACED" });
  expect(f.tabs.allocations.size).toBe(0);
});

test("the product gateway routes a paired browser move through its authenticated command channel", async () => {
  const f = nativeFixture();
  const provider = new DeterministicTestProvider({ nowMs: 100 });
  const redirectUri = "cloud-chrome://login";
  const login = provider.beginLogin({ redirectUri });
  const code = provider.approveLogin({ flowId: login.flowId, subjectId: owner.subjectId });
  const session = await provider.completeLogin({ flowId: login.flowId, state: login.state, redirectUri, code });
  const gateway = new ProductGateway(provider, new SpaceAclService(f.authorization), f.leases, undefined,
    () => 100, { memberships: f.authorization, leaseTtlMs: 60000, tasks: new TaskRegistry(f.store),
      owner, nativeControl: f.ctx.registry, nativeTransfers: f.native, nativeBridgeToken: "fixture-bridge" });
  const post = (suffix: string, body: object) => {
    const path = "/product/native-spaces/" + suffix;
    return gateway.handle(path, new Request("https://worker.test" + path, { method: "POST",
      headers: { authorization: "Bearer " + session.sessionId, "x-cloud-chrome-native-bridge": "fixture-bridge" },
      body: JSON.stringify(body) }), body);
  };
  const binding = f.ctx.binding;
  const start = { ...f.input, ...binding, action: "start" };
  expect((await post("transfers", { ...start, channelToken: "wrong" })).status).toBe(403);
  const started = post("transfers", start);
  let closed = false;
  for (let i = 0; i < 50 && !closed; i++) {
    const next = await post("commands/next", binding);
    expect(next.status).toBe(200);
    const { command } = await next.json() as { command: { requestId: string; command: { method: string } } | null };
    if (!command) { await Bun.sleep(1); continue; }
    closed = command.command.method === "transfer.closeIfUnchanged";
    const acknowledgment = await post("commands/result", { ...binding, requestId: command.requestId,
      result: { result: closed ? { closed: true } : f.snapshot } });
    expect(acknowledgment.status).toBe(200);
  }
  expect(closed).toBe(true);
  const response = await started;
  expect(response.status).toBe(200);
  expect(await response.json()).toMatchObject({ phase: "completed", destinationTabId: "destination-page" });
});

test("retry reconciles a matching native close receipt after its acknowledgement is lost", async () => {
  const f = nativeFixture();
  const started = f.native.handle({ ...f.input, action: "start" }, f.ctx);
  for (let i = 0; i < 3; i++) await f.respond("transfer.sourceSnapshot", f.snapshot);
  let interrupted = false;
  for (let i = 0; i < 50 && !interrupted; i++) {
    const queued = f.ctx.commands.next(f.ctx.binding);
    if (!queued) { await Bun.sleep(1); continue; }
    expect(queued.command.method).toBe("transfer.closeIfUnchanged");
    f.ctx.commands.fail(queued.requestId, "OUTCOME_UNKNOWN", "lost native close acknowledgement");
    interrupted = true;
  }
  expect(interrupted).toBe(true);
  expect((await started).result.retryable).toBe(true);
  const resumed = f.native.handle({ ...f.input, action: "retry" }, f.ctx);
  await f.respond("transfer.sourceSnapshot", { ...f.snapshot, lifecycleState: "closed" });
  expect((await resumed).phase).toBe("completed");
  expect(f.tabs.allocations.size).toBe(1);
  expect(f.ctx.commands.next(f.ctx.binding)).toBeUndefined();
});

test("a native Cancel delivered ahead of Start reserves the selection without worker effects", async () => {
  const f = nativeFixture();
  const cancel = f.native.handle({ ...f.input, action: "cancel" }, f.ctx);
  const started = f.native.handle({ ...f.input, action: "start" }, f.ctx);
  await f.respond("transfer.sourceSnapshot", f.snapshot);
  expect((await cancel).phase).toBe("cancelled");
  expect((await started).phase).toBe("cancelled");
  expect((await f.native.handle({ ...f.input, action: "start" }, f.ctx)).phase).toBe("cancelled");
  expect(f.tabs.allocations.size).toBe(0);
  expect(f.ctx.commands.next(f.ctx.binding)).toBeUndefined();
});
