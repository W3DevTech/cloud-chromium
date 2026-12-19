import {
  ContractErrorException,
  type ContractErrorCode,
  type ControlRefusal,
  type Receipt
} from "../../../../packages/contracts/src";
import { HttpCommandTransportError, ReceiptFailureException } from "../../../../packages/sdk/src";

export type McpErrorCode =
  | ContractErrorCode
  | "TOOL_TIMEOUT"
  | "TAKEOVER_ACTIVE"
  | "PERSON_IN_CONTROL"
  | "TAKEOVER_PENDING"
  | "SNAPSHOT_REQUIRED"
  | "HANDBACK_REQUIRES_PERSON"
  | "NO_TASK"
  | "TASK_ENDED"
  | "UNKNOWN_TASK"
  | "UNKNOWN_PAGE"
  | "PAGE_NOT_OWNED"
  | "DIALOG_OPEN"
  | "NO_DIALOG"
  | "NAVIGATED"
  | "VALUE_NOT_APPLIED"
  | "NO_PAGE"
  | "REF_UNKNOWN"
  | "REF_NOT_FOUND"
  | "REF_CHANGED"
  | "TARGET_NOT_FOUND"
  | "TARGET_AMBIGUOUS"
  | "TARGET_NOT_VISIBLE"
  | "TARGET_DISABLED"
  | "TARGET_OBSCURED"
  | "TARGET_NOT_EDITABLE"
  | "TARGET_NOT_SELECT"
  | "OPTION_NOT_FOUND"
  | "SELECTOR_INVALID"
  | "WAIT_TIMEOUT"
  | "SPACE_UNAVAILABLE"
  | "SPACE_NOT_RUNNING"
  | "ENDPOINT_UNREACHABLE"
  | "ENDPOINT_REJECTED"
  | "UNSUPPORTED_ENDPOINT"
  | "AGENT_UNAVAILABLE"
  | "INVALID_INPUT"
  | "INTERNAL";

/** An error a tool reports to the MCP client: a stable code, the cause, and what to do next. */
export class McpToolError extends Error {
  /** Present when the control plane refused the action because of who is in control (see refusalError). */
  refusal?: ControlRefusal;
  /** The lease epoch the control plane is at now (SNAPSHOT_REQUIRED): the session adopts it. */
  currentEpoch?: number;

  constructor(
    readonly code: McpErrorCode,
    message: string,
    readonly recovery?: string
  ) {
    super(message);
    this.name = "McpToolError";
  }

  render(): string {
    return "[" + this.code + "] " + this.message + (this.recovery === undefined ? "" : "\nNext step: " + this.recovery);
  }
}

const CONTRACT_MESSAGES: Record<ContractErrorCode, { message: string; recovery: string }> = {
  NOT_AUTHORIZED: {
    message: "The control plane refused this account for the Space or command.",
    recovery: "Sign in again (the session may have expired) or pick a Space this account may control."
  },
  LEASE_STALE: {
    message: "Control of the Space moved on since this task started (the lease epoch changed).",
    recovery: "Call task_list, then task_create to start a task with current control."
  },
  RUNTIME_REPLACED: {
    message: "The browser behind this Space restarted, so this task's pages are gone.",
    recovery: "Call task_create to start a new task, then open the page again."
  },
  REF_STALE: {
    message: "The page navigated since the last snapshot, so its refs no longer point at anything.",
    recovery: "Call page_snapshot again and use the new refs."
  },
  DEADLINE_EXCEEDED: {
    message: "The browser did not finish the command before its deadline.",
    recovery: "Check the page with page_snapshot and try again. If the page does not respond at all, a JavaScript dialog (alert, confirm, prompt) may be open: call dialog."
  },
  OUTCOME_UNKNOWN: {
    message: "The command was sent but its result is unknown (the connection dropped or the call was cancelled).",
    recovery: "Check the page with page_snapshot before repeating the action; it may already have happened."
  },
  INVALID_ARGUMENT: {
    message: "The browser rejected the command.",
    recovery: "Check the arguments and the page state with page_snapshot."
  },
  RESYNC_REQUIRED: {
    message: "The event stream fell behind and must restart.",
    recovery: "Call page_snapshot to re-read the current state."
  }
};

/**
 * The precise tool error for a refusal of the control view. The receipt's
 * `errorCode` is the old, coarse one (LEASE_STALE); the refusal says why.
 * The recovery speaks in tools of this server, not in protocol methods.
 */
