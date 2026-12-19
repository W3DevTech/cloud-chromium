import {
  assertCommandLease,
  ContractErrorException,
  grantInitialLease,
  takeoverLease,
  type CommandEnvelope,
  type Lease,
  type Receipt
} from "@cloud-chrome/contracts";
import type {
  AuthorizationActor,
  SpaceAuthorizationService,
  SpaceCapability
} from "./authorization";
import { InMemoryStore } from "./store";

export type LeaseChangeListener = (lease: Lease) => void;

export class LeaseService {
  private readonly listeners = new Set<LeaseChangeListener>();

  constructor(
    private readonly store: InMemoryStore,
    private readonly authorization?: SpaceAuthorizationService
  ) {}

  /** Calls `listener` synchronously after every grant and expiry; returns a function that stops it. */
  onChange(listener: LeaseChangeListener): () => void {
    this.listeners.add(listener);
    return () => { this.listeners.delete(listener); };
  }

  private notify(lease: Lease): void {
    for (const listener of this.listeners) {
      try {
        listener({ ...lease });
      } catch {
        // An observer can never undo or block a lease change.
      }
    }
  }

  get(spaceId: string): Lease | undefined {
    const lease = this.store.leases.get(spaceId);
    return lease === undefined ? undefined : { ...lease };
  }

  grant(params: {
    spaceId: string;
    principalId: string;
    holder: "human" | "agent";
    runtimeGeneration: number;
    nowMs: number;
    ttlMs: number;
  }, actor?: AuthorizationActor): Lease {
    if (
      this.authorization !== undefined &&
      (actor === undefined ||
        !this.authorization.isAuthorized({
          spaceId: params.spaceId,
          subjectId: actor.subjectId,
          teamId: actor.teamId,
          capability: "manage"
        }) ||
        !this.authorization.isAuthorized({
          spaceId: params.spaceId,
          subjectId: params.principalId,
          teamId: actor.teamId,
          capability: "control"
        }))
    ) {
      throw new ContractErrorException("NOT_AUTHORIZED", "Lease grant is not authorized");
    }
    const current = this.store.leases.get(params.spaceId);
    const next = current
      ? takeoverLease(current, params)
      : grantInitialLease(params);
    this.store.leases.set(params.spaceId, next);
    this.notify(next);
    return next;
  }

  expireForSubject(spaceId: string, subjectId: string, nowMs: number): boolean {
    const lease = this.store.leases.get(spaceId);
    if (lease?.principalId !== subjectId) {
      return false;
    }
    const expired = { ...lease, expiresAtMs: Math.min(nowMs, lease.expiresAtMs) };
    this.store.leases.set(spaceId, expired);
    this.notify(expired);
    return true;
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

  evaluateAuthorized<TParams>(
    command: CommandEnvelope<TParams>,
    principal: { subjectId: string; teamId: string },
    nowMs: number,
    capability: SpaceCapability = "control"
  ): Receipt {
    const lease = this.store.leases.get(command.spaceId);
    if (
      this.authorization === undefined ||
      !this.authorization.isAuthorized({
        spaceId: command.spaceId,
        subjectId: principal.subjectId,
        teamId: principal.teamId,
        capability
      }) ||
      lease?.principalId !== principal.subjectId
    ) {
      return {
        requestId: command.requestId,
        status: "failed",
        errorCode: "NOT_AUTHORIZED",
        runtimeGeneration: lease?.runtimeGeneration ?? command.expectedRuntimeGeneration
      };
    }

    return this.evaluate(command, nowMs);
  }
}
