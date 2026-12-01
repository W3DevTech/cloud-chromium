export type EventCursor = number;

export interface EventRecord<TPayload = unknown> {
  cursor: EventCursor;
  spaceId?: string;
  type: string;
  payload: TPayload;
  runtimeGeneration?: number;
  createdAtMs: number;
}

export interface EventRecordInput<TPayload = unknown> {
  spaceId?: string;
  type: string;
  payload: TPayload;
  runtimeGeneration?: number;
  createdAtMs?: number;
}

export interface EventAppendMetadata {
  runtimeGeneration?: number;
  createdAtMs?: number;
}

export interface EventLogOptions {
  spaceId?: string;
  runtimeGeneration?: number;
  maxRecords?: number;
  retentionLimit?: number;
  nowMs?: () => number;
}

export interface EventReplaySuccess<TPayload = unknown> {
  status: "ok";
  requestedCursor: EventCursor;
  events: readonly EventRecord<TPayload>[];
  oldestCursor?: EventCursor;
  latestCursor: EventCursor;
}

export interface EventReplayResyncRequired {
  status: "resync_required";
  reason: "cursor_expired";
  requestedCursor: EventCursor;
  oldestCursor: EventCursor;
  latestCursor: EventCursor;
}

export type EventReplayResult<TPayload = unknown> =
  | EventReplaySuccess<TPayload>
  | EventReplayResyncRequired;

function assertEventCursor(cursor: EventCursor): void {
  if (!Number.isInteger(cursor) || cursor < 0) {
    throw new RangeError("invalid_event_cursor");
  }
}

function assertRetentionLimit(limit: number): void {
  if (!Number.isInteger(limit) || limit <= 0) {
    throw new RangeError("invalid_event_retention_limit");
  }
}

function cloneRecord<TPayload>(record: EventRecord<TPayload>): EventRecord<TPayload> {
  return { ...record };
}

export class EventLog<TPayload = unknown> {
  private readonly records: EventRecord<TPayload>[] = [];
  private readonly spaceId?: string;
  private readonly runtimeGeneration?: number;
  private readonly maxRecords: number;
  private readonly nowMs: () => number;
  private nextCursor = 1;

  constructor(options: EventLogOptions | number = {}) {
    const limit = typeof options === "number" ? options : options.maxRecords ?? options.retentionLimit ?? 1000;

    assertRetentionLimit(limit);
    this.spaceId = typeof options === "number" ? undefined : options.spaceId;
    this.runtimeGeneration = typeof options === "number" ? undefined : options.runtimeGeneration;
    if (this.spaceId !== undefined && this.spaceId.length === 0) {
      throw new Error("event_space_id_required");
    }
    if (
      this.runtimeGeneration !== undefined &&
      (!Number.isInteger(this.runtimeGeneration) || this.runtimeGeneration < 0)
    ) {
      throw new RangeError("invalid_event_runtime_generation");
    }
    this.maxRecords = limit;
    this.nowMs = typeof options === "number" ? () => Date.now() : options.nowMs ?? (() => Date.now());
  }

  get retentionLimit(): number {
    return this.maxRecords;
  }

  get size(): number {
    return this.records.length;
  }

  get oldestCursor(): EventCursor | undefined {
    return this.records[0]?.cursor;
  }

  get latestCursor(): EventCursor {
    return this.nextCursor - 1;
  }

  append(
    input: EventRecordInput<TPayload>
  ): EventRecord<TPayload>;
  append(
    type: string,
    payload: TPayload,
    metadata?: EventAppendMetadata
  ): EventRecord<TPayload>;
  append(
    inputOrType: EventRecordInput<TPayload> | string,
    payload?: TPayload,
    metadata?: EventAppendMetadata
  ): EventRecord<TPayload> {
    const input: EventRecordInput<TPayload> =
      typeof inputOrType === "string"
        ? {
            type: inputOrType,
            payload: payload as TPayload,
            ...metadata
          }
        : inputOrType;

    if (input.type.length === 0) {
      throw new Error("event_type_required");
    }
    const spaceId = input.spaceId ?? this.spaceId;
    const runtimeGeneration = input.runtimeGeneration ?? this.runtimeGeneration;
    if (this.spaceId !== undefined && spaceId !== this.spaceId) {
      throw new Error("event_space_mismatch");
    }
    if (
      this.runtimeGeneration !== undefined &&
      runtimeGeneration !== this.runtimeGeneration
    ) {
      throw new Error("event_runtime_generation_mismatch");
    }

    const record: EventRecord<TPayload> = {
      cursor: this.nextCursor,
      ...(spaceId === undefined ? {} : { spaceId }),
      type: input.type,
      payload: input.payload,
      ...(runtimeGeneration === undefined
        ? {}
        : { runtimeGeneration }),
      createdAtMs: input.createdAtMs ?? this.nowMs()
    };

    this.nextCursor += 1;
    this.records.push(record);
    if (this.records.length > this.maxRecords) {
      this.records.shift();
    }

    return cloneRecord(record);
  }

  replay(afterCursor: EventCursor = 0): EventReplayResult<TPayload> {
    assertEventCursor(afterCursor);

    const oldestCursor = this.oldestCursor;
    const latestCursor = this.latestCursor;
    if (oldestCursor !== undefined && afterCursor < oldestCursor - 1) {
      return {
        status: "resync_required",
        reason: "cursor_expired",
        requestedCursor: afterCursor,
        oldestCursor,
        latestCursor
      };
    }

    return {
      status: "ok",
      requestedCursor: afterCursor,
      events: this.records
        .filter((record) => record.cursor > afterCursor)
        .map(cloneRecord),
      oldestCursor,
      latestCursor
    };
  }
}
