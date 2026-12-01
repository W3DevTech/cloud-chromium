import {
  ContractErrorException,
  transitionSpace,
  type SpaceLifecycleState
} from "@cloud-chrome/contracts";
import type { SpaceRecord, SpaceRegistry } from "./spaces";
import type { RuntimeAllocation, RuntimeService } from "./runtimes";
import type { ProfileVolumeService, ProfileVolumeWriterInput } from "./profile-volume";

/**
 * Coordinates Space lifecycle state with the deterministic runtime service.
 *
 * This is intentionally a local/in-memory scheduler seam. It does not claim
 * to provide worker supervision, durable retries, or cloud orchestration.
 */
export class RuntimeScheduler {
  constructor(
    private readonly spaces: SpaceRegistry,
    private readonly runtimes: RuntimeService,
    private readonly profileVolumes?: ProfileVolumeService
  ) {}

  open(spaceId: string, nowMs: number): RuntimeAllocation {
    const space = this.requireOpenableSpace(spaceId);
    const current = this.runtimes.get(spaceId);
    if (!isSameRuntime(current, space)) {
      this.checkpointProfile(spaceId, current);
    }
    const allocation = this.runtimes.allocate(space, nowMs);
    if (allocation.state === "running") {
      this.mountProfile(space, allocation);
    } else {
      this.unmountProfile(spaceId, current ?? allocation, false);
    }
    this.syncSpaceRuntime(spaceId, allocation);
    this.transitionLifecycle(
      spaceId,
      allocation.state === "failed" ? "failed" : "active"
    );
    return allocation;
  }

  stop(spaceId: string): RuntimeAllocation | undefined {
    this.spaces.require(spaceId);
    const current = this.runtimes.get(spaceId);
    const stopped = current === undefined ? undefined : this.runtimes.stop(spaceId);
    if (stopped !== undefined) {
      this.unmountProfile(spaceId, stopped);
      this.syncSpaceRuntime(spaceId, stopped);
    }
    this.transitionLifecycle(spaceId, "stopped");
    return stopped;
  }

  replace(spaceId: string, nowMs: number): RuntimeAllocation {
    const space = this.requireOpenableSpace(spaceId);
    const current = this.runtimes.get(spaceId);
    if (current === undefined) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Runtime is not current");
    }
    if (
      current.generation !== space.runtimeGeneration ||
      current.profileRef !== space.profileRef
    ) {
      throw new ContractErrorException(
        "RUNTIME_REPLACED",
        "Runtime does not match the current Space generation or profile"
      );
    }

    this.checkpointProfile(spaceId, current);
    const replacement = this.runtimes.replace(spaceId, nowMs);
    if (replacement.state === "running") {
      this.mountProfile(space, replacement);
    } else {
      this.unmountProfile(spaceId, current, false);
    }
    this.syncSpaceRuntime(spaceId, replacement);
    this.transitionLifecycle(
      spaceId,
      replacement.state === "failed" ? "failed" : "active"
    );
    return replacement;
  }

  reconcile(nowMs: number): RuntimeAllocation[] {
    const stopped = this.runtimes.reconcile(nowMs);
    for (const allocation of stopped) {
      this.unmountProfile(allocation.spaceId, allocation);
      this.syncSpaceRuntime(allocation.spaceId, allocation);
      this.transitionLifecycle(allocation.spaceId, "stopped");
    }
    return stopped;
  }

  private requireOpenableSpace(spaceId: string): SpaceRecord {
    const space = this.spaces.require(spaceId);
    if (space.deletionState === "deletion_requested") {
      throw new ContractErrorException(
        "NOT_AUTHORIZED",
        "A Space pending deletion cannot be opened or replaced"
      );
    }
    return space;
  }

  private syncSpaceRuntime(spaceId: string, allocation: RuntimeAllocation): void {
    const space = this.spaces.require(spaceId);
    if (allocation.generation < space.runtimeGeneration) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Runtime generation is stale");
    }
    if (allocation.generation > space.runtimeGeneration) {
      this.spaces.advanceRuntimeGeneration(spaceId, allocation.generation);
    }
  }

  private transitionLifecycle(spaceId: string, next: SpaceLifecycleState): void {
    const current = this.spaces.require(spaceId);
    const transitioned = transitionSpace(current, next);
    this.spaces.transitionLifecycle(spaceId, transitioned.lifecycleState);
  }

  private mountProfile(
    space: SpaceRecord,
    allocation: RuntimeAllocation
  ): void {
    if (this.profileVolumes === undefined) {
      return;
    }
    const volume = this.profileVolumes.get(space.id)
      ?? this.profileVolumes.create(space.id, space.profileRef);
    this.profileVolumes.mount({
      spaceId: space.id,
      volumeId: volume.volumeId,
      profileRef: space.profileRef,
      runtimeId: allocation.runtimeId,
      generation: allocation.generation
    });
  }

  private checkpointProfile(
    spaceId: string,
    allocation: RuntimeAllocation | undefined
  ): void {
    if (this.profileVolumes === undefined || allocation === undefined) {
      return;
    }
    const volume = this.profileVolumes.get(spaceId);
    if (
      volume?.mountedWriter === undefined ||
      volume.mountedWriter.runtimeId !== allocation.runtimeId ||
      volume.mountedWriter.generation !== allocation.generation
    ) {
      return;
    }
    this.profileVolumes.checkpoint(toProfileWriterInput(volume.volumeId, allocation));
  }

  private unmountProfile(
    spaceId: string,
    allocation: RuntimeAllocation,
    checkpoint = true
  ): void {
    if (this.profileVolumes === undefined) {
      return;
    }
    const volume = this.profileVolumes.get(spaceId);
    if (
      volume?.mountedWriter === undefined ||
      volume.mountedWriter.runtimeId !== allocation.runtimeId ||
      volume.mountedWriter.generation !== allocation.generation
    ) {
      return;
    }
    if (checkpoint) {
      this.checkpointProfile(spaceId, allocation);
    }
    this.profileVolumes.unmount(toProfileWriterInput(volume.volumeId, allocation));
  }
}

function isSameRuntime(
  allocation: RuntimeAllocation | undefined,
  space: SpaceRecord
): boolean {
  return allocation !== undefined &&
    (allocation.state === "running" || allocation.state === "disconnected") &&
    allocation.profileRef === space.profileRef &&
    allocation.generation === space.runtimeGeneration;
}

function toProfileWriterInput(
  volumeId: string,
  allocation: RuntimeAllocation
): ProfileVolumeWriterInput {
  return {
    spaceId: allocation.spaceId,
    volumeId,
    profileRef: allocation.profileRef,
    runtimeId: allocation.runtimeId,
    generation: allocation.generation
  };
}
