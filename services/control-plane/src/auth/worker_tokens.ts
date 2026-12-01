import { ContractErrorException } from "@cloud-chrome/contracts";
import type { SpaceCapability } from "../authorization";
import type { SpaceAclService } from "./space_acl";
import type { AuthenticatedSubject } from "./session";

export const DEFAULT_MAX_WORKER_TOKEN_TTL_MS = 5 * 60 * 1_000;

export interface WorkerTokenClaims {
  tokenId: string;
  subjectId: string;
  sessionId?: string;
  audience: string;
  spaceId: string;
  runtimeGeneration: number;
  operation: string;
  issuedAtMs: number;
  expiresAtMs: number;
}

export interface WorkerToken {
  token: string;
  claims: WorkerTokenClaims;
}

export interface IssueWorkerTokenInput {
  subjectId: string;
  sessionId?: string;
  audience: string;
  spaceId: string;
  runtimeGeneration: number;
  operation: string;
  nowMs: number;
  ttlMs: number;
  tokenId?: string;
}

export interface CheckWorkerTokenInput {
  token: string;
  audience: string;
  spaceId: string;
  runtimeGeneration: number;
  operation: string;
  nowMs: number;
}

export interface IssueAuthorizedWorkerTokenInput
  extends Omit<IssueWorkerTokenInput, "subjectId" | "sessionId"> {
  capability: SpaceCapability;
}

export interface CheckAuthorizedWorkerTokenInput extends CheckWorkerTokenInput {
  capability: SpaceCapability;
}

interface StoredWorkerToken {
  token: string;
  claims: WorkerTokenClaims;
}

/**
 * Bounded local worker credentials. Opaque tokens are valid only in the
 * issuing process and rely on live Space membership for authorization.
 */
export class WorkerTokenService {
  private readonly tokens = new Map<string, StoredWorkerToken>();
  private readonly revokedTokens = new Set<string>();
  private readonly revokedSubjects = new Set<string>();
  private readonly revokedSessions = new Set<string>();
  private readonly maxTtlMs: number;

  constructor(maxTtlMs = DEFAULT_MAX_WORKER_TOKEN_TTL_MS) {
    if (!Number.isInteger(maxTtlMs) || maxTtlMs <= 0) {
      throw new ContractErrorException(
        "INVALID_ARGUMENT",
        "maxTtlMs must be a positive integer"
      );
    }
    this.maxTtlMs = maxTtlMs;
  }

  issue(input: IssueWorkerTokenInput): WorkerToken {
    assertIdentifier(input.subjectId, "subjectId");
    if (input.sessionId !== undefined) {
      assertIdentifier(input.sessionId, "sessionId");
    }
    assertIdentifier(input.audience, "audience");
    assertIdentifier(input.spaceId, "spaceId");
    assertIdentifier(input.operation, "operation");
    assertTimestamp(input.nowMs, "nowMs");
    assertNonNegativeInteger(input.runtimeGeneration, "runtimeGeneration");
    if (!Number.isInteger(input.ttlMs) || input.ttlMs <= 0 || input.ttlMs > this.maxTtlMs) {
      throw new ContractErrorException(
        "INVALID_ARGUMENT",
        "ttlMs must be a positive integer within the worker-token limit"
      );
    }

    for (const [token, stored] of this.tokens) {
      if (stored.claims.expiresAtMs <= input.nowMs) {
        this.tokens.delete(token);
        this.revokedTokens.delete(stored.claims.tokenId);
      }
    }
    if (this.tokens.size >= 4096) {
      throw new Error("worker_credential_limit_reached");
    }
    const tokenId = input.tokenId ?? "worker-token-" + crypto.randomUUID();
    assertIdentifier(tokenId, "tokenId");
    if (this.tokens.has(tokenId)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Worker token already exists");
    }

    const claims: WorkerTokenClaims = {
      tokenId,
      subjectId: input.subjectId,
      ...(input.sessionId === undefined ? {} : { sessionId: input.sessionId }),
      audience: input.audience,
      spaceId: input.spaceId,
      runtimeGeneration: input.runtimeGeneration,
      operation: input.operation,
      issuedAtMs: input.nowMs,
      expiresAtMs: input.nowMs + input.ttlMs
    };
    const stored: StoredWorkerToken = {
      token: tokenId,
      claims
    };
    this.tokens.set(tokenId, stored);
    return cloneToken(stored);
  }

  /**
   * Issue only after the current product session has a live Space membership.
   * The low-level `issue` method remains useful for constructing isolated
   * worker fixtures, but callers handling a user request should use this path.
   */
  issueForSubject(
    access: SpaceAclService,
    subject: AuthenticatedSubject,
    input: IssueAuthorizedWorkerTokenInput
  ): WorkerToken {
    access.requireMembership(subject, {
      spaceId: input.spaceId,
      nowMs: input.nowMs,
      capability: input.capability
    });
    return this.issue({
      ...input,
      subjectId: subject.subjectId,
      sessionId: subject.sessionId
    });
  }

