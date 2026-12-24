import type { ControlRefusal } from "./control-view";
import type { ElementFailure } from "./element";
import type { ContractErrorCode } from "./error";

export type ReceiptStatus = "accepted" | "applied" | "failed" | "cancelled" | "unknown";

export interface Receipt {
  requestId: string;
  status: ReceiptStatus;
  errorCode?: ContractErrorCode;
  eventCursor?: number;
  result?: unknown;
  runtimeGeneration: number;
  /**
   * Why the control view refused an agent action. `errorCode` keeps the value an
   * older client understands; this adds the clear reason (person in control,
   * takeover pending, snapshot required). Optional and additive.
   */
  refusal?: ControlRefusal;
  /** Why a page.element_* command did nothing (not found, changed, disabled, obscured ...). Optional and additive. */
  failure?: ElementFailure;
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
    runtimeGeneration: input.runtimeGeneration,
    ...(input.refusal === undefined ? {} : { refusal: input.refusal }),
    ...(input.failure === undefined ? {} : { failure: input.failure })
  };
}
