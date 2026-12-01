import { ContractErrorException } from "./error";
import { PROTOCOL_VERSION, type CommandEnvelope } from "./types";

export const DEFAULT_MAX_COMMAND_DEADLINE_MS = 60_000;

export interface CommandValidationOptions {
  nowMs: number;
  maxDeadlineMs?: number;
}

export interface CommandPrincipal {
  subjectId: string;
  teamId: string;
}

export interface CommandAuthorizationContext {
  principal: CommandPrincipal;
  authorizedSpaceIds: readonly string[];
}

function assertNonEmpty(value: unknown, field: string): void {
  if (typeof value !== "string" || value.trim().length === 0) {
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

export function validateCommandEnvelope<TParams>(
  command: CommandEnvelope<TParams>,
  options: CommandValidationOptions
): void {
  const maxDeadlineMs = options.maxDeadlineMs ?? DEFAULT_MAX_COMMAND_DEADLINE_MS;

  if (command.protocolVersion !== PROTOCOL_VERSION) {
    throw new ContractErrorException("INVALID_ARGUMENT", "Unsupported protocol version");
  }
  assertNonEmpty(command.requestId, "requestId");
  assertNonEmpty(command.spaceId, "spaceId");
  if (command.taskId !== undefined) {
    assertNonEmpty(command.taskId, "taskId");
  }
  if (command.pageId !== undefined) {
    assertNonEmpty(command.pageId, "pageId");
  }
  assertNonNegativeInteger(command.expectedEpoch, "expectedEpoch");
  assertNonNegativeInteger(command.expectedRuntimeGeneration, "expectedRuntimeGeneration");
  if (command.expectedDocumentGeneration !== undefined) {
    assertNonNegativeInteger(command.expectedDocumentGeneration, "expectedDocumentGeneration");
  }
  assertNonEmpty(command.method, "method");
  if (!Number.isInteger(command.deadlineMs) || command.deadlineMs <= options.nowMs) {
    throw new ContractErrorException("DEADLINE_EXCEEDED", "Command deadline must be in the future");
  }
  if (command.deadlineMs - options.nowMs > maxDeadlineMs) {
    throw new ContractErrorException("DEADLINE_EXCEEDED", "Command deadline exceeds the allowed bound");
  }
}

export function isCommandEnvelope(input: unknown): input is CommandEnvelope {
  if (typeof input !== "object" || input === null) {
    return false;
  }

  try {
    validateCommandEnvelope(input as CommandEnvelope, { nowMs: 0 });
    return true;
  } catch {
    return false;
  }
}

export function isSpaceAuthorized(
  command: Pick<CommandEnvelope, "spaceId">,
  context: CommandAuthorizationContext
): boolean {
  return context.authorizedSpaceIds.includes(command.spaceId);
}

export function assertSpaceAuthorized(
  command: Pick<CommandEnvelope, "spaceId">,
  context: CommandAuthorizationContext
): void {
  if (!isSpaceAuthorized(command, context)) {
    throw new ContractErrorException(
      "NOT_AUTHORIZED",
      "Principal " + context.principal.subjectId + " is not authorized for Space " + command.spaceId
    );
  }
}
