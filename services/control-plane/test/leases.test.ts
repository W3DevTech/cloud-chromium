import { describe, expect, test } from "bun:test";
import type { CommandEnvelope } from "@cloud-chrome/contracts";
import { InMemoryStore, LeaseService } from "../src";

describe("control-plane lease service", () => {
  test("rejects stale epoch after takeover", () => {
    const store = new InMemoryStore();
    const leases = new LeaseService(store);

    leases.grant({
      spaceId: "space-a",
      principalId: "human-a",
      holder: "human",
      runtimeGeneration: 3,
      nowMs: 1_000,
      ttlMs: 5_000
    });

    const second = leases.grant({
      spaceId: "space-a",
      principalId: "agent-a",
      holder: "agent",
      runtimeGeneration: 3,
      nowMs: 1_100,
      ttlMs: 5_000
    });

    const staleCommand: CommandEnvelope<{ url: string }> = {
      protocolVersion: "v1",
      requestId: "req-stale",
      spaceId: "space-a",
      expectedEpoch: second.epoch - 1,
      expectedRuntimeGeneration: 3,
      method: "page.goto",
      params: { url: "https://example.com" },
      deadlineMs: 9_000
    };

    const receipt = leases.evaluate(staleCommand, 1_200);
    expect(receipt.status).toBe("failed");
    expect(receipt.errorCode).toBe("LEASE_STALE");
  });
});
