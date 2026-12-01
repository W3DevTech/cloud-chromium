import {
  ContractErrorException
} from "@cloud-chrome/contracts";
import type {
  GetSessionInput,
  LoginProvider,
  ProductSession
} from "@cloud-chrome/identity";

export interface AuthenticatedSubject {
  sessionId: string;
  subjectId: string;
  issuedAtMs: number;
  expiresAtMs: number;
}

export interface AuthenticateProductSessionInput {
  sessionId: string;
  nowMs: number;
}

/**
 * Resolve an opaque product session into the only identity shape accepted by
 * the control plane. A website cookie is not a valid input to this boundary.
 */
export async function authenticateProductSession(
  provider: Pick<LoginProvider, "getSession">,
  input: AuthenticateProductSessionInput
): Promise<AuthenticatedSubject> {
  assertIdentifier(input.sessionId, "sessionId");
  assertTimestamp(input.nowMs, "nowMs");

  let session: ProductSession | undefined;
  try {
    const lookup: GetSessionInput = {
      sessionId: input.sessionId,
      nowMs: input.nowMs
    };
    session = await provider.getSession(lookup);
  } catch {
    // A provider failure must not turn into an authenticated control-plane
    // request. The concrete provider error is deliberately not exposed here.
    throw notAuthorized("Product session could not be authenticated");
  }

  const subject = assertAuthenticatedProductSession(session, input.nowMs);
  if (subject.sessionId !== input.sessionId) {
    throw notAuthorized("Product session does not match the credential");
  }
  return subject;
}

/** Validate a provider result before it can cross into Space authorization. */
export function assertAuthenticatedProductSession(
  session: ProductSession | undefined,
  nowMs: number
): AuthenticatedSubject {
  assertTimestamp(nowMs, "nowMs");
  if (
    session === undefined ||
    session.credentialType !== "product-session" ||
    !isIdentifier(session.sessionId) ||
    !isIdentifier(session.subjectId) ||
    !Number.isFinite(session.issuedAtMs) ||
    !Number.isFinite(session.expiresAtMs) ||
    session.issuedAtMs > nowMs ||
    session.expiresAtMs <= session.issuedAtMs ||
    session.expiresAtMs <= nowMs
  ) {
    throw notAuthorized("Product session is missing, expired, or invalid");
  }

  return {
    sessionId: session.sessionId,
    subjectId: session.subjectId,
    issuedAtMs: session.issuedAtMs,
    expiresAtMs: session.expiresAtMs
  };
}

/** Re-check the session lifetime at each authorization boundary. */
export function assertSubjectSessionActive(
  subject: AuthenticatedSubject,
  nowMs: number
): void {
  assertTimestamp(nowMs, "nowMs");
  if (
    !isIdentifier(subject.sessionId) ||
    !isIdentifier(subject.subjectId) ||
    !Number.isFinite(subject.issuedAtMs) ||
    !Number.isFinite(subject.expiresAtMs) ||
    subject.issuedAtMs > nowMs ||
    subject.expiresAtMs <= subject.issuedAtMs ||
    subject.expiresAtMs <= nowMs
  ) {
    throw notAuthorized("Product session is expired or invalid");
  }
}

function notAuthorized(message: string): ContractErrorException {
  return new ContractErrorException("NOT_AUTHORIZED", message);
}

function assertIdentifier(value: unknown, field: string): asserts value is string {
  if (!isIdentifier(value)) {
    throw new ContractErrorException("INVALID_ARGUMENT", field + " must not be empty");
  }
}

function isIdentifier(value: unknown): value is string {
  return typeof value === "string" && value.trim().length > 0;
}

function assertTimestamp(value: unknown, field: string): asserts value is number {
  if (typeof value !== "number" || !Number.isFinite(value)) {
    throw new ContractErrorException("INVALID_ARGUMENT", field + " must be finite");
  }
}
