import { describe, expect, test } from "bun:test";
import { SpaceAuthorizationService, SpaceRegistry } from "../src";

describe("control-plane Space authorization", () => {
  test("enforces team-scoped capabilities", () => {
    const spaces = new SpaceRegistry();
    const space = spaces.create({
      teamId: "team-a",
      ownerId: "owner-a",
      profileRef: "profile-a",
      location: "local"
    });
    const authorization = new SpaceAuthorizationService(spaces);

    authorization.grantOwner(space, 1_000);
    authorization.grant({
      spaceId: space.id,
      subjectId: "member-a",
      teamId: "team-a",
      role: "member",
      nowMs: 1_001
    }, { subjectId: "owner-a", teamId: "team-a" });
    authorization.grant({
      spaceId: space.id,
      subjectId: "agent-a",
      teamId: "team-a",
      role: "agent",
      nowMs: 1_002
    }, { subjectId: "owner-a", teamId: "team-a" });

    expect(authorization.isAuthorized({
      spaceId: space.id,
      subjectId: "owner-a",
      teamId: "team-a",
      capability: "manage"
    })).toBe(true);
    expect(authorization.isAuthorized({
      spaceId: space.id,
      subjectId: "member-a",
      teamId: "team-a",
      capability: "observe"
    })).toBe(true);
    expect(authorization.isAuthorized({
      spaceId: space.id,
      subjectId: "member-a",
      teamId: "team-a",
      capability: "control"
    })).toBe(false);
    expect(authorization.isAuthorized({
      spaceId: space.id,
      subjectId: "agent-a",
      teamId: "team-a",
      capability: "control"
    })).toBe(true);
    expect(authorization.isAuthorized({
      spaceId: space.id,
      subjectId: "agent-a",
      teamId: "team-b",
      capability: "control"
    })).toBe(false);
  });

  test("denies unknown subjects and supports revocation", () => {
    const spaces = new SpaceRegistry();
    const space = spaces.create({
      teamId: "team-a",
      ownerId: "owner-a",
      profileRef: "profile-a",
      location: "cloud"
    });
    const authorization = new SpaceAuthorizationService(spaces);
    authorization.grantOwner(space, 900);

    expect(authorization.isAuthorized({
      spaceId: space.id,
      subjectId: "unknown",
      capability: "observe"
    })).toBe(false);
    authorization.grant({
      spaceId: space.id,
      subjectId: "agent-a",
      teamId: "team-a",
      role: "agent",
      nowMs: 1_000
    }, { subjectId: "owner-a", teamId: "team-a" });
    expect(authorization.isAuthorized({
      spaceId: space.id,
      subjectId: "agent-a",
      capability: "control"
    })).toBe(true);
    authorization.revoke(space.id, "agent-a", { subjectId: "owner-a", teamId: "team-a" });
    expect(authorization.isAuthorized({
      spaceId: space.id,
      subjectId: "agent-a",
      capability: "control"
    })).toBe(false);
  });

  test("requires a manager for membership changes and invalidates deleted Spaces", () => {
    const spaces = new SpaceRegistry();
    const space = spaces.create({
      teamId: "team-a",
      ownerId: "owner-a",
      profileRef: "profile-a",
      location: "local"
    });
    const authorization = new SpaceAuthorizationService(spaces);
    authorization.grantOwner(space, 1_000);

    expect(() => authorization.grant({
      spaceId: space.id,
      subjectId: "agent-a",
      teamId: "team-a",
      role: "agent",
      nowMs: 1_001
    }, { subjectId: "agent-a", teamId: "team-a" })).toThrow();

    authorization.requestDelete(space.id, { subjectId: "owner-a", teamId: "team-a" }, 2_000);
    expect(authorization.isAuthorized({
      spaceId: space.id,
      subjectId: "owner-a",
      teamId: "team-a",
      capability: "control"
    })).toBe(false);
    authorization.finalizeDelete(space.id, { subjectId: "owner-a", teamId: "team-a" });
    expect(authorization.isAuthorized({
      spaceId: space.id,
      subjectId: "owner-a",
      teamId: "team-a",
      capability: "manage"
    })).toBe(false);
  });
});
