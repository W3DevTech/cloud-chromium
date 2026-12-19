import {
  ContractErrorException,
  DEFAULT_MAX_COMMAND_DEADLINE_MS,
  PROTOCOL_VERSION,
  type CommandEnvelope,
  type Receipt,
  validateCommandEnvelope
} from "@cloud-chrome/contracts";

export interface CommandTransport {
  send<TParams>(
    command: CommandEnvelope<TParams>,
    options?: CommandDispatchOptions
  ): Promise<Receipt>;
}

export interface CommandDispatchOptions {
  signal?: AbortSignal;
  /**
   * Command deadline in milliseconds from now. Defaults to
   * DEFAULT_COMMAND_TIMEOUT_MS and cannot exceed the contract maximum.
   */
  timeoutMs?: number;
}

export interface CommandScope {
  spaceId: string;
  expectedEpoch: number;
  expectedRuntimeGeneration: number;
  taskId?: string;
  pageId?: string;
  expectedDocumentGeneration?: number;
}

export interface CreateCommandOptions {
  nowMs?: number;
  timeoutMs?: number;
  requestId?: string;
}

export const DEFAULT_COMMAND_TIMEOUT_MS = 15_000;

export function createCommand<TParams>(
  scope: CommandScope,
  method: string,
  params: TParams,
  options: CreateCommandOptions = {}
): CommandEnvelope<TParams> {
  const nowMs = options.nowMs ?? Date.now();
  const timeoutMs = options.timeoutMs ?? DEFAULT_COMMAND_TIMEOUT_MS;
  if (
    !Number.isInteger(nowMs) ||
    !Number.isInteger(timeoutMs) ||
    timeoutMs <= 0 ||
    timeoutMs > DEFAULT_MAX_COMMAND_DEADLINE_MS
  ) {
    throw new RangeError("invalid_command_deadline");
  }
  assertNonEmpty(scope.spaceId, "spaceId");
  assertNonNegativeInteger(scope.expectedEpoch, "expectedEpoch");
  assertNonNegativeInteger(scope.expectedRuntimeGeneration, "expectedRuntimeGeneration");
  if (scope.taskId !== undefined) {
    assertNonEmpty(scope.taskId, "taskId");
  }
  if (scope.pageId !== undefined) {
    assertNonEmpty(scope.pageId, "pageId");
  }
  if (scope.expectedDocumentGeneration !== undefined) {
    assertNonNegativeInteger(scope.expectedDocumentGeneration, "expectedDocumentGeneration");
  }
  assertNonEmpty(method, "method");

  const command = {
    protocolVersion: PROTOCOL_VERSION,
    requestId: options.requestId ?? crypto.randomUUID(),
    spaceId: scope.spaceId,
    ...(scope.taskId === undefined ? {} : { taskId: scope.taskId }),
    ...(scope.pageId === undefined ? {} : { pageId: scope.pageId }),
    expectedEpoch: scope.expectedEpoch,
    expectedRuntimeGeneration: scope.expectedRuntimeGeneration,
    ...(scope.expectedDocumentGeneration === undefined
      ? {}
      : { expectedDocumentGeneration: scope.expectedDocumentGeneration }),
    method,
    params,
    deadlineMs: nowMs + timeoutMs
  };
  validateCommandEnvelope(command, { nowMs });
  return command;
}

export class CloudChromeClient {
  constructor(private readonly transport: CommandTransport) {}

  async dispatch<TParams>(
    command: CommandEnvelope<TParams>,
    options: CommandDispatchOptions = {}
  ): Promise<Receipt> {
    if (options.signal?.aborted) {
      return {
        requestId: command.requestId,
        status: "cancelled",
        runtimeGeneration: command.expectedRuntimeGeneration
      };
    }

    try {
      const sent = this.transport.send(command, options);
      if (options.signal === undefined) {
        return await sent;
      }
      return await withAbortOutcome(sent, command, options.signal);
    } catch (error) {
      if (options.signal?.aborted) {
        return {
          requestId: command.requestId,
          status: "unknown",
          errorCode: "OUTCOME_UNKNOWN",
          runtimeGeneration: command.expectedRuntimeGeneration
        };
      }
      throw error;
    }
  }
}

function assertNonEmpty(value: string, field: string): void {
  if (value.trim().length === 0) {
    throw new ContractErrorException("INVALID_ARGUMENT", field + " must not be empty");
  }
}

function assertNonNegativeInteger(value: number, field: string): void {
  if (!Number.isInteger(value) || value < 0) {
    throw new ContractErrorException(
      "INVALID_ARGUMENT",
      field + " must be a non-negative integer"
    );
  }
}

function withAbortOutcome(
  sent: Promise<Receipt>,
  command: CommandEnvelope,
  signal: AbortSignal
): Promise<Receipt> {
  return new Promise((resolve, reject) => {
    let settled = false;
    const cleanup = () => signal.removeEventListener("abort", onAbort);
    const unknown = () => ({
      requestId: command.requestId,
      status: "unknown" as const,
      errorCode: "OUTCOME_UNKNOWN" as const,
      runtimeGeneration: command.expectedRuntimeGeneration
    });
    const onAbort = () => {
      if (settled) {
        return;
      }
      settled = true;
      cleanup();
      resolve(unknown());
    };

    signal.addEventListener("abort", onAbort, { once: true });
    sent.then(
      (receipt) => {
        if (settled) {
          return;
        }
        settled = true;
        cleanup();
        resolve(receipt);
      },
      (error: unknown) => {
        if (settled) {
          return;
        }
        settled = true;
        cleanup();
        if (signal.aborted) {
          resolve(unknown());
        } else {
          reject(error);
        }
      }
    );
    if (signal.aborted) {
      onAbort();
    }
  });
}
