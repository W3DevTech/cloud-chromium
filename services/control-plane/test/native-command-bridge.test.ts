import { describe, expect, test } from "bun:test";
import { ContractErrorException, type CommandEnvelope } from "@cloud-chrome/contracts";
import { NativeCommandBridge } from "../src/native-command-bridge";
import type { NativeSpaceBinding } from "../src/native-control-ack";

const binding: NativeSpaceBinding = {
  spaceId: "local-space",
  localSpaceId: "browser-space",
  profileRef: "profile-1",
  runtimeGeneration: 3,
  channelToken: "channel-secret"
};

const command: CommandEnvelope = {
  protocolVersion: "v1",
  requestId: "page-list-1",
  method: "pages.list",
  params: {},
  spaceId: binding.spaceId,
  expectedEpoch: 5,
  expectedRuntimeGeneration: binding.runtimeGeneration,
  deadlineMs: Date.now() + 10_000
};

describe("native paired command bridge", () => {
  test("distinguishes an undelivered expiry from a missed result at the caller's deadline", async () => {
    const bridge = new NativeCommandBridge(() => 1000);
    const expiring = { ...command, deadlineMs: 1020 };
    const undelivered = bridge.apply(binding, "agent-1", expiring, () => {});
    await expect(undelivered).rejects.toMatchObject({ code: "DEADLINE_EXCEEDED" });
    expect(bridge.next(binding)).toBeUndefined();
    const delivered = bridge.apply(binding, "agent-1", expiring, () => {});
    expect(bridge.next(binding)?.command.requestId).toBe(command.requestId);
    await expect(delivered).rejects.toMatchObject({ code: "OUTCOME_UNKNOWN" });
    expect(bridge.next(binding)).toBeUndefined();
  });

  test("rechecks the originating session and authority before browser delivery", async () => {
    const bridge = new NativeCommandBridge();
    let active = true;
    const result = bridge.apply(binding, "agent-1", command, () => {
      if (!active) throw new ContractErrorException("NOT_AUTHORIZED", "SDK session expired");
    });
    active = false;

    expect(bridge.next(binding)).toBeUndefined();
    await expect(result).rejects.toMatchObject({ code: "NOT_AUTHORIZED" });
  });

  test("does not redeliver an effect after an uncertain first delivery", async () => {
    const bridge = new NativeCommandBridge();
    const result = bridge.apply(binding, "agent-1", command, () => undefined);
    expect(bridge.next(binding)?.requestId).toBeTruthy();
    expect(bridge.next(binding)).toBeUndefined();
    await expect(result).rejects.toMatchObject({ code: "OUTCOME_UNKNOWN" });
  });

  test("returns a result only when the original authority is still current", async () => {
    const bridge = new NativeCommandBridge();
    let current = true;
    const result = bridge.apply(binding, "agent-1", command, () => {
      if (!current) throw new ContractErrorException("LEASE_STALE", "Lease changed");
    });
    const delivered = bridge.next(binding)!;
    current = false;
    expect(bridge.complete(binding, delivered.requestId, { result: { pages: [] } }, undefined))
      .toBe("accepted");
    await expect(result).rejects.toMatchObject({ code: "LEASE_STALE" });
  });
});
