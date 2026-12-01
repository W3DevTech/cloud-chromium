import { ContractErrorException } from "@cloud-chrome/contracts";

/**
 * Persistent storage identity for one Space. The identity survives runtime
 * replacement; the worker/runtime writer below does not.
 */
export interface ProfileVolumeIdentity {
  spaceId: string;
  volumeId: string;
  profileRef: string;
}

export interface ProfileVolumeWriter {
  spaceId: string;
  volumeId: string;
  profileRef: string;
  runtimeId: string;
  generation: number;
}

export interface ProfileVolumeMount {
  volume: ProfileVolumeIdentity;
  writer: ProfileVolumeWriter;
}

export interface ProfileVolumeCheckpoint {
  volume: ProfileVolumeIdentity;
  writer: ProfileVolumeWriter;
  checkpointVersion: number;
}

export interface ProfileVolumeRecord extends ProfileVolumeIdentity {
  checkpointVersion: number;
  mountedWriter?: ProfileVolumeWriter;
}

export interface ProfileVolumeProvider {
  ensureVolume(volume: ProfileVolumeIdentity): void;
  /** Return only after writes from this writer have been rejected. */
  fence(writer: ProfileVolumeWriter): void;
  mount(mount: ProfileVolumeMount): void;
  checkpoint(checkpoint: ProfileVolumeCheckpoint): void;
  unmount(mount: ProfileVolumeMount): void;
}

/**
 * Deterministic provider for control-plane tests. It models provider-side
 * exclusivity and fencing, but stores no files and performs no real mount.
 */
export class FakeProfileVolumeProvider implements ProfileVolumeProvider {
  readonly volumes: ProfileVolumeIdentity[] = [];
  readonly mounted: ProfileVolumeMount[] = [];
  readonly fencedWriters: ProfileVolumeWriter[] = [];
  readonly checkpoints: ProfileVolumeCheckpoint[] = [];
  readonly unmounted: ProfileVolumeMount[] = [];

  private readonly volumeById = new Map<string, ProfileVolumeIdentity>();
  private readonly mountedByVolumeId = new Map<string, ProfileVolumeMount>();

  ensureVolume(volume: ProfileVolumeIdentity): void {
    const existing = this.volumeById.get(volume.volumeId);
    if (existing !== undefined) {
      if (!sameVolume(existing, volume)) {
        throw new ContractErrorException("INVALID_ARGUMENT", "Volume identity is already bound");
      }
      return;
    }
    this.volumeById.set(volume.volumeId, cloneVolume(volume));
    this.volumes.push(cloneVolume(volume));
  }

  fence(writer: ProfileVolumeWriter): void {
    this.requireVolume(writer.volumeId, writer.spaceId, writer.profileRef);
    this.fencedWriters.push(cloneWriter(writer));
  }

  mount(mount: ProfileVolumeMount): void {
    this.requireVolume(
      mount.volume.volumeId,
      mount.volume.spaceId,
      mount.volume.profileRef
    );
    const existing = this.mountedByVolumeId.get(mount.volume.volumeId);
    if (existing !== undefined && !sameWriter(existing.writer, mount.writer)) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Profile volume is already mounted");
    }
    const cloned = cloneMount(mount);
    this.mountedByVolumeId.set(mount.volume.volumeId, cloned);
    this.mounted.push(cloned);
  }

  checkpoint(checkpoint: ProfileVolumeCheckpoint): void {
    this.requireVolume(
      checkpoint.volume.volumeId,
      checkpoint.volume.spaceId,
      checkpoint.volume.profileRef
    );
    this.checkpoints.push(cloneCheckpoint(checkpoint));
  }

  unmount(mount: ProfileVolumeMount): void {
    this.requireVolume(
      mount.volume.volumeId,
      mount.volume.spaceId,
      mount.volume.profileRef
    );
    const existing = this.mountedByVolumeId.get(mount.volume.volumeId);
    if (existing === undefined || !sameWriter(existing.writer, mount.writer)) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Profile volume writer is not mounted");
    }
    this.mountedByVolumeId.delete(mount.volume.volumeId);
    this.unmounted.push(cloneMount(mount));
  }

  private requireVolume(volumeId: string, spaceId: string, profileRef: string): void {
    const volume = this.volumeById.get(volumeId);
    if (
      volume === undefined ||
      volume.spaceId !== spaceId ||
      volume.profileRef !== profileRef
    ) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Profile volume identity is invalid");
    }
  }
}