  get(token: string): WorkerToken | undefined {
    assertIdentifier(token, "token");
    const stored = this.tokens.get(token);
    return stored === undefined ? undefined : cloneToken(stored);
  }

  /** Check every request-bound claim before returning the token claims. */
  check(input: CheckWorkerTokenInput): WorkerTokenClaims {
    assertIdentifier(input.token, "token");
    assertIdentifier(input.audience, "audience");
    assertIdentifier(input.spaceId, "spaceId");
    assertIdentifier(input.operation, "operation");
    assertTimestamp(input.nowMs, "nowMs");
    assertNonNegativeInteger(input.runtimeGeneration, "runtimeGeneration");

    const stored = this.tokens.get(input.token);
    if (
      stored === undefined ||
      this.revokedTokens.has(stored.claims.tokenId) ||
      this.revokedSubjects.has(stored.claims.subjectId) ||
      (stored.claims.sessionId !== undefined && this.revokedSessions.has(stored.claims.sessionId))
    ) {
      throw notAuthorized("Worker token is unknown or revoked");
    }
    if (stored.claims.expiresAtMs <= input.nowMs) {
      throw notAuthorized("Worker token is expired");
    }
    if (stored.claims.issuedAtMs > input.nowMs) {
      throw notAuthorized("Worker token is not active yet");
    }
    if (stored.claims.audience !== input.audience) {
      throw notAuthorized("Worker token audience does not match");
    }
    if (stored.claims.spaceId !== input.spaceId) {
      throw notAuthorized("Worker token Space does not match");
    }
    if (stored.claims.runtimeGeneration !== input.runtimeGeneration) {
      throw new ContractErrorException(
        "RUNTIME_REPLACED",
        "Worker token runtime generation is stale"
      );
    }
    if (stored.claims.operation !== input.operation) {
      throw notAuthorized("Worker token operation does not match");
    }
    return { ...stored.claims };
  }

  verify(input: CheckWorkerTokenInput): WorkerTokenClaims {
    return this.check(input);
  }

  /** Check token claims and re-check live membership for a control request. */
  checkForSubject(
    access: SpaceAclService,
    subject: AuthenticatedSubject,
    input: CheckAuthorizedWorkerTokenInput
  ): WorkerTokenClaims {
    const claims = this.check(input);
    if (
      claims.subjectId !== subject.subjectId ||
      (claims.sessionId !== undefined && claims.sessionId !== subject.sessionId)
    ) {
      throw notAuthorized("Worker token subject does not match the session");
    }
    access.requireMembership(subject, {
      spaceId: input.spaceId,
      nowMs: input.nowMs,
      capability: input.capability
    });
    return claims;
  }

  revoke(token: string): boolean {
    assertIdentifier(token, "token");
    const stored = this.tokens.get(token);
    if (stored === undefined) {
      return false;
    }
    this.revokedTokens.add(stored.claims.tokenId);
    return true;
  }

  revokeSubject(subjectId: string): number {
    assertIdentifier(subjectId, "subjectId");
    this.revokedSubjects.add(subjectId);
    return this.countMatching((claims) => claims.subjectId === subjectId);
  }

  revokeSession(sessionId: string): number {
    assertIdentifier(sessionId, "sessionId");
    this.revokedSessions.add(sessionId);
    return this.countMatching((claims) => claims.sessionId === sessionId);
  }

  revokeSpaceSubject(spaceId: string, subjectId: string): number {
    assertIdentifier(spaceId, "spaceId");
    assertIdentifier(subjectId, "subjectId");
    return this.countMatching((claims) => (
      claims.spaceId === spaceId && claims.subjectId === subjectId
    ));
  }

  private countMatching(predicate: (claims: WorkerTokenClaims) => boolean): number {
    let count = 0;
    for (const token of this.tokens.values()) {
      if (predicate(token.claims)) {
        this.revokedTokens.add(token.claims.tokenId);
        count += 1;
      }
    }
    return count;
  }
}

function cloneToken(token: StoredWorkerToken): WorkerToken {
  return {
    token: token.token,
    claims: { ...token.claims }
  };
}

function notAuthorized(message: string): ContractErrorException {
  return new ContractErrorException("NOT_AUTHORIZED", message);
}

function assertIdentifier(value: unknown, field: string): asserts value is string {
  if (typeof value !== "string" || value.trim().length === 0) {
    throw new ContractErrorException("INVALID_ARGUMENT", field + " must not be empty");
  }
}

function assertTimestamp(value: unknown, field: string): asserts value is number {
  if (typeof value !== "number" || !Number.isFinite(value)) {
    throw new ContractErrorException("INVALID_ARGUMENT", field + " must be finite");
  }
}

function assertNonNegativeInteger(value: unknown, field: string): asserts value is number {
  if (typeof value !== "number" || !Number.isInteger(value) || value < 0) {
    throw new ContractErrorException(
      "INVALID_ARGUMENT",
      field + " must be a non-negative integer"
    );
  }
}
