import {
  ContractErrorException,
  type Space
} from "@cloud-chrome/contracts";
import type { SpaceRegistry, SpaceRecord } from "./spaces";

export type SpaceRole = "owner" | "member" | "agent";
export type SpaceCapability = "observe" | "control" | "manage";

export interface SpaceMembership {
  spaceId: string;
  subjectId: string;
  teamId: string;
  role: SpaceRole;
  capabilities: readonly SpaceCapability[];
  grantedAtMs: number;
}

export interface GrantMembershipInput {
  spaceId: string;
  subjectId: string;
  teamId: string;
  role: SpaceRole;
  capabilities?: readonly SpaceCapability[];
  nowMs: number;
}

export interface AuthorizationActor {
  subjectId: string;
  teamId: string;
}

export interface AuthorizationCheck {
  spaceId: string;
  subjectId: string;
  capability: SpaceCapability;
  teamId?: string;
}

const DEFAULT_CAPABILITIES: Record<SpaceRole, readonly SpaceCapability[]> = {
  owner: ["observe", "control", "manage"],
  member: ["observe"],
  agent: ["observe", "control"]
};

export class SpaceAuthorizationService {
  private readonly memberships = new Map<string, Map<string, SpaceMembership>>();

  constructor(private readonly spaces: SpaceRegistry) {}

  space(spaceId: string): SpaceRecord {
    return this.spaces.require(spaceId);
  }

