import {
  ContractErrorException,
  DEFAULT_MAX_COMMAND_DEADLINE_MS,
  PROTOCOL_VERSION,
  sanitizeLabelText,
  type CommandEnvelope,
  type ControlRefusal,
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
  /**
   * Optional name of what the action targets, as a person would read it (the
   * accessible name of the button or field, for example "Pay"). The control
   * plane shows it in the agent's cursor label ("Clicking Pay") in the
   * browser. It is sent as `params.presentation.targetName` by the commands
   * that act on an element (click, fill and their frame variants) and ignored
   * by every other command. At most 60 characters are kept; never pass a
   * value the agent types. Purely cosmetic: it does not change what the
   * command does.
   */
  actionLabel?: string;
}

/** Longest action label the SDK sends; the control plane cuts at the same length. */
export const MAX_ACTION_LABEL_LENGTH = 60;

/**
 * `params.presentation` for a command that acts on an element, or `undefined`
 * when there is no usable label. Control characters are removed and the text is
 * cut to MAX_ACTION_LABEL_LENGTH.
 */
export function presentationParams(
  actionLabel: string | undefined
): { presentation: { targetName: string } } | undefined {
  if (actionLabel === undefined) {
    return undefined;
  }
  const targetName = sanitizeLabelText(actionLabel, MAX_ACTION_LABEL_LENGTH);
  return targetName === "" ? undefined : { presentation: { targetName } };
}

/**
 * A ContractErrorException for a receipt that did not apply. When the control
 * view refused the action, `refusal` says why (person in control, takeover
 * pending, snapshot required, with the current lease epoch).
 */
export class ReceiptFailureException extends ContractErrorException {
  readonly refusal?: ControlRefusal;

  constructor(receipt: Receipt, message: string) {
    super(receipt.errorCode ?? "OUTCOME_UNKNOWN", receipt.refusal === undefined ? message : message + ": " + receipt.refusal.message);
    this.name = "ReceiptFailureException";
    if (receipt.refusal !== undefined) {
      this.refusal = receipt.refusal;
    }
  }
}

/** The refusal of a receipt, if the control view refused the action. */
export function receiptRefusal(receipt: Receipt): ControlRefusal | undefined {
  return receipt.refusal;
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
