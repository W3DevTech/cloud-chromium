import { describe, expect, test } from "bun:test";
import {
  FakeRuntimeProvider,
  InMemoryStore,
  RuntimeService,
  SpaceRegistry
} from "../src";

describe("control-plane runtime fixture", () => {
  test("reuses an explicitly disconnected runtime and fences replacements", () => {
    const provider = new FakeRuntimeProvider();
    const runtimes = new RuntimeService(new InMemoryStore(), provider, 1_000);
    const space = {
      id: "space-a",
      profileRef: "profile-a",
      runtimeGeneration: 1
    };

    const first = runtimes.allocate(space, 1_000);
    const disconnected = runtimes.disconnect(space.id, first.runtimeId);
    const reconnected = runtimes.allocate(space, 2_000);

    expect(disconnected.state).toBe("disconnected");
    expect(reconnected.runtimeId).toBe(first.runtimeId);
    expect(reconnected.generation).toBe(1);

    const replacement = runtimes.replace(space.id, 3_000);

    expect(provider.fencedRuntimeIds).toEqual([first.runtimeId]);
    expect(provider.stoppedRuntimeIds).toEqual([first.runtimeId]);
    expect(replacement.runtimeId).not.toBe(first.runtimeId);
    expect(replacement.generation).toBe(2);
    try {
      runtimes.assertCurrent(space.id, first.runtimeId, 1);
      throw new Error("expected stale runtime failure");
    } catch (error) {
      expect(error).toMatchObject({ code: "RUNTIME_REPLACED" });
    }
  });

  test("fences stale heartbeats before allocating a new writer", () => {
    const provider = new FakeRuntimeProvider();
    const runtimes = new RuntimeService(new InMemoryStore(), provider, 1_000);
    const allocation = runtimes.allocate(
      {
        id: "space-b",
        profileRef: "profile-b",
        runtimeGeneration: 1
      },
      1_000
    );

    const stopped = runtimes.reconcile(2_001);

    expect(stopped).toHaveLength(1);
    expect(stopped[0]?.state).toBe("stopped");
    expect(runtimes.get("space-b")?.profileRef).toBe("profile-b");
    expect(provider.fencedRuntimeIds).toEqual([allocation.runtimeId]);
    expect(provider.stoppedRuntimeIds).toEqual([allocation.runtimeId]);
    expect(() => runtimes.heartbeat("space-b", allocation.runtimeId, 2_100)).toThrow();
    const replacement = runtimes.allocate(
      { id: "space-b", profileRef: "profile-b", runtimeGeneration: 1 },
      2_100
    );
    expect(replacement.runtimeId).not.toBe(allocation.runtimeId);
    expect(replacement.generation).toBe(2);
  });

  test("fences profile or generation mismatches and persists generation", () => {
    const provider = new FakeRuntimeProvider();
    const spaces = new SpaceRegistry();
    const space = spaces.create({
      id: "space-d",
      teamId: "team-a",
      ownerId: "owner-a",
      profileRef: "profile-d",
      location: "cloud"
    });
    const runtimes = new RuntimeService(new InMemoryStore(), provider, 1_000, spaces);
    const first = runtimes.allocate(space, 1_000);
    const replacement = runtimes.allocate(
      { ...space, profileRef: "profile-d-new", runtimeGeneration: 2 },
      2_000
    );

    expect(replacement.generation).toBe(2);
    expect(replacement.profileRef).toBe("profile-d-new");
    expect(provider.fencedRuntimeIds).toEqual([first.runtimeId]);
    expect(provider.stoppedRuntimeIds).toEqual([first.runtimeId]);
    expect(spaces.get(space.id)?.runtimeGeneration).toBe(2);
  });

  test("records failed launch without creating a running writer", () => {
    const provider = new FakeRuntimeProvider();
    provider.failNextLaunch = true;
    const runtimes = new RuntimeService(new InMemoryStore(), provider);

    const failed = runtimes.allocate(
      {
        id: "space-c",
        profileRef: "profile-c",
        runtimeGeneration: 1
      },
      1_000
    );

    expect(failed.state).toBe("failed");
    expect(failed.workerId).toBe("");
    expect(runtimes.get("space-c")?.state).toBe("failed");
  });
});
