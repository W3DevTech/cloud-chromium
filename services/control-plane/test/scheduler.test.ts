import { describe, expect, test } from "bun:test";
import {
  FakeRuntimeProvider,
  FakeProfileVolumeProvider,
  InMemoryStore,
  ProfileVolumeService,
  RuntimeScheduler,
  RuntimeService,
  SpaceRegistry
} from "../src";

function createScheduler(failNextLaunch = false) {
  const spaces = new SpaceRegistry();
  const space = spaces.create({
    id: "space-scheduler",
    teamId: "team-a",
    ownerId: "owner-a",
    profileRef: "profile-a",
    location: "cloud"
  });
  const provider = new FakeRuntimeProvider();
  provider.failNextLaunch = failNextLaunch;
  const runtimes = new RuntimeService(new InMemoryStore(), provider, 1_000);
  return { scheduler: new RuntimeScheduler(spaces, runtimes), spaces, provider, space };
}

describe("control-plane runtime scheduler fixture", () => {
  test("opens, stops, and replaces a Space with monotonic generations", () => {
    const { scheduler, spaces, provider, space } = createScheduler();

    const first = scheduler.open(space.id, 1_000);
    expect(first.state).toBe("running");
    expect(spaces.get(space.id)?.lifecycleState).toBe("active");

    const stopped = scheduler.stop(space.id);
    expect(stopped?.state).toBe("stopped");
    expect(spaces.get(space.id)?.lifecycleState).toBe("stopped");

    const reopened = scheduler.open(space.id, 2_000);
    expect(reopened.generation).toBe(2);
    expect(reopened.runtimeId).not.toBe(first.runtimeId);

    const replacement = scheduler.replace(space.id, 3_000);
    expect(replacement.generation).toBe(3);
    expect(spaces.get(space.id)?.runtimeGeneration).toBe(3);
    expect(spaces.get(space.id)?.lifecycleState).toBe("active");
    expect(provider.fencedRuntimeIds).toEqual([first.runtimeId, reopened.runtimeId]);
    expect(provider.stoppedRuntimeIds).toEqual([first.runtimeId, reopened.runtimeId]);
  });

  test("marks a failed launch as a failed Space without exposing a writer", () => {
    const { scheduler, spaces, provider, space } = createScheduler(true);

    const failed = scheduler.open(space.id, 1_000);

    expect(failed.state).toBe("failed");
    expect(provider.launches).toHaveLength(0);
    expect(spaces.get(space.id)?.lifecycleState).toBe("failed");
    expect(scheduler.stop(space.id)?.state).toBe("stopped");
    expect(spaces.get(space.id)?.lifecycleState).toBe("stopped");
  });

  test("reconciles stale runtimes and makes the Space reopenable", () => {
    const { scheduler, spaces, space } = createScheduler();
    const first = scheduler.open(space.id, 1_000);

    const stopped = scheduler.reconcile(2_001);

    expect(stopped).toHaveLength(1);
    expect(stopped[0]?.runtimeId).toBe(first.runtimeId);
    expect(spaces.get(space.id)?.lifecycleState).toBe("stopped");
    expect(scheduler.open(space.id, 2_100).generation).toBe(2);
  });

  test("refuses replacement after the Space generation has advanced", () => {
    const { scheduler, spaces, space } = createScheduler();
    scheduler.open(space.id, 1_000);
    spaces.advanceRuntimeGeneration(space.id, 2);

    expect(() => scheduler.replace(space.id, 2_000)).toThrow(
      /does not match the current Space generation/
    );
  });

  test("does not open a Space pending deletion", () => {
    const { scheduler, spaces, space } = createScheduler();
    spaces.requestDelete(space.id, space.ownerId, 1_000);

    expect(() => scheduler.open(space.id, 1_100)).toThrow(
      /pending deletion cannot be opened/
    );
  });

  test("keeps one persistent volume while runtime writers are replaced and reopened", () => {
    const spaces = new SpaceRegistry();
    const space = spaces.create({
      id: "space-profile",
      teamId: "team-a",
      ownerId: "owner-a",
      profileRef: "profile-a",
      location: "cloud"
    });
    const runtimeProvider = new FakeRuntimeProvider();
    const runtimes = new RuntimeService(new InMemoryStore(), runtimeProvider, 1_000);
    const volumeProvider = new FakeProfileVolumeProvider();
    const volumes = new ProfileVolumeService(volumeProvider);
    const scheduler = new RuntimeScheduler(spaces, runtimes, volumes);

    const first = scheduler.open(space.id, 1_000);
    const identity = volumes.require(space.id);
    const replacement = scheduler.replace(space.id, 2_000);
    scheduler.stop(space.id);
    const reopened = scheduler.open(space.id, 3_000);

    expect(replacement.generation).toBe(first.generation + 1);
    expect(reopened.generation).toBe(replacement.generation + 1);
    expect(volumes.require(space.id).volumeId).toBe(identity.volumeId);
    expect(volumes.require(space.id).mountedWriter?.runtimeId).toBe(reopened.runtimeId);
    expect(volumes.require(space.id).checkpointVersion).toBe(2);
    expect(volumeProvider.fencedWriters).toHaveLength(2);
    expect(volumeProvider.unmounted).toHaveLength(2);
  });

  test("releases the old profile writer when replacement launch fails", () => {
    const spaces = new SpaceRegistry();
    const space = spaces.create({
      id: "space-profile-failure",
      teamId: "team-a",
      ownerId: "owner-a",
      profileRef: "profile-a",
      location: "cloud"
    });
    const runtimeProvider = new FakeRuntimeProvider();
    const runtimes = new RuntimeService(new InMemoryStore(), runtimeProvider, 1_000);
    const volumeProvider = new FakeProfileVolumeProvider();
    const volumes = new ProfileVolumeService(volumeProvider);
    const scheduler = new RuntimeScheduler(spaces, runtimes, volumes);
    scheduler.open(space.id, 1_000);
    runtimeProvider.failNextLaunch = true;

    const failed = scheduler.replace(space.id, 2_000);

    expect(failed.state).toBe("failed");
    expect(volumes.require(space.id).mountedWriter).toBeUndefined();
    expect(volumes.require(space.id).checkpointVersion).toBe(1);
    expect(volumeProvider.unmounted).toHaveLength(1);
  });
});
