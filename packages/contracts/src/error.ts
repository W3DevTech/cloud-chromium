export const CONTRACT_ERROR_CODES = [
  "NOT_AUTHORIZED",
  "LEASE_STALE",
  "RUNTIME_REPLACED",
  "REF_STALE",
  "DEADLINE_EXCEEDED",
  "OUTCOME_UNKNOWN",
  "INVALID_ARGUMENT",
  "RESYNC_REQUIRED"
] as const;

export type ContractErrorCode = (typeof CONTRACT_ERROR_CODES)[number];

export interface ContractError {
  code: ContractErrorCode;
  message: string;
  retryable: boolean;
  details?: Record<string, string | number | boolean>;
}

export class ContractErrorException extends Error {
  readonly code: ContractErrorCode;

  constructor(code: ContractErrorCode, message: string) {
    super(message);
    this.name = "ContractErrorException";
    this.code = code;
  }
}

export function createContractError(
  code: ContractErrorCode,
  message: string,
  retryable = false,
  details?: Record<string, string | number | boolean>
): ContractError {
  return {
    code,
    message,
    retryable,
    ...(details ? { details } : {})
  };
}
