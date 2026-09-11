import { describe, expect, test } from "bun:test";
import { CloudChromeClient, SpaceHandle } from "../../packages/sdk/src";
import type { CommandEnvelope, Receipt } from "../../packages/contracts/src";
import { InMemoryStore, LeaseService } from "../../services/control-plane/src";

class FakeTransport {
  constructor(private readonly leases: LeaseService) {}

  async send<TParams>(command: CommandEnvelope<TParams>): Promise<Receipt> {
    return this.leases.evaluate(command, 10_000);
  }
}

describe("contracts + leases integration", () => {
  test("space command succeeds with current epoch and fails after takeover", async () => {
    const store = new InMemoryStore();
    const leaseService = new LeaseService(store);

    const first = leaseService.grant({
      spaceId: "space-int-1",
      principalId: "human-1",
      holder: "human",
      runtimeGeneration: 1,
      nowMs: 1_000,
      ttlMs: 30_000
    });

    const transport = new FakeTransport(leaseService);
    const client = new CloudChromeClient(transport);
    const space = new SpaceHandle(client, "space-int-1", first.epoch, first.runtimeGeneration);

    const ok = await space.goto("https://example.com");
    expect(ok.status).toBe("applied");

    leaseService.grant({
      spaceId: "space-int-1",
      principalId: "agent-1",
      holder: "agent",
      runtimeGeneration: 1,
      nowMs: 2_000,
      ttlMs: 30_000
    });

    const stale = await space.goto("https://example.org");
    expect(stale.status).toBe("failed");
    expect(stale.errorCode).toBe("LEASE_STALE");
  });
});
