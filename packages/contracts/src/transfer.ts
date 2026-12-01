export type TransferPhase =
  | "requested"
  | "destination_allocating"
  | "opening"
  | "ready"
  | "source_close_requested"
  | "completed"
  | "failed"
  | "cancelled";

/**
 * A transfer phase describes the durable state machine. An uncertain outcome
 * is deliberately separate from that phase: the operation may have been
 * applied, so a retry must resume the existing transfer rather than create a
 * second destination tab.
 */
export type TransferOutcome =
  | "pending"
  | "completed"
  | "partial"
  | "failed"
  | "cancelled"
  | "uncertain";

export type TransferSourceState = "open" | "closed" | "unknown";
export type TransferDestinationState =
  | "not_started"
  | "allocating"
  | "opening"
  | "ready"
  | "unknown";

export interface TransferResult {
  outcome: TransferOutcome;
  retryable: boolean;
  destinationReady: boolean;
  destinationState: TransferDestinationState;
  sourceCloseRequested: boolean;
  sourceClosed: boolean;
  sourceRetained: boolean;
  sourceState: TransferSourceState;
  partial: boolean;
  destinationTabId?: string;
  reason?: string;
}

export interface TransferRecord {
  transferId: string;
  idempotencyKey: string;
  sourceSpaceId: string;
  destinationSpaceId: string;
  sourcePageId?: string;
  /** Document/tab generation captured before any destination work starts. */
  sourceTabGeneration: number;
  /** Browser-owned primary document identity captured before destination work. */
  sourceDocumentIdentity?: string;
  destinationTabId?: string;
  destinationTabGeneration?: number;
  destinationUrl?: string;
  url: string;
  sourceRuntimeGeneration: number;
  destinationRuntimeGeneration?: number;
  phase: TransferPhase;
  result: TransferResult;
  createdAtMs: number;
  updatedAtMs: number;
  failureReason?: string;
  cancellationReason?: string;
}

export interface CreateTransferInput {
  transferId: string;
  idempotencyKey: string;
  sourceSpaceId: string;
  destinationSpaceId: string;
  sourcePageId?: string;
  sourceTabGeneration?: number;
  sourceDocumentIdentity?: string;
  url: string;
  sourceRuntimeGeneration: number;
  nowMs: number;
}

export interface TransferTransitionOptions {
  nowMs?: number;
  destinationRuntimeGeneration?: number;
  destinationTabId?: string;
  destinationTabGeneration?: number;
  destinationUrl?: string;
  /** Generation revalidated immediately before asking the source to close. */
  sourceTabGeneration?: number;
  sourceClosed?: boolean;
  sourceState?: TransferSourceState;
  reason?: string;
}

const VALID_TRANSFER_TRANSITIONS: Readonly<Record<TransferPhase, readonly TransferPhase[]>> = {
  requested: ["destination_allocating", "failed", "cancelled"],
  destination_allocating: ["opening", "failed", "cancelled"],
  opening: ["ready", "failed", "cancelled"],
  ready: ["source_close_requested", "failed", "cancelled"],
  source_close_requested: ["completed", "failed", "cancelled"],
  completed: [],
  failed: [],
  cancelled: []
};

export class InvalidTransferTransitionError extends Error {
  readonly code = "invalid_transfer_transition";

  constructor(from: TransferPhase, to: TransferPhase) {
    super(`invalid_transfer_transition:${from}:${to}`);
    this.name = "InvalidTransferTransitionError";
  }
}

export class TransferStateGuardError extends Error {
  readonly code = "transfer_state_guard";

  constructor(reason: string) {
    super(reason);
    this.name = "TransferStateGuardError";
  }
}

export class TransferSourceGenerationMismatchError extends Error {
  readonly code = "transfer_source_generation_mismatch";

  constructor(expected: number, actual: number) {
    super(`transfer_source_generation_mismatch:${expected}:${actual}`);
    this.name = "TransferSourceGenerationMismatchError";
  }
}

export class TransferRetryNotAllowedError extends Error {
  readonly code = "transfer_retry_not_allowed";

  constructor() {
    super("transfer_retry_not_allowed");
    this.name = "TransferRetryNotAllowedError";
  }
}

export class TransferIdempotencyConflictError extends Error {
  readonly code = "transfer_idempotency_conflict";

  constructor() {
    super("transfer_idempotency_conflict");
    this.name = "TransferIdempotencyConflictError";
  }
}

function assertNonEmpty(value: string, field: string): void {
  if (value.trim().length === 0) {
    throw new Error(`${field}_required`);
  }
}

