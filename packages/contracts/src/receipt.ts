import type { ContractErrorCode } from "./error";

export type ReceiptStatus = "accepted" | "applied" | "failed" | "cancelled" | "unknown";

export interface Receipt {
  requestId: string;
  status: ReceiptStatus;
  errorCode?: ContractErrorCode;
  eventCursor?: number;
  result?: unknown;
  runtimeGeneration: number;
}

export function isTerminalReceipt(receipt: Receipt): boolean {
  return receipt.status !== "accepted";
}

export function isSuccessfulReceipt(receipt: Receipt): boolean {
  return receipt.status === "applied";
}

export function createReceipt(input: Receipt): Receipt {
  return {
    requestId: input.requestId,
    status: input.status,
    ...(input.errorCode ? { errorCode: input.errorCode } : {}),
    ...(input.eventCursor === undefined ? {} : { eventCursor: input.eventCursor }),
    ...(input.result === undefined ? {} : { result: input.result }),
    runtimeGeneration: input.runtimeGeneration
  };
}
