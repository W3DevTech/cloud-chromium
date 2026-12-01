/**
 * A provider result may be synchronous for local fixtures or asynchronous for
 * a network-backed adapter. The control-plane authorization boundary is
 * intentionally independent of that transport detail.
 */
export type ProviderResult<T> = T | Promise<T>;

export type CapabilitySupport = "supported" | "unsupported" | "unknown";

export type ProviderTokenType = "opaque" | "jwt" | "unknown";

/**
 * Capabilities describe an adapter; they do not select an issuer or protocol.
 * In particular, an absent issuer is expected while D1 is unresolved.
 */
export interface IdentityProviderCapabilities {
  providerId: string;
  issuer?: string;
  supportsPkce: CapabilitySupport;
  tokenType: ProviderTokenType;
  supportsRefreshTokens: CapabilitySupport;
}

/**
 * Product identity is represented by this session, never by a website cookie.
 * Website cookies remain inside the profile belonging to a Space.
 */
export interface ProductSession {
  sessionId: string;
  subjectId: string;
  issuedAtMs: number;
  expiresAtMs: number;
  credentialType: "product-session";
}

export interface BeginLoginInput {
  redirectUri: string;
  state?: string;
  /** Opaque client correlation value; validation is adapter-specific. */
  codeVerifier?: string;
  /** Alias retained for adapters that call the value a verifier. */
  verifier?: string;
  /** Opaque correlation value, not an OIDC implementation. */
  nonce?: string;
  nowMs?: number;
}

export interface LoginStart {
  flowId: string;
  authorizationUrl: string;
  state: string;
  expiresAtMs: number;
  capabilities: IdentityProviderCapabilities;
}

export interface CompleteLoginInput {
  flowId: string;
  redirectUri: string;
  state: string;
  code: string;
  authorizationResponseIssuer?: string;
  codeVerifier?: string;
  verifier?: string;
  nonce?: string;
  nowMs?: number;
}

export interface GetSessionInput {
  sessionId: string;
  nowMs?: number;
}

export interface RevokeSessionInput {
  sessionId: string;
}

export interface LoginProvider {
  readonly providerId: string;
  readonly capabilities: IdentityProviderCapabilities;
  getCapabilities(): IdentityProviderCapabilities;
  beginLogin(input: BeginLoginInput): ProviderResult<LoginStart>;
  completeLogin(input: CompleteLoginInput): ProviderResult<ProductSession>;
  getSession(
    input: GetSessionInput | string
  ): ProviderResult<ProductSession | undefined>;
  revokeSession(input: RevokeSessionInput | string): ProviderResult<void>;
}

export type IdentityProviderErrorCode =
  | "INVALID_ARGUMENT"
  | "LOGIN_FLOW_NOT_FOUND"
  | "LOGIN_EXPIRED"
  | "LOGIN_STATE_MISMATCH"
  | "LOGIN_REDIRECT_MISMATCH"
  | "LOGIN_VERIFIER_MISMATCH"
  | "LOGIN_NONCE_MISMATCH"
  | "LOGIN_CODE_INVALID"
  | "LOGIN_CODE_REUSED";

export class IdentityProviderError extends Error {
  readonly code: IdentityProviderErrorCode;

  constructor(code: IdentityProviderErrorCode, message: string) {
    super(message);
    this.name = "IdentityProviderError";
    this.code = code;
  }
}

export interface DeterministicTestProviderOptions {
  /** A fixed number or clock function keeps tests independent of wall time. */
  nowMs?: number | (() => number);
  loginTtlMs?: number;
  sessionTtlMs?: number;
  providerId?: string;
}

export interface ApproveLoginInput {
  flowId: string;
  subjectId: string;
}

interface LoginFlow {
  flowId: string;
  redirectUri: string;
  state: string;
  codeVerifier?: string;
  nonce?: string;
  expiresAtMs: number;
  authorizationCode?: string;
  subjectId?: string;
  completed: boolean;
}

/**
 * Deterministic provider fixture for adapter and control-plane tests.
 *
 * It models correlation, one-time authorization-code use, product sessions,
 * expiry, and logout without claiming to be an OAuth/OIDC issuer. It has no
 * network behavior, signing keys, discovery document, or website-cookie
 * integration.
 */