function assertPositiveGeneration(value: number, field: string): void {
  if (!Number.isInteger(value) || value <= 0) {
    throw new RangeError(`invalid_${field}`);
  }
}

function assertTabGeneration(value: number): void {
  if (!Number.isInteger(value) || value < 0) {
    throw new RangeError("invalid_source_tab_generation");
  }
}

function cloneResult(result: TransferResult): TransferResult {
  return { ...result };
}

function cloneTransfer(record: TransferRecord): TransferRecord {
  return {
    ...record,
    result: cloneResult(record.result)
  };
}

function initialResult(): TransferResult {
  return {
    outcome: "pending",
    retryable: false,
    destinationReady: false,
    destinationState: "not_started",
    sourceCloseRequested: false,
    sourceClosed: false,
    sourceRetained: true,
    sourceState: "open",
    partial: false
  };
}

export function validTransferTransitions(phase: TransferPhase): readonly TransferPhase[] {
  return VALID_TRANSFER_TRANSITIONS[phase];
}

export function isValidTransferTransition(
  from: TransferPhase,
  to: TransferPhase
): boolean {
  return VALID_TRANSFER_TRANSITIONS[from].includes(to);
}

export function isTerminalTransferPhase(phase: TransferPhase): boolean {
  return VALID_TRANSFER_TRANSITIONS[phase].length === 0;
}

export function isRetryableTransfer(record: TransferRecord): boolean {
  return !isTerminalTransferPhase(record.phase) &&
    record.result.outcome === "uncertain" &&
    record.result.retryable;
}

export function createTransfer(input: CreateTransferInput): TransferRecord {
  assertNonEmpty(input.transferId, "transfer_id");
  assertNonEmpty(input.idempotencyKey, "idempotency_key");
  assertNonEmpty(input.sourceSpaceId, "source_space_id");
  assertNonEmpty(input.destinationSpaceId, "destination_space_id");
  assertNonEmpty(input.url, "url");
  if (input.sourceSpaceId === input.destinationSpaceId) {
    throw new Error("transfer_spaces_must_differ");
  }
  assertPositiveGeneration(input.sourceRuntimeGeneration, "source_runtime_generation");
  if (input.sourceDocumentIdentity !== undefined) {
    assertNonEmpty(input.sourceDocumentIdentity, "source_document_identity");
    if (input.sourceDocumentIdentity.length > 256) {
      throw new RangeError("invalid_source_document_identity");
    }
  }
  const sourceTabGeneration = input.sourceTabGeneration ?? 0;
  assertTabGeneration(sourceTabGeneration);
  if (!Number.isFinite(input.nowMs)) {
    throw new RangeError("invalid_transfer_time");
  }

  return {
    transferId: input.transferId,
    idempotencyKey: input.idempotencyKey,
    sourceSpaceId: input.sourceSpaceId,
    destinationSpaceId: input.destinationSpaceId,
    ...(input.sourcePageId === undefined ? {} : { sourcePageId: input.sourcePageId }),
    sourceTabGeneration,
    ...(input.sourceDocumentIdentity === undefined
      ? {}
      : { sourceDocumentIdentity: input.sourceDocumentIdentity }),
    url: input.url,
    sourceRuntimeGeneration: input.sourceRuntimeGeneration,
    phase: "requested",
    result: initialResult(),
    createdAtMs: input.nowMs,
    updatedAtMs: input.nowMs
  };
}

