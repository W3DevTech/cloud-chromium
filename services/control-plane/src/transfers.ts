import {
  ContractErrorException,
  createTransfer,
  isRetryableTransfer,
  isTerminalTransferPhase,
  markTransferUncertain,
  retryTransfer,
  transitionTransfer,
  TransferIdempotencyConflictError,
  type TransferPhase,
  type TransferRecord,
  type TransferResult,
  type TransferSourceState,
  type TransferTransitionOptions
} from "@cloud-chrome/contracts";
import type {
  AuthorizationActor,
  SpaceAuthorizationService
} from "./authorization";
import { InMemoryStore } from "./store";
import type { SpaceRegistry } from "./spaces";

export interface TransferSourceTab {
  spaceId: string;
  pageId: string;
  runtimeGeneration: number;
  tabGeneration: number;
  documentIdentity?: string;
  lifecycleState: "open" | "closed";
}

export interface TransferDestinationAllocation {
  destinationRuntimeGeneration: number;
  /** Some runtimes allocate the tab before navigation starts. */
  destinationTabId?: string;
}

export interface TransferDestinationOpen {
  destinationTabId: string;
  destinationRuntimeGeneration?: number;
  destinationTabGeneration?: number;
  destinationUrl?: string;
}

/**
 * Native/cloud implementations can plug into this seam without moving a
 * renderer or profile between Spaces. Every call carries the durable transfer
 * record so the worker can make the operation idempotent by transfer ID.
 */
export interface TransferExecutionAdapter {
  allocateDestination(input: {
    transfer: TransferRecord;
  }): TransferDestinationAllocation;
  /** Reconcile an allocation whose prior response was uncertain. */
  reconcileDestination?(input: {
    transfer: TransferRecord;
  }): TransferDestinationAllocation | undefined;
  openDestination(input: {
    transfer: TransferRecord;
    existingDestinationTabId?: string;
  }): TransferDestinationOpen;
  sourceTab(input: {
    transfer: TransferRecord;
  }): TransferSourceTab | undefined;
  closeSource(input: {
    transfer: TransferRecord;
    expectedTabGeneration: number;
  }): void;
}

/** Async runtimes use the same guarded execution state machine. */
export type AsyncTransferExecutionAdapter = {
  [K in keyof TransferExecutionAdapter]: TransferExecutionAdapter[K] extends
    ((input: infer I) => infer O) | undefined
    ? (input: I) => O | Promise<O>
    : never;
};

/** Throw this when a disconnected operation may already have applied. */
export class TransferOutcomeUnknownError extends Error {
  readonly code = "OUTCOME_UNKNOWN";

  constructor(reason = "transfer_outcome_unknown") {
    super(reason);
    this.name = "TransferOutcomeUnknownError";
  }
}

export interface TransferServiceOptions {
  spaces?: SpaceRegistry;
  authorization?: SpaceAuthorizationService;
}

export interface TransferRequestInput {
  transferId: string;
  idempotencyKey?: string;
  sourceSpaceId: string;
  destinationSpaceId: string;
  sourcePageId?: string;
  sourceTabGeneration?: number;
  sourceDocumentIdentity?: string;
  /** Alias for callers that use the Page contract's terminology. */
  sourceDocumentGeneration?: number;
  url: string;
  sourceRuntimeGeneration?: number;
  nowMs?: number;
  actor?: AuthorizationActor;
}

export interface TransferAdvanceOptions extends TransferTransitionOptions {
  actor?: AuthorizationActor;
}

export class TransferService {
  private readonly spaces?: SpaceRegistry;
  private readonly authorization?: SpaceAuthorizationService;

  constructor(
    private readonly store: InMemoryStore,
    spacesOrOptions?: SpaceRegistry | TransferServiceOptions,
    authorization?: SpaceAuthorizationService
  ) {
    if (spacesOrOptions !== undefined && isSpaceRegistry(spacesOrOptions)) {
      this.spaces = spacesOrOptions;
      this.authorization = authorization;
    } else {
      this.spaces = spacesOrOptions?.spaces;
      this.authorization = spacesOrOptions?.authorization;
    }
    if (this.authorization !== undefined && this.spaces === undefined) {
      throw new Error("transfer_spaces_required_for_authorization");
    }
  }