/**
 * Owns the persistent Space-to-volume mapping and the single mounted writer.
 * This is an in-memory fixture only; it does not provide durable storage,
 * filesystem mounts, worker supervision, or cloud-provider guarantees.
 */
export class ProfileVolumeService {
  private readonly volumes = new Map<string, ManagedProfileVolume>();
  private nextVolumeId = 1;

  constructor(private readonly provider: ProfileVolumeProvider) {}

  create(spaceId: string, profileRef: string): ProfileVolumeIdentity {
    assertIdentifier(spaceId, "spaceId");
    assertIdentifier(profileRef, "profileRef");
    if (this.volumes.has(spaceId)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Space already has a profile volume");
    }

    const volume: ManagedProfileVolume = {
      spaceId,
      volumeId: "volume-" + this.nextVolumeId++,
      profileRef,
      checkpointVersion: 0
    };
    this.provider.ensureVolume(volume);
    this.volumes.set(spaceId, volume);
    return cloneRecord(volume);
  }

  get(spaceId: string): ProfileVolumeRecord | undefined {
    const volume = this.volumes.get(spaceId);
    return volume === undefined ? undefined : cloneRecord(volume);
  }

  require(spaceId: string): ProfileVolumeRecord {
    const volume = this.volumes.get(spaceId);
    if (volume === undefined) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Profile volume does not exist");
    }
    return cloneRecord(volume);
  }

  mount(input: ProfileVolumeMountInput): ProfileVolumeMount {
    const volume = this.requireMatchingVolume(input);
    const writer = this.toWriter(input, volume);
    const current = volume.mountedWriter;

    if (current !== undefined) {
      if (sameWriter(current, writer)) {
        return cloneMount({ volume, writer: current });
      }
      if (writer.generation <= current.generation) {
        throw new ContractErrorException(
          "RUNTIME_REPLACED",
          "Profile volume writer generation is stale or already occupied"
        );
      }

      // A newer generation may take over only after the provider has fenced
      // the old writer and released its mount.
      this.provider.fence(current);
      this.provider.unmount({ volume, writer: current });
      volume.mountedWriter = undefined;
    }

    const mount = { volume, writer };
    this.provider.mount(mount);
    volume.mountedWriter = cloneWriter(writer);
    volume.mountedAtCheckpointVersion = volume.checkpointVersion;
    return cloneMount(mount);
  }

  checkpoint(input: ProfileVolumeWriterInput): ProfileVolumeCheckpoint {
    const volume = this.requireMatchingVolume(input);
    const writer = this.requireCurrentWriter(volume, input);
    const checkpoint: ProfileVolumeCheckpoint = {
      volume,
      writer,
      checkpointVersion: volume.checkpointVersion + 1
    };
    this.provider.checkpoint(checkpoint);
    volume.checkpointVersion = checkpoint.checkpointVersion;
    return cloneCheckpoint(checkpoint);
  }

  unmount(input: ProfileVolumeWriterInput): ProfileVolumeRecord {
    const volume = this.requireMatchingVolume(input);
    const writer = this.requireCurrentWriter(volume, input);
    if (volume.checkpointVersion === volume.mountedAtCheckpointVersion) {
      throw new ContractErrorException(
        "INVALID_ARGUMENT",
        "Profile volume must be checkpointed before unmount"
      );
    }
    this.provider.fence(writer);
    this.provider.unmount({ volume, writer });
    volume.mountedWriter = undefined;
    volume.mountedAtCheckpointVersion = undefined;
    return cloneRecord(volume);
  }

  private requireMatchingVolume(input: ProfileVolumeWriterInput): ManagedProfileVolume {
    assertIdentifier(input.spaceId, "spaceId");
    assertIdentifier(input.volumeId, "volumeId");
    assertIdentifier(input.profileRef, "profileRef");
    const volume = this.volumes.get(input.spaceId);
    if (
      volume === undefined ||
      volume.volumeId !== input.volumeId ||
      volume.profileRef !== input.profileRef
    ) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Profile volume identity is invalid");
    }
    return volume;
  }

  private toWriter(
    input: ProfileVolumeMountInput,
    volume: ManagedProfileVolume
  ): ProfileVolumeWriter {
    assertIdentifier(input.runtimeId, "runtimeId");
    assertGeneration(input.generation);
    return {
      spaceId: volume.spaceId,
      volumeId: volume.volumeId,
      profileRef: volume.profileRef,
      runtimeId: input.runtimeId,
      generation: input.generation
    };
  }

  private requireCurrentWriter(
    volume: ManagedProfileVolume,
    input: ProfileVolumeWriterInput
  ): ProfileVolumeWriter {
    assertIdentifier(input.runtimeId, "runtimeId");
    assertGeneration(input.generation);
    const current = volume.mountedWriter;
    if (
      current === undefined ||
      current.runtimeId !== input.runtimeId ||
      current.generation !== input.generation
    ) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Profile volume writer is not current");
    }
    return cloneWriter(current);
  }
}