export function transitionTransfer(
  record: TransferRecord,
  nextPhase: TransferPhase,
  options: TransferTransitionOptions = {}
): TransferRecord {
  if (!isValidTransferTransition(record.phase, nextPhase)) {
    throw new InvalidTransferTransitionError(record.phase, nextPhase);
  }
  if (isRetryableTransfer(record) && nextPhase !== "cancelled") {
    throw new TransferStateGuardError("transfer_retry_required");
  }
  if (options.nowMs !== undefined && !Number.isFinite(options.nowMs)) {
    throw new RangeError("invalid_transfer_time");
  }
  if (
    options.destinationRuntimeGeneration !== undefined &&
    (!Number.isInteger(options.destinationRuntimeGeneration) ||
      options.destinationRuntimeGeneration <= 0)
  ) {
    throw new RangeError("invalid_destination_runtime_generation");
  }
  if (options.sourceTabGeneration !== undefined) {
    assertTabGeneration(options.sourceTabGeneration);
  }
  if (options.destinationTabId !== undefined) {
    assertNonEmpty(options.destinationTabId, "destination_tab_id");
  }
  if (options.destinationTabGeneration !== undefined) {
    assertTabGeneration(options.destinationTabGeneration);
  }
  if (options.destinationUrl !== undefined) {
    assertNonEmpty(options.destinationUrl, "destination_url");
    if (options.destinationUrl.length > 4_096) {
      throw new RangeError("invalid_destination_url");
    }
  }

  const destinationTabId = options.destinationTabId ?? record.destinationTabId;
  if (nextPhase === "ready" && destinationTabId === undefined) {
    throw new TransferStateGuardError("transfer_destination_tab_required");
  }
  if (nextPhase === "source_close_requested" && destinationTabId === undefined) {
    throw new TransferStateGuardError("transfer_destination_tab_required_before_source_close");
  }

  const sourceTabGeneration = options.sourceTabGeneration ?? record.sourceTabGeneration;
  if (
    nextPhase === "source_close_requested" &&
    sourceTabGeneration !== record.sourceTabGeneration
  ) {
    throw new TransferSourceGenerationMismatchError(
      record.sourceTabGeneration,
      sourceTabGeneration
    );
  }
  if (
    nextPhase === "completed" &&
    !(options.sourceClosed ?? record.result.sourceClosed)
  ) {
    throw new TransferStateGuardError("transfer_source_close_not_confirmed");
  }

  const previousResult = record.result;
  let result: TransferResult = {
    ...previousResult,
    ...(destinationTabId === undefined ? {} : { destinationTabId })
  };

  if (nextPhase === "destination_allocating") {
    result = {
      ...result,
      outcome: "pending",
      retryable: false,
      destinationState: "allocating",
      reason: undefined
    };
  } else if (nextPhase === "opening") {
    result = {
      ...result,
      outcome: "pending",
      retryable: false,
      destinationState: "opening",
      reason: undefined
    };
  } else if (nextPhase === "ready") {
    result = {
      ...result,
      outcome: "pending",
      retryable: false,
      destinationReady: true,
      destinationState: "ready",
      reason: undefined
    };
  } else if (nextPhase === "source_close_requested") {
    result = {
      ...result,
      outcome: "pending",
      retryable: false,
      destinationReady: true,
      destinationState: "ready",
      sourceCloseRequested: true,
      sourceClosed: false,
      sourceRetained: true,
      sourceState: "open",
      partial: false,
      reason: undefined
    };
  } else if (nextPhase === "completed") {
    result = {
      ...result,
      outcome: "completed",
      retryable: false,
      destinationReady: true,
      destinationState: "ready",
      sourceCloseRequested: true,
      sourceClosed: true,
      sourceRetained: false,
      sourceState: "closed",
      partial: false,
      reason: undefined
    };
  } else if (nextPhase === "failed") {
    const sourceClosed = options.sourceClosed ?? previousResult.sourceClosed;
    result = {
      ...result,
      outcome: previousResult.destinationReady && !sourceClosed ? "partial" : "failed",
      retryable: false,
      sourceClosed,
      sourceRetained: !sourceClosed,
      sourceState: sourceClosed
        ? "closed"
        : options.sourceState ?? (previousResult.sourceState === "unknown" ? "unknown" : "open"),
      partial: previousResult.destinationReady && !sourceClosed,
      reason: options.reason
    };
  } else if (nextPhase === "cancelled") {
    const sourceClosed = options.sourceClosed ?? previousResult.sourceClosed;
    result = {
      ...result,
      outcome: "cancelled",
      retryable: false,
      sourceClosed,
      sourceRetained: !sourceClosed,
      sourceState: sourceClosed ? "closed" : options.sourceState ?? previousResult.sourceState,
      partial: previousResult.destinationReady && !sourceClosed,
      reason: options.reason
    };
  }

  const updated: TransferRecord = {
    ...record,
    phase: nextPhase,
    updatedAtMs: Math.max(record.updatedAtMs, options.nowMs ?? record.updatedAtMs),
    ...(options.destinationRuntimeGeneration === undefined
      ? {}
      : { destinationRuntimeGeneration: options.destinationRuntimeGeneration }),
    ...(destinationTabId === undefined ? {} : { destinationTabId }),
    ...(options.destinationTabGeneration === undefined
      ? {}
      : { destinationTabGeneration: options.destinationTabGeneration }),
    ...(options.destinationUrl === undefined ? {} : { destinationUrl: options.destinationUrl }),
    result,
    ...(nextPhase === "failed"
      ? { failureReason: options.reason }
      : nextPhase === "cancelled"
        ? { cancellationReason: options.reason }
        : {})
  };

  return updated;
}