export class DeterministicTestProvider implements LoginProvider {
  readonly providerId: string;
  readonly capabilities: IdentityProviderCapabilities;
  private readonly clock: () => number;
  private readonly loginTtlMs: number;
  private readonly sessionTtlMs: number;
  private readonly flows = new Map<string, LoginFlow>();
  private readonly sessions = new Map<string, ProductSession>();
  private readonly revokedSessions = new Set<string>();
  private nextStateNumber = 1;
  private nextFlowNumber = 1;
  private nextCodeNumber = 1;
  private nextSessionNumber = 1;

  constructor(options: DeterministicTestProviderOptions = {}) {
    this.providerId = options.providerId ?? "deterministic-test";
    assertIdentifier(this.providerId, "providerId");
    const configuredNowMs = options.nowMs;
    this.clock = typeof configuredNowMs === "function"
      ? configuredNowMs
      : () => configuredNowMs ?? Date.now();
    this.loginTtlMs = options.loginTtlMs ?? 300_000;
    this.sessionTtlMs = options.sessionTtlMs ?? 3_600_000;
    assertPositiveInteger(this.loginTtlMs, "loginTtlMs");
    assertPositiveInteger(this.sessionTtlMs, "sessionTtlMs");
    this.capabilities = {
      providerId: this.providerId,
      supportsPkce: "supported",
      tokenType: "opaque",
      supportsRefreshTokens: "unsupported"
    };
  }

  getCapabilities(): IdentityProviderCapabilities {
    return cloneCapabilities(this.capabilities);
  }

  beginLogin(input: BeginLoginInput): LoginStart {
    const nowMs = input.nowMs ?? this.now();
    assertTimestamp(nowMs, "nowMs");
    assertIdentifier(input.redirectUri, "redirectUri");
    const state = input.state ?? this.allocate("state");
    assertIdentifier(state, "state");
    const codeVerifier = input.codeVerifier ?? input.verifier;
    if (codeVerifier !== undefined) {
      assertIdentifier(codeVerifier, "codeVerifier");
    }
    if (input.nonce !== undefined) {
      assertIdentifier(input.nonce, "nonce");
    }

    const flowId = this.allocate("flow");
    const flow: LoginFlow = {
      flowId,
      redirectUri: input.redirectUri,
      state,
      ...(codeVerifier === undefined ? {} : { codeVerifier }),
      ...(input.nonce === undefined ? {} : { nonce: input.nonce }),
      expiresAtMs: nowMs + this.loginTtlMs,
      completed: false
    };
    this.flows.set(flowId, flow);

    return {
      flowId,
      authorizationUrl: "test-login://" + this.providerId + "/" + flowId,
      state,
      expiresAtMs: flow.expiresAtMs,
      capabilities: cloneCapabilities(this.capabilities)
    };
  }

  /** Approve a pending fixture login and return its one-time code. */
  approveLogin(input: ApproveLoginInput): string {
    assertIdentifier(input.flowId, "flowId");
    assertIdentifier(input.subjectId, "subjectId");
    const flow = this.requireFlow(input.flowId);
    this.assertNotExpired(flow);
    if (flow.completed || flow.authorizationCode !== undefined) {
      throw new IdentityProviderError("LOGIN_CODE_REUSED", "Login flow was already approved");
    }

    const authorizationCode = this.allocate("code");
    flow.authorizationCode = authorizationCode;
    flow.subjectId = input.subjectId;
    return authorizationCode;
  }