  request(input: TransferRequestInput): TransferRecord {
    const idempotencyKey = input.idempotencyKey ?? input.transferId;
    const sourceTabGeneration = resolveSourceTabGeneration(input);
    const sourceRuntimeGeneration = input.sourceRuntimeGeneration ?? 1;
    this.assertScope(
      input.sourceSpaceId,
      input.destinationSpaceId,
      input.actor
    );

    const existing = this.store.transfers.get(input.transferId) ??
      this.findByIdempotencyKey(idempotencyKey);
    if (existing !== undefined) {
      if (!sameRequest(existing, {
        ...input,
        idempotencyKey,
        sourceTabGeneration,
        sourceRuntimeGeneration
      })) {
        throw new TransferIdempotencyConflictError();
      }
      return cloneTransfer(existing);
    }

    const transfer = createTransfer({
      transferId: input.transferId,
      idempotencyKey,
      sourceSpaceId: input.sourceSpaceId,
      destinationSpaceId: input.destinationSpaceId,
      ...(input.sourcePageId === undefined ? {} : { sourcePageId: input.sourcePageId }),
      sourceTabGeneration,
      ...(input.sourceDocumentIdentity === undefined
        ? {}
        : { sourceDocumentIdentity: input.sourceDocumentIdentity }),
      url: input.url,
      sourceRuntimeGeneration,
      nowMs: input.nowMs ?? Date.now()
    });
    this.store.transfers.set(transfer.transferId, transfer);
    return cloneTransfer(transfer);
  }

  get(transferId: string): TransferRecord | undefined {
    const transfer = this.store.transfers.get(transferId);
    return transfer === undefined ? undefined : cloneTransfer(transfer);
  }

  /**
   * Compatibility wrapper for the original scaffold API. New callers should
   * use transition() when they need generation/source-close guards.
   */
  advance(
    transferId: string,
    nextPhase: TransferPhase,
    destinationTabIdOrOptions?: string | TransferAdvanceOptions,
    nowMs = Date.now(),
    actor?: AuthorizationActor
  ): TransferRecord {
    const options: TransferAdvanceOptions = typeof destinationTabIdOrOptions === "string"
      ? { destinationTabId: destinationTabIdOrOptions, nowMs, ...(actor ? { actor } : {}) }
      : {
        ...(destinationTabIdOrOptions ?? {}),
        nowMs: destinationTabIdOrOptions?.nowMs ?? nowMs,
        ...(actor === undefined || destinationTabIdOrOptions?.actor !== undefined
          ? {}
          : { actor })
      };
    return this.transition(transferId, nextPhase, options);
  }

  transition(
    transferId: string,
    nextPhase: TransferPhase,
    options: TransferAdvanceOptions = {}
  ): TransferRecord {
    const current = this.require(transferId);
    this.assertTransferScope(current, options.actor);
    if (
      isRetryableTransfer(current) &&
      nextPhase !== "cancelled"
    ) {
      throw new Error("transfer_retry_required");
    }

    const updated = transitionTransfer(current, nextPhase, options);
    this.store.transfers.set(transferId, updated);
    return cloneTransfer(updated);
  }

  markUncertain(
    transferId: string,
    reason: string,
    nowMs = Date.now(),
    actor?: AuthorizationActor
  ): TransferRecord {
    const current = this.require(transferId);
    this.assertTransferScope(current, actor);
    const updated = markTransferUncertain(current, reason, nowMs);
    this.store.transfers.set(transferId, updated);
    return cloneTransfer(updated);
  }

  /**
   * Retry is intentionally a resume operation. A terminal transfer is simply
   * returned as-is; it never causes a new transfer or destination tab.
   */
  retry(
    transferId: string,
    actorOrNowMs?: AuthorizationActor | number,
    nowMs = Date.now()
  ): TransferRecord {
    const actor = typeof actorOrNowMs === "number" ? undefined : actorOrNowMs;
    const retryNowMs = typeof actorOrNowMs === "number" ? actorOrNowMs : nowMs;
    const current = this.require(transferId);
    this.assertTransferScope(current, actor);
    if (!isRetryableTransfer(current)) {
      return cloneTransfer(current);
    }
    const updated = retryTransfer(current, retryNowMs);
    this.store.transfers.set(transferId, updated);
    return cloneTransfer(updated);
  }

  resume(
    transferId: string,
    actor?: AuthorizationActor,
    nowMs = Date.now()
  ): TransferRecord {
    return this.retry(transferId, actor, nowMs);
  }

  cancel(
    transferId: string,
    reason: string,
    actor?: AuthorizationActor,
    nowMs = Date.now()
  ): TransferRecord {
    const current = this.require(transferId);
    this.assertTransferScope(current, actor);
    if (isTerminalTransferPhase(current.phase)) {
      return cloneTransfer(current);
    }
    if (current.phase === "source_close_requested") {
      throw new ContractErrorException("OUTCOME_UNKNOWN", "Source close has started; check the transfer receipt");
    }
    return this.transition(transferId, "cancelled", { reason, nowMs, actor });
  }