/** Records that a dispatched step may have applied and can be retried safely. */
export function markTransferUncertain(
  record: TransferRecord,
  reason: string,
  nowMs = record.updatedAtMs
): TransferRecord {
  if (isTerminalTransferPhase(record.phase)) {
    throw new TransferRetryNotAllowedError();
  }
  if (!Number.isFinite(nowMs)) {
    throw new RangeError("invalid_transfer_time");
  }
  assertNonEmpty(reason, "transfer_uncertain_reason");

  return {
    ...record,
    updatedAtMs: Math.max(record.updatedAtMs, nowMs),
    result: {
      ...record.result,
      outcome: "uncertain",
      retryable: true,
      sourceState: record.phase === "ready" || record.phase === "source_close_requested"
        ? "unknown"
        : record.result.sourceState,
      destinationState: record.phase === "destination_allocating" || record.phase === "opening"
        ? "unknown"
        : record.result.destinationState,
      reason
    }
  };
}

/** Clears uncertainty without changing the transfer ID, destination, or phase. */
export function retryTransfer(
  record: TransferRecord,
  nowMs = record.updatedAtMs
): TransferRecord {
  if (!isRetryableTransfer(record)) {
    throw new TransferRetryNotAllowedError();
  }
  if (!Number.isFinite(nowMs)) {
    throw new RangeError("invalid_transfer_time");
  }
  const { reason: _reason, ...withoutReason } = record.result;
  return {
    ...record,
    updatedAtMs: Math.max(record.updatedAtMs, nowMs),
    result: {
      ...withoutReason,
      outcome: "pending",
      retryable: false
    }
  };
}

function sameCreateRequest(
  record: TransferRecord,
  input: CreateTransferInput,
  includeTransferId: boolean
): boolean {
  return (
    (!includeTransferId || record.transferId === input.transferId) &&
    record.idempotencyKey === input.idempotencyKey &&
    record.sourceSpaceId === input.sourceSpaceId &&
    record.destinationSpaceId === input.destinationSpaceId &&
    record.sourcePageId === input.sourcePageId &&
    record.sourceTabGeneration === (input.sourceTabGeneration ?? 0) &&
    record.url === input.url &&
    record.sourceRuntimeGeneration === input.sourceRuntimeGeneration
  );
}

export class TransferRegistry {
  private readonly records = new Map<string, TransferRecord>();
  private readonly idempotencyKeys = new Map<string, string>();

  create(input: CreateTransferInput): TransferRecord {
    const existingTransferId = this.idempotencyKeys.get(input.idempotencyKey);
    if (existingTransferId !== undefined) {
      const existing = this.records.get(existingTransferId);
      if (existing !== undefined && sameCreateRequest(existing, input, false)) {
        return cloneTransfer(existing);
      }
      throw new TransferIdempotencyConflictError();
    }

    const existing = this.records.get(input.transferId);
    if (existing !== undefined) {
      if (sameCreateRequest(existing, input, true)) {
        return cloneTransfer(existing);
      }
      throw new TransferIdempotencyConflictError();
    }

    const record = createTransfer(input);
    this.records.set(record.transferId, record);
    this.idempotencyKeys.set(record.idempotencyKey, record.transferId);
    return cloneTransfer(record);
  }

  get(transferId: string): TransferRecord | undefined {
    const record = this.records.get(transferId);
    return record === undefined ? undefined : cloneTransfer(record);
  }

  transition(
    transferId: string,
    nextPhase: TransferPhase,
    options: TransferTransitionOptions = {}
  ): TransferRecord {
    const record = this.records.get(transferId);
    if (record === undefined) {
      throw new Error("transfer_not_found");
    }
    const updated = transitionTransfer(record, nextPhase, options);
    this.records.set(transferId, updated);
    return cloneTransfer(updated);
  }

  markUncertain(transferId: string, reason: string, nowMs?: number): TransferRecord {
    const record = this.records.get(transferId);
    if (record === undefined) {
      throw new Error("transfer_not_found");
    }
    const updated = markTransferUncertain(record, reason, nowMs);
    this.records.set(transferId, updated);
    return cloneTransfer(updated);
  }

  retry(transferId: string, nowMs?: number): TransferRecord {
    const record = this.records.get(transferId);
    if (record === undefined) {
      throw new Error("transfer_not_found");
    }
    const updated = retryTransfer(record, nowMs);
    this.records.set(transferId, updated);
    return cloneTransfer(updated);
  }
}
