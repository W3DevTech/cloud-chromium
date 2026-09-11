import { describe, expect, test } from "bun:test";
import { assertCommandLease, grantInitialLease, takeoverLease } from "../src";

describe("lease contract", () => {
  test("takeover increments epoch and stale command is rejected", () => {
    const base = grantInitialLease({
      spaceId: "space-1",
      principalId: "user-a",
      holder: "human",
      nowMs: 1_000,
      ttlMs: 10_000,
      runtimeGeneration: 7
    });

    const next = takeoverLease(base, {
      spaceId: "space-1",
      principalId: "agent-1",
      holder: "agent",
      nowMs: 1_200,
      ttlMs: 10_000,
      runtimeGeneration: 7
    });

    expect(next.epoch).toBe(2);

    const stale = assertCommandLease({
      commandEpoch: 1,
      commandRuntimeGeneration: 7,
      lease: next,
      nowMs: 1_300
    });

    expect(stale).toBe("lease_stale");
  });

  test("runtime generation mismatch is rejected", () => {
    const lease = grantInitialLease({
      spaceId: "space-2",
      principalId: "agent-2",
      holder: "agent",
      nowMs: 1_000,
      ttlMs: 5_000,
      runtimeGeneration: 9
    });

    const result = assertCommandLease({
      commandEpoch: 1,
      commandRuntimeGeneration: 8,
      lease,
      nowMs: 1_001
    });

    expect(result).toBe("runtime_replaced");
  });
});
