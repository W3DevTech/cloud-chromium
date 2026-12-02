import { describe, expect, test } from "bun:test";
import { createTransfer } from "@cloud-chrome/contracts";
import {
  InMemoryStore,
  NativeControlAckRegistry,
  JsonControlPlanePersistence,
  LeaseService,
  SpaceAuthorizationService,
  SpaceRegistry,
  TaskRegistry,
  type RuntimeAllocation,
  type ControlPlaneFileAdapter
} from "../src";

class MemoryFileAdapter implements ControlPlaneFileAdapter {
  contents?: string;

  async read(): Promise<string | undefined> {
    return this.contents;
  }

  async write(_path: string, contents: string): Promise<void> {
    this.contents = contents;
  }
}

function createSource() {
  const store = new InMemoryStore();
  const spaces = new SpaceRegistry();
  const first = spaces.create({
    id: "space-a",
    teamId: "team-a",
    ownerId: "owner-a",
    profileRef: "profile-a",
    location: "cloud"
  });
  const second = spaces.create({
    id: "space-b",
    teamId: "team-b",
    ownerId: "owner-b",
    profileRef: "profile-b",
    location: "local"
  });
  const authorization = new SpaceAuthorizationService(spaces);
  authorization.grantOwner(first, 1_000);
  authorization.grantOwner(second, 1_000);
  authorization.grant({
    spaceId: first.id,
    subjectId: "agent-a",
    teamId: first.teamId,
    role: "agent",
    nowMs: 1_001
  }, { subjectId: first.ownerId, teamId: first.teamId });
  const leases = new LeaseService(store, authorization);
  leases.grant({
    spaceId: first.id,
    principalId: "agent-a",
    holder: "agent",
    runtimeGeneration: first.runtimeGeneration,
    nowMs: 1_000,
    ttlMs: 10_000
  }, { subjectId: first.ownerId, teamId: first.teamId });
  const tasks = new TaskRegistry(store);
  const task = tasks.create({ spaceId: first.id, createdBy: "agent-a" });
  tasks.bindPage(first.id, task.id, "checkout", "page-1", true);
  store.runtimes.set(first.id, {
    spaceId: first.id,
    runtimeId: "runtime-a",
    workerId: "worker-a",
    generation: 1,
    profileRef: first.profileRef,
    state: "running",
    lastHeartbeatMs: 1_100
  } satisfies RuntimeAllocation);
  store.transfers.set("transfer-a", createTransfer({
    transferId: "transfer-a",
    idempotencyKey: "idempotency-a",
    sourceSpaceId: first.id,
    destinationSpaceId: second.id,
    url: "https://example.test",
    sourceRuntimeGeneration: 1,
    nowMs: 1_200
  }));
  return { spaces, authorization, store, task };
}

describe("control-plane JSON persistence", () => {
  test("captures and restores validated Spaces, ACLs, leases, runtimes, Tasks, and transfers", async () => {
    const adapter = new MemoryFileAdapter();
    const source = createSource();
    const nativeControl = new NativeControlAckRegistry();
    nativeControl.bind({
      spaceId: "space-b", localSpaceId: "native-space-b", profileRef: "native-profile-b",
      runtimeGeneration: 1
    });
    nativeControl.prepare({
      transitionId: "native-transition-b", spaceId: "space-b", holder: "human",
      principalId: "owner-b", expectedEpoch: 0, epoch: 1, runtimeGeneration: 1,
      expiresAtMs: 20_000, previousPrincipalId: "owner-b"
    });
    const persistence = new JsonControlPlanePersistence("control-plane.json", adapter);
    const captured = await persistence.saveFrom(
      source.spaces, source.authorization, source.store, nativeControl.snapshot()
    );

    const restoredStore = new InMemoryStore();
    const restoredSpaces = new SpaceRegistry();
    const restoredAuthorization = new SpaceAuthorizationService(restoredSpaces);
    await new JsonControlPlanePersistence("control-plane.json", adapter).restoreInto(
      restoredSpaces,
      restoredAuthorization,
      restoredStore
    );

    expect(captured.spaces.map((space) => space.id)).toEqual(["space-a", "space-b"]);
    expect(restoredSpaces.get("space-a")).toMatchObject({ profileRef: "profile-a" });
    expect(restoredAuthorization.get("space-a", "agent-a")).toMatchObject({ role: "agent" });
    expect(restoredStore.leases.get("space-a")).toMatchObject({ principalId: "agent-a" });
    expect(restoredStore.runtimes.get("space-a")).toMatchObject({ runtimeId: "runtime-a" });
    expect(restoredStore.tasks.get(source.task.id)).toMatchObject({
      spaceId: "space-a",
      pages: { checkout: { keepOnFinish: true } }
    });
    expect(restoredStore.transfers.get("transfer-a")).toMatchObject({
      destinationSpaceId: "space-b",
      phase: "requested"
    });
    const restoredState = await persistence.load();
    const restoredNativeControl = new NativeControlAckRegistry(restoredState.nativeControl);
    expect(restoredNativeControl.binding("space-b")).toMatchObject({
      localSpaceId: "native-space-b", runtimeGeneration: 1
    });
    expect(restoredNativeControl.pendingTransition("space-b")).toMatchObject({
      transitionId: "native-transition-b", previousPrincipalId: "owner-b"
    });
  });

  test("serializes writes and rejects corrupt or cross-Space snapshots", async () => {
    const adapter = new MemoryFileAdapter();
    const persistence = new JsonControlPlanePersistence("control-plane.json", adapter);
    const source = createSource();
    await Promise.all([
      persistence.saveFrom(source.spaces, source.authorization, source.store),
      persistence.saveFrom(source.spaces, source.authorization, source.store)
    ]);
    expect(JSON.parse(adapter.contents ?? "{}").version).toBe(1);

    adapter.contents = "{bad-json";
    await expect(persistence.load()).rejects.toThrow("Control-plane JSON is invalid");

    adapter.contents = JSON.stringify({
      version: 1,
      spaces: source.spaces.snapshot(),
      memberships: [],
      leases: [],
      runtimes: [],
      tasks: [{ ...source.task, spaceId: "missing-space" }],
      transfers: []
    });
    await expect(persistence.load()).rejects.toThrow("Task scope is invalid");
  });
});
