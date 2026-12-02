import {
  ContractErrorException,
  validateSpace,
  type Space,
  type SpaceLifecycleState,
  type SpaceLocation
} from "@cloud-chrome/contracts";

export type SpaceDeletionState = "active" | "deletion_requested";

export interface SpaceRecord extends Space {
  runtimeHost?: "native-client";
  deletionState: SpaceDeletionState;
  deletionRequestedAtMs?: number;
}

export interface CreateSpaceInput {
  id?: string;
  teamId: string;
  ownerId: string;
  profileRef: string;
  location: SpaceLocation;
  runtimeGeneration?: number;
  runtimeHost?: "native-client";
}

export interface RuntimeGenerationSink {
  advanceRuntimeGeneration(spaceId: string, runtimeGeneration: number): SpaceRecord;
}

export class SpaceRegistry {
  private readonly spaces = new Map<string, SpaceRecord>();
  private nextGeneratedId = 1;

  create(input: CreateSpaceInput): SpaceRecord {
    const id = input.id ?? "space-" + this.nextGeneratedId++;
    if (this.spaces.has(id)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Space already exists");
    }

    const space: SpaceRecord = {
      id,
      teamId: input.teamId,
      ownerId: input.ownerId,
      profileRef: input.profileRef,
      location: input.location,
      ...(input.runtimeHost ? { runtimeHost: input.runtimeHost } : {}),
      runtimeGeneration: input.runtimeGeneration ?? 1,
      lifecycleState: "active",
      deletionState: "active"
    };
    validateSpace(space);
    validateRuntimeHost(space);
    this.spaces.set(id, space);
    return cloneSpace(space);
  }

  get(spaceId: string): SpaceRecord | undefined {
    const space = this.spaces.get(spaceId);
    return space === undefined ? undefined : cloneSpace(space);
  }

  list(teamId?: string): SpaceRecord[] {
    return [...this.spaces.values()]
      .filter((space) => teamId === undefined || space.teamId === teamId)
      .filter((space) => space.deletionState !== "deletion_requested")
      .map(cloneSpace);
  }

  snapshot(): SpaceRecord[] {
    return [...this.spaces.values()].map(cloneSpace);
  }

  restore(records: readonly SpaceRecord[]): void {
    const seen = new Set<string>();
    for (const record of records) {
      if (seen.has(record.id)) {
        throw new ContractErrorException("INVALID_ARGUMENT", "Duplicate Space in snapshot");
      }
      validateSpace(record);
      validateRuntimeHost(record);
      if (
        record.deletionState !== "active" &&
        record.deletionState !== "deletion_requested"
      ) {
        throw new ContractErrorException("INVALID_ARGUMENT", "Space deletion state is invalid");
      }
      if (
        record.deletionRequestedAtMs !== undefined &&
        !Number.isFinite(record.deletionRequestedAtMs)
      ) {
        throw new ContractErrorException("INVALID_ARGUMENT", "Space deletion time is invalid");
      }
      seen.add(record.id);
    }

    this.spaces.clear();
    let nextGeneratedId = 1;
    for (const record of records) {
      this.spaces.set(record.id, cloneSpace(record));
      const match = /^space-(\d+)$/.exec(record.id);
      if (match !== null) {
        nextGeneratedId = Math.max(nextGeneratedId, Number(match[1]) + 1);
      }
    }
    this.nextGeneratedId = nextGeneratedId;
  }

  transitionLifecycle(spaceId: string, lifecycleState: SpaceLifecycleState): SpaceRecord {
    const space = this.require(spaceId);
    const updated: SpaceRecord = { ...space, lifecycleState };
    validateSpace(updated);
    this.spaces.set(spaceId, updated);
    return cloneSpace(updated);
  }

  advanceRuntimeGeneration(spaceId: string, runtimeGeneration: number): SpaceRecord {
    const space = this.require(spaceId);
    if (!Number.isInteger(runtimeGeneration) || runtimeGeneration < space.runtimeGeneration) {
      throw new ContractErrorException(
        "INVALID_ARGUMENT",
        "Runtime generation cannot move backwards"
      );
    }
    const updated: SpaceRecord = { ...space, runtimeGeneration };
    validateSpace(updated);
    this.spaces.set(spaceId, updated);
    return cloneSpace(updated);
  }

  requestDelete(spaceId: string, requesterId: string, nowMs: number): SpaceRecord {
    const space = this.require(spaceId);
    if (space.ownerId !== requesterId) {
      throw new ContractErrorException("NOT_AUTHORIZED", "Only the Space owner can request deletion");
    }
    const updated: SpaceRecord = {
      ...space,
      deletionState: "deletion_requested",
      deletionRequestedAtMs: nowMs
    };
    this.spaces.set(spaceId, updated);
    return cloneSpace(updated);
  }

  finalizeDelete(spaceId: string): SpaceRecord {
    const space = this.require(spaceId);
    if (space.deletionState !== "deletion_requested") {
      throw new ContractErrorException(
        "INVALID_ARGUMENT",
        "Space deletion requires an explicit request"
      );
    }
    this.spaces.delete(spaceId);
    return cloneSpace(space);
  }

  require(spaceId: string): SpaceRecord {
    const space = this.spaces.get(spaceId);
    if (space === undefined) {
      throw new ContractErrorException("NOT_AUTHORIZED", "Space does not exist");
    }
    return cloneSpace(space);
  }
}

function cloneSpace(space: SpaceRecord): SpaceRecord {
  return { ...space };
}

export function validateRuntimeHost(space: SpaceRecord): void {
  if (space.runtimeHost !== undefined && (space.runtimeHost !== "native-client" || space.location !== "local")) {
    throw new ContractErrorException("INVALID_ARGUMENT", "Native client runtimes require a local Space");
  }
}
