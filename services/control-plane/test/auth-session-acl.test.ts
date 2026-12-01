import { describe, expect, test } from "bun:test";
import { ContractErrorException } from "@cloud-chrome/contracts";
import { DeterministicTestProvider } from "@cloud-chrome/identity";
import {
  SpaceAclService,
  authenticateProductSession
} from "../src/auth";
import { SpaceAuthorizationService } from "../src/authorization";
import { SpaceRegistry } from "../src/spaces";

describe("control-plane product sessions and Space ACL", () => {
  test("maps an authenticated subject to stored membership without trusting team claims", async () => {
    const provider = new DeterministicTestProvider({ nowMs: 1_000 });
    const start = provider.beginLogin({ redirectUri: "cloud-chrome://login" });
    const code = provider.approveLogin({ flowId: start.flowId, subjectId: "subject-a" });
    const session = await provider.completeLogin({
      flowId: start.flowId,
      redirectUri: "cloud-chrome://login",
      state: start.state,
      code
    });
    const subject = await authenticateProductSession(provider, {
      sessionId: session.sessionId,
      nowMs: 1_001
    });

    const spaces = new SpaceRegistry();
    const spaceA = spaces.create({
      id: "space-a",
      teamId: "team-a",
      ownerId: "owner-a",
      profileRef: "profile-a",
      location: "cloud"
    });
    const spaceB = spaces.create({
      id: "space-b",
      teamId: "team-b",
      ownerId: "owner-b",
      profileRef: "profile-b",
      location: "cloud"
    });
    const authorization = new SpaceAuthorizationService(spaces);
    authorization.grantOwner(spaceA, 1_000);
    authorization.grantOwner(spaceB, 1_000);
    authorization.grant({
      spaceId: spaceA.id,
      subjectId: "subject-a",
      teamId: "team-a",
      role: "agent",
      nowMs: 1_001
    }, { subjectId: "owner-a", teamId: "team-a" });

    const acl = new SpaceAclService(authorization);
    expect(acl.resolveMembership(subject, spaceA.id, 1_002, "control")).toMatchObject({
      spaceId: spaceA.id,
      subjectId: "subject-a",
      teamId: "team-a",
      role: "agent"
    });
    expect(acl.requireActor(subject, {
      spaceId: spaceA.id,
      nowMs: 1_002,
      capability: "control"
    })).toEqual({ subjectId: "subject-a", teamId: "team-a" });
    expect(acl.listSpaces(subject, 1_002).map((space) => space.id)).toEqual([spaceA.id]);

    expect(acl.isAuthorized(subject, {
      spaceId: spaceB.id,
      nowMs: 1_002,
      capability: "observe"
    })).toBe(false);
    expect(thrown(() => acl.requireMembership(subject, {
      spaceId: spaceB.id,
      nowMs: 1_002,
      capability: "observe"
    }))).toMatchObject({ code: "NOT_AUTHORIZED" });

    authorization.revoke(spaceA.id, "subject-a", {
      subjectId: "owner-a",
      teamId: "team-a"
    });
    expect(acl.isAuthorized(subject, {
      spaceId: spaceA.id,
      nowMs: 1_003,
      capability: "control"
    })).toBe(false);
  });

  test("rejects missing, expired, malformed, and website-cookie credentials", async () => {
    const provider = new DeterministicTestProvider({ nowMs: 10_000, sessionTtlMs: 10 });

    await expect(authenticateProductSession(provider, {
      sessionId: "website-cookie-value",
      nowMs: 10_000
    })).rejects.toMatchObject({ code: "NOT_AUTHORIZED" });

    await expect(authenticateProductSession(provider, {
      sessionId: "",
      nowMs: 10_000
    })).rejects.toMatchObject({ code: "INVALID_ARGUMENT" });

    const start = provider.beginLogin({ redirectUri: "cloud-chrome://login" });
    const code = provider.approveLogin({ flowId: start.flowId, subjectId: "subject-expiring" });
    const session = provider.completeLogin({
      flowId: start.flowId,
      redirectUri: "cloud-chrome://login",
      state: start.state,
      code
    });
    const expired = await authenticateProductSession(provider, {
      sessionId: session.sessionId,
      nowMs: 10_010
    }).catch((error: unknown) => error);
    expect(expired).toBeInstanceOf(ContractErrorException);
    expect(expired).toMatchObject({ code: "NOT_AUTHORIZED" });
  });
});

function thrown(action: () => unknown): unknown {
  try {
    action();
    return undefined;
  } catch (error) {
    return error;
  }
}