  /**
   * Executes the bounded URL-only move. The adapter is expected to make
   * allocation/open operations idempotent by transfer ID. A known failure is
   * terminal; a disconnected/unknown result remains retryable at its current
   * phase.
   */
  execute(
    transferId: string,
    adapter: TransferExecutionAdapter,
    actor?: AuthorizationActor,
    nowMs = Date.now()
  ): TransferRecord {
    const execution = this.execution(transferId, adapter, actor, nowMs);
    let step = execution.next();
    while (!step.done) {
      step = execution.next(step.value);
    }
    return step.value;
  }

  async executeAsync(
    transferId: string,
    adapter: AsyncTransferExecutionAdapter,
    actor?: AuthorizationActor,
    nowMs = Date.now()
  ): Promise<TransferRecord> {
    const execution = this.execution(transferId, adapter, actor, nowMs);
    let step = execution.next();
    while (!step.done) {
      try {
        const value = await step.value;
        step = execution.next(value);
      } catch (error) {
        step = execution.throw(error);
      }
    }
    return step.value;
  }

  private *execution(
    transferId: string,
    adapter: AsyncTransferExecutionAdapter,
    actor: AuthorizationActor | undefined,
    nowMs: number
  ): Generator<unknown, TransferRecord, unknown> {
    let current = this.require(transferId);
    this.assertTransferScope(current, actor);
    if (isRetryableTransfer(current)) {
      current = this.retry(transferId, actor, nowMs);
    }

    try {
      if (current.phase === "requested") {
        current = this.transition(transferId, "destination_allocating", { nowMs, actor });
      }

      if (current.phase === "destination_allocating") {
        const allocation = (current.result.destinationState === "unknown"
          ? (yield adapter.reconcileDestination?.({ transfer: current })) ??
            (yield adapter.allocateDestination({ transfer: current }))
          : (yield adapter.allocateDestination({ transfer: current }))) as TransferDestinationAllocation;
        current = this.transition(transferId, "opening", {
          nowMs,
          actor,
          destinationRuntimeGeneration: allocation.destinationRuntimeGeneration,
          ...(allocation.destinationTabId === undefined
            ? {}
            : { destinationTabId: allocation.destinationTabId })
        });
      }

      if (current.phase === "opening") {
        const opened = (yield adapter.openDestination({
          transfer: current,
          ...(current.destinationTabId === undefined
            ? {}
            : { existingDestinationTabId: current.destinationTabId })
        })) as TransferDestinationOpen;
        current = this.transition(transferId, "ready", {
          nowMs,
          actor,
          destinationTabId: opened.destinationTabId,
          ...(opened.destinationRuntimeGeneration === undefined
            ? {}
            : { destinationRuntimeGeneration: opened.destinationRuntimeGeneration }),
          ...(opened.destinationTabGeneration === undefined
            ? {}
            : { destinationTabGeneration: opened.destinationTabGeneration }),
          ...(opened.destinationUrl === undefined ? {} : { destinationUrl: opened.destinationUrl })
        });
      }

      if (current.phase === "ready") {
        const sourceBeforeClose = (yield adapter.sourceTab({ transfer: current })) as TransferSourceTab | undefined;
        if (sourceBeforeClose === undefined) {
          return this.failKnown(
            current,
            "source_tab_unavailable",
            nowMs,
            "unknown"
          );
        }
        assertSourceTab(current, sourceBeforeClose);
        current = this.transition(transferId, "source_close_requested", {
          nowMs,
          actor,
          sourceTabGeneration: sourceBeforeClose.tabGeneration
        });
      }

      if (current.phase === "source_close_requested") {
        const sourceAtClose = (yield adapter.sourceTab({ transfer: current })) as TransferSourceTab | undefined;
        if (sourceAtClose === undefined) {
          return this.failKnown(
            current,
            "source_tab_unavailable_before_close",
            nowMs,
            "unknown"
          );
        }
        assertSourceTab(current, sourceAtClose);
        if (sourceAtClose.lifecycleState === "closed") {
          current = this.transition(transferId, "completed", {
            nowMs,
            actor,
            sourceClosed: true
          });
          return cloneTransfer(current);
        }
        yield adapter.closeSource({
          transfer: current,
          expectedTabGeneration: current.sourceTabGeneration
        });
        current = this.transition(transferId, "completed", {
          nowMs,
          actor,
          sourceClosed: true
        });
      }

      return cloneTransfer(current);
    } catch (error) {
      const latest = this.require(transferId);
      if (latest.phase === "cancelled") return cloneTransfer(latest);
      if (isUnknownOutcome(error)) {
        const uncertain = markTransferUncertain(
          latest,
          errorMessage(error),
          nowMs
        );
        this.store.transfers.set(transferId, uncertain);
        return cloneTransfer(uncertain);
      }

      return this.failKnown(
        latest,
        errorMessage(error),
        nowMs,
        sourceStateForFailure(error, latest.phase)
      );
    }
  }

