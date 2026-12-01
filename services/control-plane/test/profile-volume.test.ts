import { describe, expect, test } from "bun:test";
import {
  FakeProfileVolumeProvider,
  ProfileVolumeService,
  type ProfileVolumeMountInput
} from "../src";

function input(
  volumeId: string,
  overrides: Partial<ProfileVolumeMountInput> = {}
): ProfileVolumeMountInput {
  return {
    spaceId: "space-a",
    volumeId,
    profileRef: "profile-a",
    runtimeId: "runtime-a",
    generation: 1,
    ...overrides
  };
}

describe("control-plane profile volume fixture", () => {
  test("persists one volume identity while replacing its exclusive runtime writer", () => {
    const provider = new FakeProfileVolumeProvider();
    const volumes = new ProfileVolumeService(provider);
    const identity = volumes.create("space-a", "profile-a");

    const first = volumes.mount(input(identity.volumeId));
    const checkpoint = volumes.checkpoint(input(identity.volumeId));
    const unmounted = volumes.unmount(input(identity.volumeId));
    const replacement = volumes.mount(
      input(identity.volumeId, { runtimeId: "runtime-b", generation: 2 })
    );

    expect(first.volume.volumeId).toBe(identity.volumeId);
    expect(checkpoint.checkpointVersion).toBe(1);
    expect(unmounted.mountedWriter).toBeUndefined();
    expect(replacement.volume.volumeId).toBe(identity.volumeId);
    expect(replacement.writer.generation).toBe(2);
    expect(provider.volumes).toEqual([identity]);
    expect(provider.checkpoints).toHaveLength(1);
    expect(provider.unmounted).toHaveLength(1);
    expect(provider.mounted).toHaveLength(2);
  });

  test("fences an older writer before a newer generation takes over", () => {
    const provider = new FakeProfileVolumeProvider();
    const volumes = new ProfileVolumeService(provider);
    const identity = volumes.create("space-a", "profile-a");
    const first = volumes.mount(input(identity.volumeId));

    const replacement = volumes.mount(
      input(identity.volumeId, { runtimeId: "runtime-b", generation: 2 })
    );

    expect(provider.fencedWriters).toEqual([first.writer]);
    expect(provider.unmounted).toEqual([first]);
    expect(volumes.get("space-a")?.mountedWriter).toEqual(replacement.writer);
  });

  test("requires an explicit checkpoint before an ordinary unmount", () => {
    const provider = new FakeProfileVolumeProvider();
    const volumes = new ProfileVolumeService(provider);
    const identity = volumes.create("space-a", "profile-a");
    volumes.mount(input(identity.volumeId));

    expect(() => volumes.unmount(input(identity.volumeId))).toThrow(
      /must be checkpointed before unmount/
    );
    expect(provider.unmounted).toHaveLength(0);
  });

  test("rejects foreign volume/profile and stale runtime credentials", () => {
    const provider = new FakeProfileVolumeProvider();
    const volumes = new ProfileVolumeService(provider);
    const identity = volumes.create("space-a", "profile-a");
    volumes.create("space-b", "profile-b");
    volumes.mount(input(identity.volumeId));

    expect(() =>
      volumes.mount(
        input(identity.volumeId, { spaceId: "space-b", profileRef: "profile-b" })
      )
    ).toThrow(/identity is invalid/);
    expect(() =>
      volumes.checkpoint(input(identity.volumeId, { profileRef: "profile-other" }))
    ).toThrow(/identity is invalid/);
    expect(() =>
      volumes.checkpoint(input(identity.volumeId, { runtimeId: "runtime-old", generation: 1 }))
    ).toThrow(/writer is not current/);
    expect(() =>
      volumes.mount(input(identity.volumeId, { runtimeId: "runtime-old", generation: 1 }))
    ).toThrow(/stale or already occupied/);
  });

  test("does not let a lower generation or wrong runtime unmount the current writer", () => {
    const provider = new FakeProfileVolumeProvider();
    const volumes = new ProfileVolumeService(provider);
    const identity = volumes.create("space-a", "profile-a");
    volumes.mount(input(identity.volumeId, { runtimeId: "runtime-new", generation: 3 }));

    expect(() =>
      volumes.mount(input(identity.volumeId, { runtimeId: "runtime-old", generation: 2 }))
    ).toThrow(/stale or already occupied/);
    expect(() =>
      volumes.unmount(input(identity.volumeId, { runtimeId: "runtime-old", generation: 3 }))
    ).toThrow(/writer is not current/);
    expect(provider.fencedWriters).toHaveLength(0);
  });
});
