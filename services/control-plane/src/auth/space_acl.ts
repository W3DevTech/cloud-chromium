import {
  ContractErrorException,
  type Space
} from "@cloud-chrome/contracts";
import type {
  AuthorizationActor,
  SpaceAuthorizationService,
  SpaceCapability,
  SpaceMembership
} from "../authorization";
import {
  assertSubjectSessionActive,
  type AuthenticatedSubject
} from "./session";

export interface RequireSpaceMembershipInput {
  spaceId: string;
  nowMs: number;
  capability?: SpaceCapability;
}

/**
 * Adapter from a verified product subject to the existing Space ACL.
 *
 * Team identity is read from the stored membership. It is never accepted from
 * a caller-provided email, team claim, or website cookie.
 */
export class SpaceAclService {
  constructor(private readonly authorization: SpaceAuthorizationService) {}

  requireMembership(
    subject: AuthenticatedSubject,
    input: RequireSpaceMembershipInput
  ): SpaceMembership {
    assertSubjectSessionActive(subject, input.nowMs);
    assertIdentifier(input.spaceId, "spaceId");
    const capability = input.capability ?? "observe";
    if (!isSpaceCapability(capability)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "capability is invalid");
    }

    if (!this.authorization.isAuthorized({
      spaceId: input.spaceId,
      subjectId: subject.subjectId,
      capability
    })) {
      throw new ContractErrorException(
        "NOT_AUTHORIZED",
        "Subject is not a member of the requested Space"
      );
    }

    const membership = this.authorization.get(input.spaceId, subject.subjectId);
    if (membership === undefined) {
      // Keep the lookup and the authorization check separate: a future ACL
      // implementation must not accidentally treat a boolean check as a
      // membership record.
      throw new ContractErrorException(
        "NOT_AUTHORIZED",
        "Subject is not a member of the requested Space"
      );
    }
    return membership;
  }

  resolveMembership(
    subject: AuthenticatedSubject,
    spaceId: string,
    nowMs: number,
    capability: SpaceCapability = "observe"
  ): SpaceMembership {
    return this.requireMembership({
      ...subject,
      sessionId: subject.sessionId,
      subjectId: subject.subjectId
    }, { spaceId, nowMs, capability });
  }

  requireActor(
    subject: AuthenticatedSubject,
    input: RequireSpaceMembershipInput
  ): AuthorizationActor {
    const membership = this.requireMembership(subject, input);
    return {
      subjectId: subject.subjectId,
      teamId: membership.teamId
    };
  }

  requireOwningHumanObserver(
    subject: AuthenticatedSubject,
    spaceId: string,
    nowMs: number
  ): { actor: AuthorizationActor; teamId: string } {
    const membership = this.requireMembership(subject, { spaceId, nowMs, capability: "observe" });
    const space = this.authorization.getSpace(spaceId, {
      subjectId: subject.subjectId, teamId: membership.teamId
    }, "observe");
    if (membership.role !== "owner" || space.ownerId !== subject.subjectId ||
        space.teamId !== membership.teamId || space.location !== "cloud") {
      throw new ContractErrorException("NOT_AUTHORIZED", "Owner observation is unavailable for this Space");
    }
    return { actor: { subjectId: subject.subjectId, teamId: membership.teamId }, teamId: membership.teamId };
  }

  listSpaces(subject: AuthenticatedSubject, nowMs: number): Space[] {
    assertSubjectSessionActive(subject, nowMs);
    const seen = new Set<string>();
    const spaces: Space[] = [];
    for (const membership of this.authorization.snapshot()) {
      if (membership.subjectId !== subject.subjectId || seen.has(membership.spaceId)) {
        continue;
      }
      if (!this.authorization.isAuthorized({
        spaceId: membership.spaceId,
        subjectId: subject.subjectId,
        capability: "observe"
      })) {
        continue;
      }
      try {
        spaces.push(this.authorization.getSpace(
          membership.spaceId,
          { subjectId: subject.subjectId, teamId: membership.teamId },
          "observe"
        ));
        seen.add(membership.spaceId);
      } catch (error) {
        if (!(error instanceof ContractErrorException) || error.code !== "NOT_AUTHORIZED") {
          throw error;
        }
      }
    }
    return spaces;
  }

  isAuthorized(
    subject: AuthenticatedSubject,
    input: RequireSpaceMembershipInput
  ): boolean {
    try {
      this.requireMembership(subject, input);
      return true;
    } catch (error) {
      if (error instanceof ContractErrorException && error.code === "INVALID_ARGUMENT") {
        throw error;
      }
      return false;
    }
  }
}

function assertIdentifier(value: unknown, field: string): asserts value is string {
  if (typeof value !== "string" || value.trim().length === 0) {
    throw new ContractErrorException("INVALID_ARGUMENT", field + " must not be empty");
  }
}

function isSpaceCapability(value: unknown): value is SpaceCapability {
  return value === "observe" || value === "control" || value === "manage";
}