  advanceRuntimeGeneration(
    spaceId: string, expectedGeneration: number, nextGeneration: number
  ): SpaceRecord {
    const current = this.spaces.require(spaceId);
    if (current.runtimeGeneration !== expectedGeneration ||
        nextGeneration !== expectedGeneration + 1) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Space runtime generation changed");
    }
    return this.spaces.advanceRuntimeGeneration(spaceId, nextGeneration);
  }

  grant(input: GrantMembershipInput, actor: AuthorizationActor): SpaceMembership {
    const space = this.spaces.require(input.spaceId);
    if (space.deletionState !== "active") {
      throw new ContractErrorException("INVALID_ARGUMENT", "Cannot grant access to a deleting Space");
    }
    this.assertAuthorized({
      spaceId: input.spaceId,
      subjectId: actor.subjectId,
      teamId: actor.teamId,
      capability: "manage"
    });
    if (space.teamId !== input.teamId) {
      throw new ContractErrorException("NOT_AUTHORIZED", "Membership team does not own the Space");
    }
    if (input.role === "owner" && input.subjectId !== space.ownerId) {
      throw new ContractErrorException("NOT_AUTHORIZED", "Only the Space owner can hold the owner role");
    }
    if (!Number.isFinite(input.nowMs)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Membership grant time is invalid");
    }

    return this.storeMembership({
      spaceId: input.spaceId,
      subjectId: input.subjectId,
      teamId: input.teamId,
      role: input.role,
      capabilities: [...(input.capabilities ?? DEFAULT_CAPABILITIES[input.role])],
      grantedAtMs: input.nowMs
    });
  }

  grantOwner(space: Space, nowMs: number): SpaceMembership {
    const current = this.spaces.require(space.id);
    if (
      current.ownerId !== space.ownerId ||
      current.teamId !== space.teamId ||
      current.deletionState !== "active"
    ) {
      throw new ContractErrorException("NOT_AUTHORIZED", "Space owner metadata is stale");
    }
    if (!Number.isFinite(nowMs)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Membership grant time is invalid");
    }

    return this.storeMembership({
      spaceId: space.id,
      subjectId: space.ownerId,
      teamId: space.teamId,
      role: "owner",
      capabilities: [...DEFAULT_CAPABILITIES.owner],
      grantedAtMs: nowMs
    });
  }

  revoke(spaceId: string, subjectId: string, actor: AuthorizationActor): void {
    this.assertAuthorized({
      spaceId,
      subjectId: actor.subjectId,
      teamId: actor.teamId,
      capability: "manage"
    });
    const membership = this.get(spaceId, subjectId);
    if (membership?.role === "owner") {
      throw new ContractErrorException("INVALID_ARGUMENT", "The Space owner cannot be revoked");
    }
    this.memberships.get(spaceId)?.delete(subjectId);
  }

  get(spaceId: string, subjectId: string): SpaceMembership | undefined {
    const membership = this.memberships.get(spaceId)?.get(subjectId);
    return membership === undefined ? undefined : cloneMembership(membership);
  }

  ownerActorForSpace(spaceId: string): AuthorizationActor {
    const space = this.spaces.require(spaceId);
    return { subjectId: space.ownerId, teamId: space.teamId };
  }

  list(spaceId: string): SpaceMembership[] {
    return [...(this.memberships.get(spaceId)?.values() ?? [])].map(cloneMembership);
  }

  snapshot(): SpaceMembership[] {
    return [...this.memberships.values()].flatMap((members) => (
      [...members.values()].map(cloneMembership)
    ));
  }

  restore(memberships: readonly SpaceMembership[]): void {
    const next = new Map<string, Map<string, SpaceMembership>>();
    for (const membership of memberships) {
      if (
        this.spaces.get(membership.spaceId) === undefined ||
        !isSpaceRole(membership.role) ||
        !Number.isFinite(membership.grantedAtMs) ||
        !Array.isArray(membership.capabilities) ||
        membership.capabilities.some((capability) => !isSpaceCapability(capability))
      ) {
        throw new ContractErrorException("INVALID_ARGUMENT", "Membership snapshot is invalid");
      }
      const space = this.spaces.require(membership.spaceId);
      if (space.teamId !== membership.teamId) {
        throw new ContractErrorException("INVALID_ARGUMENT", "Membership team is invalid");
      }
      const bySubject = next.get(membership.spaceId) ?? new Map<string, SpaceMembership>();
      if (bySubject.has(membership.subjectId)) {
        throw new ContractErrorException("INVALID_ARGUMENT", "Duplicate membership in snapshot");
      }
      bySubject.set(membership.subjectId, cloneMembership(membership));
      next.set(membership.spaceId, bySubject);
    }
    this.memberships.clear();
    for (const [spaceId, members] of next) {
      this.memberships.set(spaceId, members);
    }
  }

  isAuthorized(check: AuthorizationCheck): boolean {
    const space = this.spaces.get(check.spaceId);
    if (
      space === undefined ||
      (space.deletionState !== "active" && check.capability !== "manage")
    ) {
      return false;
    }
    const membership = this.get(check.spaceId, check.subjectId);
    return (
      membership !== undefined &&
      (check.teamId === undefined || membership.teamId === check.teamId) &&
      membership.capabilities.includes(check.capability)
    );
  }

  assertAuthorized(check: AuthorizationCheck): void {
    if (!this.isAuthorized(check)) {
      throw new ContractErrorException(
        "NOT_AUTHORIZED",
        "Subject " + check.subjectId + " is not authorized for " + check.capability
      );
    }
  }

  getSpace(
    spaceId: string,
    actor: AuthorizationActor,
    capability: SpaceCapability = "observe"
  ): Space {
    this.assertAuthorized({
      spaceId,
      subjectId: actor.subjectId,
      teamId: actor.teamId,
      capability
    });
    return this.spaces.require(spaceId);
  }

  listSpaces(actor: AuthorizationActor): Space[] {
    return this.spaces.list().filter((space) => this.isAuthorized({
      spaceId: space.id,
      subjectId: actor.subjectId,
      teamId: actor.teamId,
      capability: "observe"
    }));
  }

  transitionLifecycle(
    spaceId: string,
    lifecycleState: Space["lifecycleState"],
    actor: AuthorizationActor
  ): Space {
    this.assertAuthorized({
      spaceId,
      subjectId: actor.subjectId,
      teamId: actor.teamId,
      capability: "manage"
    });
    return this.spaces.transitionLifecycle(spaceId, lifecycleState);
  }

  requestDelete(spaceId: string, actor: AuthorizationActor, nowMs: number): Space {
    this.assertAuthorized({
      spaceId,
      subjectId: actor.subjectId,
      teamId: actor.teamId,
      capability: "manage"
    });
    return this.spaces.requestDelete(spaceId, actor.subjectId, nowMs);
  }

  finalizeDelete(spaceId: string, actor: AuthorizationActor): Space {
    this.assertAuthorized({
      spaceId,
      subjectId: actor.subjectId,
      teamId: actor.teamId,
      capability: "manage"
    });
    if (this.spaces.require(spaceId).ownerId !== actor.subjectId) {
      throw new ContractErrorException("NOT_AUTHORIZED", "Only the Space owner can finalize deletion");
    }
    return this.spaces.finalizeDelete(spaceId);
  }

  private storeMembership(membership: SpaceMembership): SpaceMembership {
    const bySubject = this.memberships.get(membership.spaceId) ?? new Map<string, SpaceMembership>();
    bySubject.set(membership.subjectId, membership);
    this.memberships.set(membership.spaceId, bySubject);
    return cloneMembership(membership);
  }
}

function cloneMembership(membership: SpaceMembership): SpaceMembership {
  return {
    ...membership,
    capabilities: [...membership.capabilities]
  };
}

function isSpaceRole(value: unknown): value is SpaceRole {
  return value === "owner" || value === "member" || value === "agent";
}

function isSpaceCapability(value: unknown): value is SpaceCapability {
  return value === "observe" || value === "control" || value === "manage";
}
