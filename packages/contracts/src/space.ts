import { ContractErrorException } from "./error";
import type { Space, SpaceLifecycleState } from "./types";

const SPACE_TRANSITIONS: Record<SpaceLifecycleState, readonly SpaceLifecycleState[]> = {
  active: ["active", "stopped", "failed"],
  stopped: ["stopped", "active", "failed"],
  failed: ["failed", "stopped", "active"]
};

function assertNonEmpty(value: unknown, field: string): void {
  if (typeof value !== "string" || value.trim().length === 0) {
    throw new ContractErrorException("INVALID_ARGUMENT", field + " must not be empty");
  }
}

export function validateSpace(space: Space): void {
  assertNonEmpty(space.id, "space.id");
  assertNonEmpty(space.teamId, "space.teamId");
  assertNonEmpty(space.ownerId, "space.ownerId");
  assertNonEmpty(space.profileRef, "space.profileRef");
  if (space.location !== "local" && space.location !== "cloud") {
    throw new ContractErrorException("INVALID_ARGUMENT", "space.location is invalid");
  }
  if (!Number.isInteger(space.runtimeGeneration) || space.runtimeGeneration < 0) {
    throw new ContractErrorException(
      "INVALID_ARGUMENT",
      "space.runtimeGeneration must be a non-negative integer"
    );
  }
  if (!SPACE_TRANSITIONS[space.lifecycleState]) {
    throw new ContractErrorException("INVALID_ARGUMENT", "space.lifecycleState is invalid");
  }
}

export function canTransitionSpace(
  current: SpaceLifecycleState,
  next: SpaceLifecycleState
): boolean {
  return SPACE_TRANSITIONS[current].includes(next);
}

export function transitionSpace(space: Space, next: SpaceLifecycleState): Space {
  validateSpace(space);
  if (!canTransitionSpace(space.lifecycleState, next)) {
    throw new ContractErrorException(
      "INVALID_ARGUMENT",
      "Space cannot transition from " + space.lifecycleState + " to " + next
    );
  }
  return { ...space, lifecycleState: next };
}

export function replaceSpaceRuntime(space: Space, runtimeGeneration: number): Space {
  validateSpace(space);
  if (!Number.isInteger(runtimeGeneration) || runtimeGeneration <= space.runtimeGeneration) {
    throw new ContractErrorException(
      "RUNTIME_REPLACED",
      "Replacement runtime generation must increase monotonically"
    );
  }
  return {
    ...space,
    runtimeGeneration,
    lifecycleState: "active"
  };
}