  /**
   * Performs only the source-close fence. This is useful when a caller has
   * already driven destination allocation/opening through another service.
   */
  requestSourceClose(
    transferId: string,
    sourceTab: TransferSourceTab,
    actor?: AuthorizationActor,
    nowMs = Date.now()
  ): TransferRecord {
    const current = this.require(transferId);
    this.assertTransferScope(current, actor);
    if (isRetryableTransfer(current)) {
      this.retry(transferId, actor, nowMs);
    }
    const latest = this.require(transferId);
    try {
      assertSourceTab(latest, sourceTab);
      return this.transition(transferId, "source_close_requested", {
        nowMs,
        actor,
        sourceTabGeneration: sourceTab.tabGeneration
      });
    } catch (error) {
      this.failKnown(
        latest,
        errorMessage(error),
        nowMs,
        sourceTab.lifecycleState === "open" ? "open" : "unknown"
      );
      throw error;
    }
  }

  /** Revalidates the source immediately before invoking a close operation. */
  completeSourceClose(
    transferId: string,
    sourceTab: TransferSourceTab,
    closeSource: () => void,
    actor?: AuthorizationActor,
    nowMs = Date.now()
  ): TransferRecord {
    const current = this.require(transferId);
    this.assertTransferScope(current, actor);
    try {
      if (current.phase === "ready") {
        this.requestSourceClose(transferId, sourceTab, actor, nowMs);
      }
      const latest = this.require(transferId);
      assertSourceTab(latest, sourceTab);
      if (sourceTab.lifecycleState === "closed") {
        return this.transition(transferId, "completed", {
          nowMs,
          actor,
          sourceClosed: true
        });
      }
      closeSource();
      return this.transition(transferId, "completed", {
        nowMs,
        actor,
        sourceClosed: true
      });
    } catch (error) {
      const latest = this.require(transferId);
      if (latest.phase === "cancelled") return cloneTransfer(latest);
      if (isUnknownOutcome(error)) {
        const uncertain = markTransferUncertain(latest, errorMessage(error), nowMs);
        this.store.transfers.set(transferId, uncertain);
        return cloneTransfer(uncertain);
      }
      this.failKnown(
        latest,
        errorMessage(error),
        nowMs,
        sourceStateForFailure(error, latest.phase)
      );
      throw error;
    }
  }

  private failKnown(
    current: TransferRecord,
    reason: string,
    nowMs: number,
    sourceState: TransferSourceState
  ): TransferRecord {
    if (isTerminalTransferPhase(current.phase)) {
      return cloneTransfer(current);
    }
    const failed = transitionTransfer(current, "failed", {
      nowMs,
      reason,
      sourceState
    });
    this.store.transfers.set(current.transferId, failed);
    return cloneTransfer(failed);
  }

  private require(transferId: string): TransferRecord {
    const transfer = this.store.transfers.get(transferId);
    if (transfer === undefined) {
      throw new Error("transfer_not_found");
    }
    return transfer;
  }

  private findByIdempotencyKey(idempotencyKey: string): TransferRecord | undefined {
    for (const transfer of this.store.transfers.values()) {
      if (transfer.idempotencyKey === idempotencyKey) {
        return transfer;
      }
    }
    return undefined;
  }

  private assertTransferScope(
    transfer: TransferRecord,
    actor?: AuthorizationActor
  ): void {
    this.assertScope(transfer.sourceSpaceId, transfer.destinationSpaceId, actor);
  }

