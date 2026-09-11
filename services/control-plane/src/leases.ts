import {
  assertCommandLease,
  grantInitialLease,
  takeoverLease,
  type CommandEnvelope,
  type Lease,
  type Receipt
} from "@cloud-chrome/contracts";
import { InMemoryStore } from "./store";

export class LeaseService {
  constructor(private readonly store: InMemoryStore) {}

  grant(params: {
    spaceId: string;
    principalId: string;
    holder: "human" | "agent";
    runtimeGeneration: number;
    nowMs: number;
    ttlMs: number;
  }): Lease {
    const current = this.store.leases.get(params.spaceId);
    const next = current
      ? takeoverLease(current, params)
      : grantInitialLease(params);
    this.store.leases.set(params.spaceId, next);
    return next;
  }

  evaluate<TParams>(command: CommandEnvelope<TParams>, nowMs: number): Receipt {
    const lease = this.store.leases.get(command.spaceId);
    if (!lease) {
      return {
        requestId: command.requestId,
        status: "failed",
        errorCode: "NOT_AUTHORIZED",
        runtimeGeneration: command.expectedRuntimeGeneration
      };
    }

    const check = assertCommandLease({
      commandEpoch: command.expectedEpoch,
      commandRuntimeGeneration: command.expectedRuntimeGeneration,
      lease,
      nowMs
    });

    if (check === "runtime_replaced") {
      return {
        requestId: command.requestId,
        status: "failed",
        errorCode: "RUNTIME_REPLACED",
        runtimeGeneration: lease.runtimeGeneration
      };
    }
    if (check === "lease_stale") {
      return {
        requestId: command.requestId,
        status: "failed",
        errorCode: "LEASE_STALE",
        runtimeGeneration: lease.runtimeGeneration
      };
    }

    return {
      requestId: command.requestId,
      status: "applied",
      runtimeGeneration: lease.runtimeGeneration
    };
  }
}