export interface ProfileVolumeMountInput extends ProfileVolumeWriterInput {}

export interface ProfileVolumeWriterInput {
  spaceId: string;
  volumeId: string;
  profileRef: string;
  runtimeId: string;
  generation: number;
}

interface ManagedProfileVolume extends ProfileVolumeIdentity {
  checkpointVersion: number;
  mountedWriter?: ProfileVolumeWriter;
  mountedAtCheckpointVersion?: number;
}

function assertIdentifier(value: string, field: string): void {
  if (typeof value !== "string" || value.trim().length === 0) {
    throw new ContractErrorException("INVALID_ARGUMENT", field + " must not be empty");
  }
}

function assertGeneration(generation: number): void {
  if (!Number.isInteger(generation) || generation < 0) {
    throw new ContractErrorException("INVALID_ARGUMENT", "generation must be a non-negative integer");
  }
}

function sameVolume(a: ProfileVolumeIdentity, b: ProfileVolumeIdentity): boolean {
  return a.spaceId === b.spaceId && a.volumeId === b.volumeId && a.profileRef === b.profileRef;
}

function sameWriter(a: ProfileVolumeWriter, b: ProfileVolumeWriter): boolean {
  return (
    sameVolume(a, b) &&
    a.runtimeId === b.runtimeId &&
    a.generation === b.generation
  );
}

function cloneVolume(volume: ProfileVolumeIdentity): ProfileVolumeIdentity {
  return { ...volume };
}

function cloneWriter(writer: ProfileVolumeWriter): ProfileVolumeWriter {
  return { ...writer };
}

function cloneMount(mount: ProfileVolumeMount): ProfileVolumeMount {
  return {
    volume: cloneVolume(mount.volume),
    writer: cloneWriter(mount.writer)
  };
}

function cloneCheckpoint(checkpoint: ProfileVolumeCheckpoint): ProfileVolumeCheckpoint {
  return {
    volume: cloneVolume(checkpoint.volume),
    writer: cloneWriter(checkpoint.writer),
    checkpointVersion: checkpoint.checkpointVersion
  };
}

function cloneRecord(volume: ManagedProfileVolume): ProfileVolumeRecord {
  return {
    spaceId: volume.spaceId,
    volumeId: volume.volumeId,
    profileRef: volume.profileRef,
    checkpointVersion: volume.checkpointVersion,
    ...(volume.mountedWriter === undefined
      ? {}
      : { mountedWriter: cloneWriter(volume.mountedWriter) })
  };
}
