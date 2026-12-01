import { describe, expect, test } from "bun:test";
import { ContractErrorException } from "@cloud-chrome/contracts";
import {
  SpaceAclService,
  WorkerTokenService
} from "../src/auth";
import type { AuthenticatedSubject } from "../src/auth/session";
import { SpaceAuthorizationService } from "../src/authorization";
import { SpaceRegistry } from "../src/spaces";

describe("control-plane worker-token claims", () => {
  test("checks audience, Space, runtime, operation, expiry, and revocation", () => {
    const tokens = new WorkerTokenService(100);
    const issued = tokens.issue({
      subjectId: "subject-a",
      sessionId: "session-a",
      audience: "worker-control",
      spaceId: "space-a",
      runtimeGeneration: 7,
      operation: "page.control",
      nowMs: 1_000,
      ttlMs: 50
    });

    expect(tokens.check({
      token: issued.token,
      audience: "worker-control",
      spaceId: "space-a",
      runtimeGeneration: 7,
      operation: "page.control",
      nowMs: 1_049
    })).toEqual(issued.claims);

    for (const mismatch of [
      { audience: "other-audience", spaceId: "space-a", runtimeGeneration: 7, operation: "page.control" },
      { audience: "worker-control", spaceId: "space-b", runtimeGeneration: 7, operation: "page.control" },
      { audience: "worker-control", spaceId: "space-a", runtimeGeneration: 7, operation: "page.observe" }
    ]) {
      const error = (() => {
        try {
          tokens.check({ ...mismatch, token: issued.token, nowMs: 1_049 });
          return undefined;
        } catch (value) {
          return value;
        }
      })();
      expect(error).toBeInstanceOf(ContractErrorException);
      expect(error).toMatchObject({ code: "NOT_AUTHORIZED" });
    }

    expect(thrown(() => tokens.check({
      token: issued.token,
      audience: "worker-control",
      spaceId: "space-a",
      runtimeGeneration: 8,
      operation: "page.control",
      nowMs: 1_049
    }))).toMatchObject({ code: "RUNTIME_REPLACED" });

    expect(thrown(() => tokens.check({
      token: issued.token,
      audience: "worker-control",
      spaceId: "space-a",
      runtimeGeneration: 7,
      operation: "page.control",
      nowMs: 1_050
    }))).toMatchObject({ code: "NOT_AUTHORIZED" });

    expect(tokens.revoke(issued.token)).toBe(true);
    expect(thrown(() => tokens.verify({
      token: issued.token,
      audience: "worker-control",
      spaceId: "space-a",
      runtimeGeneration: 7,
      operation: "page.control",
      nowMs: 1_001
    }))).toMatchObject({ code: "NOT_AUTHORIZED" });
  });

  test("supports logout/member-removal revocation without accepting foreign handles", () => {
    const tokens = new WorkerTokenService();
    const subjectToken = tokens.issue({
      subjectId: "subject-a",
      sessionId: "session-a",
      audience: "worker-control",
      spaceId: "space-a",
      runtimeGeneration: 1,
      operation: "observe",
      nowMs: 2_000,
      ttlMs: 10
    });
    const sessionToken = tokens.issue({
      subjectId: "subject-b",
      sessionId: "session-a",
      audience: "worker-control",
      spaceId: "space-b",
      runtimeGeneration: 1,
      operation: "observe",
      nowMs: 2_000,
      ttlMs: 10
    });
    const otherSpaceToken = tokens.issue({
      subjectId: "subject-a",
      sessionId: "session-b",
      audience: "worker-control",
      spaceId: "space-b",
      runtimeGeneration: 1,
      operation: "observe",
      nowMs: 2_000,
      ttlMs: 10
    });

    expect(tokens.revokeSession("session-a")).toBe(2);
    expect(thrown(() => tokens.check({
      token: subjectToken.token,
      audience: "worker-control",
      spaceId: "space-a",
      runtimeGeneration: 1,
      operation: "observe",
      nowMs: 2_001
    }))).toMatchObject({ code: "NOT_AUTHORIZED" });
    expect(thrown(() => tokens.check({
      token: sessionToken.token,
      audience: "worker-control",
      spaceId: "space-b",
      runtimeGeneration: 1,
      operation: "observe",
      nowMs: 2_001
    }))).toMatchObject({ code: "NOT_AUTHORIZED" });

    expect(tokens.revokeSpaceSubject("space-b", "subject-a")).toBe(1);
    expect(thrown(() => tokens.check({
      token: otherSpaceToken.token,
      audience: "worker-control",
      spaceId: "space-b",
      runtimeGeneration: 1,
      operation: "observe",
      nowMs: 2_001
    }))).toMatchObject({ code: "NOT_AUTHORIZED" });
    expect(thrown(() => tokens.check({
      token: "foreign-token",
      audience: "worker-control",
      spaceId: "space-a",
      runtimeGeneration: 1,
      operation: "observe",
      nowMs: 2_001
    }))).toMatchObject({ code: "NOT_AUTHORIZED" });
  });

  test("offers an ACL-bound issuance/check path that fails after membership removal", () => {
    const spaces = new SpaceRegistry();
    const space = spaces.create({
      id: "space-authorized",
      teamId: "team-a",
      ownerId: "owner-a",
      profileRef: "profile-authorized",
      location: "cloud"
    });
    const authorization = new SpaceAuthorizationService(spaces);
    authorization.grantOwner(space, 1_000);
    authorization.grant({
      spaceId: space.id,
      subjectId: "subject-a",
      teamId: "team-a",
      role: "agent",
      nowMs: 1_001
    }, { subjectId: "owner-a", teamId: "team-a" });
    const access = new SpaceAclService(authorization);
    const subject: AuthenticatedSubject = {
      sessionId: "session-a",
      subjectId: "subject-a",
      issuedAtMs: 1_000,
      expiresAtMs: 2_000
    };
    const tokens = new WorkerTokenService();
    const token = tokens.issueForSubject(access, subject, {
      audience: "worker-control",
      spaceId: space.id,
      runtimeGeneration: 1,
      operation: "page.control",
      capability: "control",
      nowMs: 1_010,
      ttlMs: 100
    });

    expect(tokens.checkForSubject(access, subject, {
      token: token.token,
      audience: "worker-control",
      spaceId: space.id,
      runtimeGeneration: 1,
      operation: "page.control",
      capability: "control",
      nowMs: 1_011
    })).toEqual(token.claims);

    authorization.revoke(space.id, "subject-a", {
      subjectId: "owner-a",
      teamId: "team-a"
    });
    expect(thrown(() => tokens.checkForSubject(access, subject, {
      token: token.token,
      audience: "worker-control",
      spaceId: space.id,
      runtimeGeneration: 1,
      operation: "page.control",
      capability: "control",
      nowMs: 1_012
    }))).toMatchObject({ code: "NOT_AUTHORIZED" });
  });

  test("bounds worker-token lifetime and validates issuance input", () => {
    const tokens = new WorkerTokenService(10);
    expect(thrown(() => tokens.issue({
      subjectId: "subject-a",
      audience: "worker-control",
      spaceId: "space-a",
      runtimeGeneration: 1,
      operation: "observe",
      nowMs: 0,
      ttlMs: 11
    }))).toMatchObject({ code: "INVALID_ARGUMENT" });
    expect(thrown(() => tokens.issue({
      subjectId: "subject-a",
      audience: "worker-control",
      spaceId: "space-a",
      runtimeGeneration: 1,
      operation: "observe",
      nowMs: 0,
      ttlMs: 10,
      tokenId: ""
    }))).toMatchObject({ code: "INVALID_ARGUMENT" });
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
