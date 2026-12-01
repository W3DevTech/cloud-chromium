import { describe, expect, test } from "bun:test";
import type { CommandEnvelope } from "@cloud-chrome/contracts";
import {
  InMemoryStore,
  LeaseService,
  SpaceAuthorizationService,
  SpaceRegistry
} from "../src";

describe("control-plane authorized lease evaluation", () => {
  test("requires team ACL and the current lease principal before dispatch", () => {
    const spaces = new SpaceRegistry();
    const space = spaces.create({
      teamId: "team-a",
      ownerId: "owner-a",
      profileRef: "profile-a",
      location: "cloud"
    });
    const authorization = new SpaceAuthorizationService(spaces);
    authorization.grantOwner(space, 1_000);
    authorization.grant({
      spaceId: space.id,
      subjectId: "agent-a",
      teamId: "team-a",
      role: "agent",
      nowMs: 1_001
    }, { subjectId: "owner-a", teamId: "team-a" });

    const leases = new LeaseService(new InMemoryStore(), authorization);
    const ownerLease = leases.grant({
      spaceId: space.id,
      principalId: "owner-a",
      holder: "human",
      runtimeGeneration: 1,
      nowMs: 1_000,
      ttlMs: 5_000
    }, { subjectId: "owner-a", teamId: "team-a" });
    const command: CommandEnvelope = {
      protocolVersion: "v1",
      requestId: "authorized-1",
      spaceId: space.id,
      expectedEpoch: ownerLease.epoch,
      expectedRuntimeGeneration: ownerLease.runtimeGeneration,
      method: "page.goto",
      params: { url: "https://example.test" },
      deadlineMs: 9_000
    };

    expect(leases.evaluateAuthorized(command, {
      subjectId: "agent-a",
      teamId: "team-a"
    }, 1_100).errorCode).toBe("NOT_AUTHORIZED");
    expect(leases.evaluateAuthorized(command, {
      subjectId: "owner-a",
      teamId: "team-b"
    }, 1_100).errorCode).toBe("NOT_AUTHORIZED");
    expect(leases.evaluateAuthorized(command, {
      subjectId: "owner-a",
      teamId: "team-a"
    }, 1_100).status).toBe("applied");

    const agentLease = leases.grant({
      spaceId: space.id,
      principalId: "agent-a",
      holder: "agent",
      runtimeGeneration: 1,
      nowMs: 1_200,
      ttlMs: 5_000
    }, { subjectId: "owner-a", teamId: "team-a" });
    expect(leases.evaluateAuthorized({ ...command, expectedEpoch: agentLease.epoch }, {
      subjectId: "agent-a",
      teamId: "team-a"
    }, 1_300).status).toBe("applied");
  });
});