  completeLogin(input: CompleteLoginInput): ProductSession {
    const nowMs = input.nowMs ?? this.now();
    assertTimestamp(nowMs, "nowMs");
    assertIdentifier(input.flowId, "flowId");
    assertIdentifier(input.redirectUri, "redirectUri");
    assertIdentifier(input.state, "state");
    assertIdentifier(input.code, "code");

    const flow = this.requireFlow(input.flowId);
    this.assertNotExpired(flow, nowMs);
    if (flow.completed) {
      throw new IdentityProviderError("LOGIN_CODE_REUSED", "Login flow was already completed");
    }
    if (flow.redirectUri !== input.redirectUri) {
      throw new IdentityProviderError("LOGIN_REDIRECT_MISMATCH", "Login redirect URI does not match");
    }
    if (flow.state !== input.state) {
      throw new IdentityProviderError("LOGIN_STATE_MISMATCH", "Login state does not match");
    }
    const codeVerifier = input.codeVerifier ?? input.verifier;
    if (flow.codeVerifier !== codeVerifier) {
      throw new IdentityProviderError("LOGIN_VERIFIER_MISMATCH", "Login verifier does not match");
    }
    if (flow.nonce !== input.nonce) {
      throw new IdentityProviderError("LOGIN_NONCE_MISMATCH", "Login nonce does not match");
    }
    if (flow.authorizationCode !== input.code || flow.subjectId === undefined) {
      throw new IdentityProviderError("LOGIN_CODE_INVALID", "Login authorization code is invalid");
    }

    flow.completed = true;
    const session: ProductSession = {
      sessionId: this.allocate("session"),
      subjectId: flow.subjectId,
      issuedAtMs: nowMs,
      expiresAtMs: nowMs + this.sessionTtlMs,
      credentialType: "product-session"
    };
    this.sessions.set(session.sessionId, session);
    return cloneSession(session);
  }

  getSession(input: GetSessionInput | string): ProductSession | undefined {
    const sessionId = typeof input === "string" ? input : input.sessionId;
    const nowMs = typeof input === "string" ? this.now() : input.nowMs ?? this.now();
    assertIdentifier(sessionId, "sessionId");
    assertTimestamp(nowMs, "nowMs");
    const session = this.sessions.get(sessionId);
    if (
      session === undefined ||
      this.revokedSessions.has(sessionId) ||
      session.expiresAtMs <= nowMs
    ) {
      return undefined;
    }
    return cloneSession(session);
  }

  revokeSession(input: RevokeSessionInput | string): void {
    const sessionId = typeof input === "string" ? input : input.sessionId;
    assertIdentifier(sessionId, "sessionId");
    this.revokedSessions.add(sessionId);
  }

  private requireFlow(flowId: string): LoginFlow {
    const flow = this.flows.get(flowId);
    if (flow === undefined) {
      throw new IdentityProviderError("LOGIN_FLOW_NOT_FOUND", "Login flow does not exist");
    }
    return flow;
  }

  private assertNotExpired(flow: LoginFlow, nowMs = this.now()): void {
    if (flow.expiresAtMs <= nowMs) {
      throw new IdentityProviderError("LOGIN_EXPIRED", "Login flow has expired");
    }
  }

  private allocate(prefix: string): string {
    if (prefix === "state") {
      return prefix + "-" + this.nextStateNumber++;
    }
    if (prefix === "flow") {
      return prefix + "-" + this.nextFlowNumber++;
    }
    if (prefix === "code") {
      return prefix + "-" + this.nextCodeNumber++;
    }
    if (prefix === "session") {
      return prefix + "-" + this.nextSessionNumber++;
    }
    throw new IdentityProviderError("INVALID_ARGUMENT", "Unknown deterministic identifier prefix");
  }

  private now(): number {
    const nowMs = this.clock();
    assertTimestamp(nowMs, "clock");
    return nowMs;
  }
}

function cloneCapabilities(
  capabilities: IdentityProviderCapabilities
): IdentityProviderCapabilities {
  return { ...capabilities };
}

function cloneSession(session: ProductSession): ProductSession {
  return { ...session };
}

function assertIdentifier(value: unknown, field: string): asserts value is string {
  if (typeof value !== "string" || value.trim().length === 0) {
    throw new IdentityProviderError("INVALID_ARGUMENT", field + " must not be empty");
  }
}

function assertPositiveInteger(value: unknown, field: string): asserts value is number {
  if (typeof value !== "number" || !Number.isInteger(value) || value <= 0) {
    throw new IdentityProviderError("INVALID_ARGUMENT", field + " must be a positive integer");
  }
}

function assertTimestamp(value: unknown, field: string): asserts value is number {
  if (typeof value !== "number" || !Number.isFinite(value)) {
    throw new IdentityProviderError("INVALID_ARGUMENT", field + " must be finite");
  }
}
