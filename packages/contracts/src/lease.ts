import type { Lease } from "./types";

export interface LeaseGrantInput {
  spaceId: string;
  principalId: string;
  holder: "human" | "agent";
  nowMs: number;
  ttlMs: number;
  runtimeGeneration: number;
}

export function grantInitialLease(input: LeaseGrantInput): Lease {
  return {
    spaceId: input.spaceId,
    holder: input.holder,
    principalId: input.principalId,
    epoch: 1,
    expiresAtMs: input.nowMs + input.ttlMs,
    runtimeGeneration: input.runtimeGeneration
  };
}

export function takeoverLease(current: Lease, input: LeaseGrantInput): Lease {
  if (current.spaceId !== input.spaceId) {
    throw new Error("space_mismatch");
  }
  return {
    spaceId: input.spaceId,
    holder: input.holder,
    principalId: input.principalId,
    epoch: current.epoch + 1,
    expiresAtMs: input.nowMs + input.ttlMs,
    runtimeGeneration: input.runtimeGeneration
  };
}

export function assertCommandLease(input: {
  commandEpoch: number;
  commandRuntimeGeneration: number;
  lease: Lease;
  nowMs: number;
}): "ok" | "lease_stale" | "runtime_replaced" {
  if (input.lease.expiresAtMs <= input.nowMs) {
    return "lease_stale";
  }
  if (input.commandRuntimeGeneration !== input.lease.runtimeGeneration) {
    return "runtime_replaced";
  }
  if (input.commandEpoch !== input.lease.epoch) {
    return "lease_stale";
  }
  return "ok";
}
