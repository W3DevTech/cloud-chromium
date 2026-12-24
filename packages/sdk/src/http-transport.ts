import {
  CONTRACT_ERROR_CODES,
  CONTROL_REFUSAL_REASONS,
  ContractErrorException,
  type CommandEnvelope,
  type ContractErrorCode,
  type ControlRefusal,
  type Receipt,
  type ReceiptStatus
} from "@cloud-chrome/contracts";
import type { CommandDispatchOptions, CommandTransport } from "./client";

export interface HttpRequestInit {
  method: "POST";
  headers: Record<string, string>;
  body: string;
  signal?: AbortSignal;
}

export interface HttpResponseLike {
  ok: boolean;
  status: number;
  json(): Promise<unknown>;
}

export type FetchLike = (
  input: string,
  init: HttpRequestInit
) => Promise<HttpResponseLike>;

export interface HttpCommandTransportOptions {
  endpoint: string;
  fetch?: FetchLike;
}

export class HttpCommandTransportError extends Error {
  readonly status: number;
  readonly body: unknown;

  constructor(status: number, body: unknown) {
    super("HTTP command request failed with status " + status);
    this.name = "HttpCommandTransportError";
    this.status = status;
    this.body = body;
  }
}

export class HttpCommandTransport implements CommandTransport {
  private readonly endpoint: string;
  private readonly fetcher: FetchLike;

  constructor(options: HttpCommandTransportOptions);
  constructor(endpoint: string, fetcher?: FetchLike);
  constructor(optionsOrEndpoint: HttpCommandTransportOptions | string, fetcher?: FetchLike) {
    const options = typeof optionsOrEndpoint === "string"
      ? { endpoint: optionsOrEndpoint, fetch: fetcher }
      : optionsOrEndpoint;
    if (options.endpoint.trim().length === 0) {
      throw new ContractErrorException("INVALID_ARGUMENT", "HTTP endpoint must not be empty");
    }
    this.endpoint = options.endpoint;
    this.fetcher = options.fetch ?? defaultFetch;
  }

  async send<TParams>(
    command: CommandEnvelope<TParams>,
    options: CommandDispatchOptions = {}
  ): Promise<Receipt> {
    const response = await this.fetcher(this.endpoint, {
      method: "POST",
      headers: {
        "accept": "application/json",
        "content-type": "application/json"
      },
      body: JSON.stringify(command),
      ...(options.signal === undefined ? {} : { signal: options.signal })
    });

    if (!response.ok) {
      throw new HttpCommandTransportError(response.status, await readErrorBody(response));
    }

    let payload: unknown;
    try {
      payload = await response.json();
    } catch {
      throw malformedReceipt("HTTP response body is not valid JSON");
    }
    return parseReceipt(payload, command.requestId);
  }
}

const RECEIPT_STATUSES: readonly ReceiptStatus[] = [
  "accepted",
  "applied",
  "failed",
  "cancelled",
  "unknown"
];

const defaultFetch: FetchLike = (input, init) => globalThis.fetch(input, init);

async function readErrorBody(response: HttpResponseLike): Promise<unknown> {
  try {
    return await response.json();
  } catch {
    return undefined;
  }
}

function parseReceipt(input: unknown, requestId: string): Receipt {
  if (typeof input !== "object" || input === null || Array.isArray(input)) {
    throw malformedReceipt("Receipt response must be an object");
  }

  const value = input as Record<string, unknown>;
  if (value.requestId !== requestId) {
    throw malformedReceipt("Receipt requestId does not match the command");
  }
  if (typeof value.status !== "string" || !RECEIPT_STATUSES.includes(value.status as ReceiptStatus)) {
    throw malformedReceipt("Receipt status is invalid");
  }
  if (!isNonNegativeInteger(value.runtimeGeneration)) {
    throw malformedReceipt("Receipt runtimeGeneration is invalid");
  }
  if (value.errorCode !== undefined && !isContractErrorCode(value.errorCode)) {
    throw malformedReceipt("Receipt errorCode is invalid");
  }
  if (value.eventCursor !== undefined && !isNonNegativeInteger(value.eventCursor)) {
    throw malformedReceipt("Receipt eventCursor is invalid");
  }
  const refusal = parseRefusal(value.refusal);

  return {
    requestId,
    status: value.status as ReceiptStatus,
    ...(value.errorCode === undefined ? {} : { errorCode: value.errorCode as ContractErrorCode }),
    ...(value.eventCursor === undefined ? {} : { eventCursor: value.eventCursor as number }),
    ...(value.result === undefined ? {} : { result: value.result }),
    runtimeGeneration: value.runtimeGeneration as number,
    ...(refusal === undefined ? {} : { refusal }),
    ...(isElementFailure(value.failure) ? { failure: value.failure } : {})
  };
}

/**
 * The optional `refusal` of a receipt (why the control view refused an agent
 * action). A refusal that does not have the documented shape is dropped rather
 * than failing the receipt: `errorCode` still says what happened.
 */
export function parseRefusal(input: unknown): ControlRefusal | undefined {
  if (typeof input !== "object" || input === null || Array.isArray(input)) {
    return undefined;
  }
  const value = input as Record<string, unknown>;
  if (
    typeof value.reason !== "string" ||
    !(CONTROL_REFUSAL_REASONS as readonly string[]).includes(value.reason) ||
    typeof value.message !== "string" ||
    typeof value.retryable !== "boolean" ||
    typeof value.nextStep !== "string" ||
    (value.currentEpoch !== undefined && !isNonNegativeInteger(value.currentEpoch))
  ) {
    return undefined;
  }
  return {
    reason: value.reason as ControlRefusal["reason"],
    message: value.message,
    retryable: value.retryable,
    nextStep: value.nextStep,
    ...(value.currentEpoch === undefined ? {} : { currentEpoch: value.currentEpoch as number })
  };
}

function isContractErrorCode(value: unknown): value is ContractErrorCode {
  return typeof value === "string" && CONTRACT_ERROR_CODES.includes(value as ContractErrorCode);
}

function isNonNegativeInteger(value: unknown): value is number {
  return typeof value === "number" && Number.isInteger(value) && value >= 0;
}

function malformedReceipt(message: string): ContractErrorException {
  return new ContractErrorException("INVALID_ARGUMENT", message);
}

/** Why an element command did nothing (receipt.failure). Anything without a reason is dropped. */
function isElementFailure(value: unknown): value is NonNullable<Receipt["failure"]> {
  return typeof value === "object" && value !== null && typeof (value as { reason?: unknown }).reason === "string";
}