  private assertScope(
    sourceSpaceId: string,
    destinationSpaceId: string,
    actor?: AuthorizationActor
  ): void {
    if (this.spaces === undefined) {
      return;
    }
    const source = this.spaces.get(sourceSpaceId);
    const destination = this.spaces.get(destinationSpaceId);
    if (
      source === undefined ||
      destination === undefined ||
      source.teamId !== destination.teamId ||
      (actor !== undefined &&
        (actor.teamId !== source.teamId || actor.teamId !== destination.teamId))
    ) {
      throw new ContractErrorException(
        "NOT_AUTHORIZED",
        "Transfer Spaces are outside the actor's team"
      );
    }
    if (this.authorization === undefined) {
      if (actor === undefined) {
        throw new ContractErrorException("NOT_AUTHORIZED", "Transfer actor is required");
      }
      return;
    }
    if (actor === undefined) {
      throw new ContractErrorException("NOT_AUTHORIZED", "Transfer actor is required");
    }
    this.authorization.assertAuthorized({
      spaceId: sourceSpaceId,
      subjectId: actor.subjectId,
      teamId: actor.teamId,
      capability: "control"
    });
    this.authorization.assertAuthorized({
      spaceId: destinationSpaceId,
      subjectId: actor.subjectId,
      teamId: actor.teamId,
      capability: "control"
    });
  }
}

function isSpaceRegistry(value: SpaceRegistry | TransferServiceOptions): value is SpaceRegistry {
  return "require" in value && "get" in value;
}

function resolveSourceTabGeneration(input: TransferRequestInput): number {
  if (
    input.sourceTabGeneration !== undefined &&
    input.sourceDocumentGeneration !== undefined &&
    input.sourceTabGeneration !== input.sourceDocumentGeneration
  ) {
    throw new ContractErrorException(
      "INVALID_ARGUMENT",
      "Source tab and document generations disagree"
    );
  }
  return input.sourceTabGeneration ?? input.sourceDocumentGeneration ?? 0;
}

function sameRequest(
  record: TransferRecord,
  input: TransferRequestInput & {
    idempotencyKey: string;
    sourceTabGeneration: number;
    sourceRuntimeGeneration: number;
  }
): boolean {
  return record.idempotencyKey === input.idempotencyKey &&
    record.sourceSpaceId === input.sourceSpaceId &&
    record.destinationSpaceId === input.destinationSpaceId &&
    record.sourcePageId === input.sourcePageId &&
    record.sourceTabGeneration === input.sourceTabGeneration &&
    record.sourceDocumentIdentity === input.sourceDocumentIdentity &&
    record.url === input.url &&
    record.sourceRuntimeGeneration === input.sourceRuntimeGeneration;
}

function assertSourceTab(
  transfer: TransferRecord,
  sourceTab: TransferSourceTab
): void {
  if (transfer.sourcePageId === undefined) {
    throw new ContractErrorException("INVALID_ARGUMENT", "Source page ID is required for close");
  }
  if (
    sourceTab.spaceId !== transfer.sourceSpaceId ||
    sourceTab.pageId !== transfer.sourcePageId
  ) {
    throw new ContractErrorException("REF_STALE", "Source tab identity is stale");
  }
  if (sourceTab.runtimeGeneration !== transfer.sourceRuntimeGeneration) {
    throw new ContractErrorException("RUNTIME_REPLACED", "Source runtime generation is stale");
  }
  if (sourceTab.tabGeneration !== transfer.sourceTabGeneration) {
    throw new ContractErrorException("REF_STALE", "Source tab generation is stale");
  }
  if (transfer.sourceDocumentIdentity !== undefined &&
      sourceTab.documentIdentity !== transfer.sourceDocumentIdentity) {
    throw new ContractErrorException("REF_STALE", "Source browser document changed");
  }
  if (sourceTab.lifecycleState !== "open" && sourceTab.lifecycleState !== "closed") {
    throw new ContractErrorException("REF_STALE", "Source tab lifecycle is invalid");
  }
}

function isUnknownOutcome(error: unknown): boolean {
  return error instanceof TransferOutcomeUnknownError ||
    (typeof error === "object" && error !== null &&
      "code" in error && error.code === "OUTCOME_UNKNOWN");
}

function errorMessage(error: unknown): string {
  if (typeof error === "object" && error !== null && "code" in error &&
      typeof error.code === "string") {
    return error.code;
  }
  return error instanceof Error ? error.message : "transfer_operation_failed";
}

function sourceStateForFailure(
  error: unknown,
  phase: TransferPhase
): TransferSourceState {
  if (typeof error === "object" && error !== null && "code" in error &&
      (error.code === "REF_STALE" || error.code === "RUNTIME_REPLACED")) {
    return "open";
  }
  return phase === "requested" ||
    phase === "destination_allocating" ||
    phase === "opening" ||
    phase === "source_close_requested"
    ? "open"
    : "unknown";
}

function cloneResult(result: TransferResult): TransferResult {
  return { ...result };
}

function cloneTransfer(transfer: TransferRecord): TransferRecord {
  return {
    ...transfer,
    result: cloneResult(transfer.result)
  };
}