export function refusalError(refusal: ControlRefusal, what: string): McpToolError {
  let error: McpToolError;
  switch (refusal.reason) {
    case "person_in_control":
      error = new McpToolError("PERSON_IN_CONTROL",
        what + " was refused: a person is in control of this browser (they pressed Take over), so no agent action is accepted.",
        "Do not act and do not retry in a loop. Tell the user you are waiting. When they have pressed Hand back in the browser, call page_snapshot (control_status shows the phase).");
      break;
    case "takeover_pending":
      error = new McpToolError("TAKEOVER_PENDING",
        what + " was refused: a person is taking over this browser, and no new agent action is accepted.",
        "Stop acting. Wait a moment, then call control_status. Once the person has handed control back, call page_snapshot.");
      break;
    case "snapshot_required":
      error = new McpToolError("SNAPSHOT_REQUIRED",
        what + " was refused: the person changed the page and handed control back" +
        (refusal.currentEpoch === undefined ? "" : " (lease epoch " + refusal.currentEpoch + ")") +
        ", so what you saw earlier may be out of date. Nothing was done.",
        "Call page_snapshot now (it uses the new epoch), then act on the refs it returns.");
      if (refusal.currentEpoch !== undefined) error.currentEpoch = refusal.currentEpoch;
      break;
    default:
      // A reason this client does not know (a newer server): treat it like a pending takeover, the safe reading.
      error = new McpToolError("TAKEOVER_PENDING",
        what + " was refused by the browser's control view, and no new agent action is accepted right now.",
        "Stop acting. Call control_status, and once control is back with you, call page_snapshot.");
      break;
  }
  error.refusal = refusal;
  return error;
}

/** Translate a failed receipt into a tool error. `what` names the action for the message. */
export function receiptError(receipt: Receipt, what: string): McpToolError {
  if (receipt.status === "cancelled") {
    return new McpToolError("OUTCOME_UNKNOWN", what + " was cancelled before the browser ran it.");
  }
  if (receipt.refusal !== undefined) {
    return refusalError(receipt.refusal, what);
  }
  const code = receipt.errorCode ?? (receipt.status === "unknown" ? "OUTCOME_UNKNOWN" : "INVALID_ARGUMENT");
  const known = CONTRACT_MESSAGES[code];
  return new McpToolError(code, what + " failed. " + known.message, known.recovery);
}

/** Translate anything thrown while talking to the control plane into a tool error. */
export function normalizeError(error: unknown, what: string): McpToolError {
  if (error instanceof McpToolError) return error;
  if (error instanceof HttpCommandTransportError) {
    const body = error.body !== null && typeof error.body === "object" ? error.body as { errorCode?: unknown } : {};
    const errorCode = typeof body.errorCode === "string" ? body.errorCode : undefined;
    if (error.status === 401) {
      return new McpToolError("ENDPOINT_REJECTED", what + " failed: the control plane rejected the credentials (HTTP 401).",
        "Sign in again (bun services/auth-server/sign-in.ts ...) or check CLOUD_CHROME_AUTH_TOKEN.");
    }
    if (error.status === 403) {
      return new McpToolError("NOT_AUTHORIZED", what + " failed: this account is not allowed to run that command (HTTP 403" +
        (errorCode === undefined ? "" : ", " + errorCode) + ").",
      "Use a Space this account owns, or ask its owner for access.");
    }
    return new McpToolError("ENDPOINT_REJECTED", what + " failed: the control plane answered HTTP " + error.status +
      (errorCode === undefined ? "" : " (" + errorCode + ")") + ".");
  }
  if (error instanceof ReceiptFailureException && error.refusal !== undefined) {
    return refusalError(error.refusal, what);
  }
  if (error instanceof ContractErrorException) {
    const known = CONTRACT_MESSAGES[error.code];
    return new McpToolError(error.code, what + " failed: " + error.message, known.recovery);
  }
  if (error instanceof Error && (error.name === "AbortError" || error.name === "TimeoutError")) {
    return new McpToolError("TOOL_TIMEOUT", what + " was aborted before it finished.");
  }
  const message = error instanceof Error ? error.message : String(error);
  if (/ECONNREFUSED|ConnectionRefused|Unable to connect|fetch failed|ECONNRESET|ENOTFOUND|socket/i.test(message)) {
    return new McpToolError("ENDPOINT_UNREACHABLE", what + " failed: cannot reach the control plane (" + message + ").",
      "Check CLOUD_CHROME_COMMAND_URL and that the worker is running.");
  }
  return new McpToolError("INTERNAL", what + " failed unexpectedly: " + message);
}
