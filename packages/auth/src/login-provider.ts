import {
  IdentityProviderError,
  type BeginLoginInput,
  type CompleteLoginInput,
  type GetSessionInput,
  type IdentityProviderCapabilities,
  type LoginProvider,
  type LoginStart,
  type ProductSession,
  type RevokeSessionInput
} from "@cloud-chrome/identity";
import { requireOrigin } from "./better-auth";
import type { ProductSessionStore } from "./session-store";

/** The loopback callback the native browser and CLI listen on. */
export const DEFAULT_LOOPBACK_REDIRECT = "http://127.0.0.1:49152/callback";
export const AUTHORIZE_PATH = "/auth/authorize";

const LOGIN_TTL_MS = 5 * 60_000;
const CODE_TTL_MS = 60_000;
const DEFAULT_SESSION_TTL_MS = 15 * 60_000;
const MAX_PENDING_FLOWS = 512;

export interface BetterAuthLoginProviderOptions {
  publicOrigin: string;
  sessions: ProductSessionStore;
  redirectUris?: readonly string[];
  sessionTtlMs?: number;
  now?: () => number;
}

interface PendingFlow {
  state: string;
  redirectUri: string;
  expiresAtMs: number;
  code?: { hash: string; userId: string; expiresAtMs: number };
}

export interface FlowSummary {
  flowId: string;
  expiresAtMs: number;
  approved: boolean;
}

/**
 * Product login backed by Better Auth email/password accounts.
 *
 * It keeps the authorization-code shape the native browser already speaks:
 * `beginLogin` returns a URL under `<origin>/auth/`, the sign-in page approves
 * the flow for the signed-in account and redirects to the loopback callback
 * with a one-time code, and `completeLogin` exchanges that code for a
 * short-lived product session stored by digest.
 */
export class BetterAuthLoginProvider implements LoginProvider {
  readonly providerId = "better-auth";
  readonly capabilities: IdentityProviderCapabilities;
  readonly issuer: string;
  private readonly origin: string;
  private readonly redirectUris: ReadonlySet<string>;
  private readonly sessionTtlMs: number;
  private readonly now: () => number;
  private readonly flows = new Map<string, PendingFlow>();

  constructor(private readonly options: BetterAuthLoginProviderOptions) {
    this.origin = requireOrigin(options.publicOrigin);
    this.issuer = this.origin + "/auth";
    const redirects = options.redirectUris ?? [DEFAULT_LOOPBACK_REDIRECT];
    for (const redirect of redirects) {
      assertLoopbackRedirect(redirect);
    }
    this.redirectUris = new Set(redirects);
    this.sessionTtlMs = options.sessionTtlMs ?? DEFAULT_SESSION_TTL_MS;
    if (!Number.isInteger(this.sessionTtlMs) || this.sessionTtlMs < 60_000 || this.sessionTtlMs > 24 * 3_600_000) {
      throw new Error("product_session_ttl_out_of_range");
    }
    this.now = options.now ?? Date.now;
    this.capabilities = Object.freeze({
      providerId: this.providerId,
      issuer: this.issuer,
      supportsPkce: "unsupported",
      tokenType: "opaque",
      supportsRefreshTokens: "unsupported"
    });
  }

  getCapabilities(): IdentityProviderCapabilities {
    return { ...this.capabilities };
  }

  beginLogin(input: BeginLoginInput): LoginStart {
    if (!this.redirectUris.has(input.redirectUri)) {
      throw new IdentityProviderError("LOGIN_REDIRECT_MISMATCH", "Redirect is not registered");
    }
    const now = this.now();
    this.prune(now);
    if (this.flows.size >= MAX_PENDING_FLOWS) {
      throw new IdentityProviderError("INVALID_ARGUMENT", "Too many pending sign-ins");
    }
    const state = input.state ?? randomToken(24);
    if (!/^[A-Za-z0-9._~-]{22,256}$/.test(state)) {
      throw new IdentityProviderError("INVALID_ARGUMENT", "Invalid state");
    }
    const flowId = randomToken(24);
    const expiresAtMs = now + LOGIN_TTL_MS;
    this.flows.set(flowId, { state, redirectUri: input.redirectUri, expiresAtMs });
    const url = new URL(AUTHORIZE_PATH, this.origin);
    url.searchParams.set("flow", flowId);
    return { flowId, authorizationUrl: url.href, state, expiresAtMs, capabilities: this.getCapabilities() };
  }

  /** Describe a pending flow for the sign-in page, or undefined when unusable. */
  describeFlow(flowId: string): FlowSummary | undefined {
    const flow = this.liveFlow(flowId);
    return flow === undefined ? undefined
      : { flowId, expiresAtMs: flow.expiresAtMs, approved: flow.code !== undefined };
  }

  /**
   * Bind a pending flow to a signed-in account. Returns the loopback URL the
   * browser must open. A flow can be approved only once.
   */
  async approve(flowId: string, userId: string): Promise<string> {
    if (!userId) {
      throw new IdentityProviderError("INVALID_ARGUMENT", "Missing account");
    }
    const flow = this.liveFlow(flowId);
    if (flow === undefined) {
      throw new IdentityProviderError("LOGIN_FLOW_NOT_FOUND", "Unknown or expired sign-in");
    }
    if (flow.code !== undefined) {
      throw new IdentityProviderError("LOGIN_CODE_REUSED", "Sign-in was already approved");
    }
    const code = randomToken(32);
    flow.code = {
      hash: await digest(code),
      userId,
      expiresAtMs: Math.min(flow.expiresAtMs, this.now() + CODE_TTL_MS)
    };
    const callback = new URL(flow.redirectUri);
    callback.searchParams.set("code", code);
    callback.searchParams.set("state", flow.state);
    return callback.href;
  }

  /** Cancel a pending flow and return the loopback URL that reports it. */
  deny(flowId: string): string {
    const flow = this.liveFlow(flowId);
    if (flow === undefined) {
      throw new IdentityProviderError("LOGIN_FLOW_NOT_FOUND", "Unknown or expired sign-in");
    }
    this.flows.delete(flowId);
    const callback = new URL(flow.redirectUri);
    callback.searchParams.set("error", "access_denied");
    callback.searchParams.set("state", flow.state);
    return callback.href;
  }

  async completeLogin(input: CompleteLoginInput): Promise<ProductSession> {
    const flow = this.flows.get(input.flowId);
    if (flow === undefined) {
      throw new IdentityProviderError("LOGIN_FLOW_NOT_FOUND", "Unknown or already consumed sign-in");
    }
    const now = this.now();
    if (flow.expiresAtMs <= now) {
      this.flows.delete(input.flowId);
      throw new IdentityProviderError("LOGIN_EXPIRED", "Sign-in expired");
    }
    if (flow.redirectUri !== input.redirectUri) {
      throw new IdentityProviderError("LOGIN_REDIRECT_MISMATCH", "Redirect does not match the sign-in");
    }
    if (flow.state !== input.state) {
      throw new IdentityProviderError("LOGIN_STATE_MISMATCH", "Callback state differs");
    }
    if (typeof input.code !== "string" || input.code.length === 0 || input.code.length > 256) {
      throw new IdentityProviderError("LOGIN_CODE_INVALID", "Invalid authorization code");
    }
    const issued = flow.code;
    // Consume on the first exchange attempt so a code cannot be guessed twice.
    this.flows.delete(input.flowId);
    if (issued === undefined || issued.expiresAtMs <= now ||
      !constantTimeEqual(issued.hash, await digest(input.code))) {
      throw new IdentityProviderError("LOGIN_CODE_INVALID", "Invalid authorization code");
    }
    const token = randomToken(32);
    const session: ProductSession = {
      sessionId: token,
      subjectId: this.subjectFor(issued.userId),
      issuedAtMs: now,
      expiresAtMs: now + this.sessionTtlMs,
      credentialType: "product-session"
    };
    await this.options.sessions.create({
      tokenHash: await digest(token),
      userId: issued.userId,
      subjectId: session.subjectId,
      issuedAtMs: session.issuedAtMs,
      expiresAtMs: session.expiresAtMs
    });
    return { ...session };
  }

  async getSession(input: GetSessionInput | string): Promise<ProductSession | undefined> {
    const token = typeof input === "string" ? input : input.sessionId;
    if (typeof token !== "string" || token.length === 0 || token.length > 256) {
      return undefined;
    }
    const record = await this.options.sessions.find(await digest(token));
    const now = typeof input === "string" ? this.now() : input.nowMs ?? this.now();
    if (record === undefined || record.revokedAtMs !== undefined || record.expiresAtMs <= now) {
      return undefined;
    }
    return {
      sessionId: token,
      subjectId: record.subjectId,
      issuedAtMs: record.issuedAtMs,
      expiresAtMs: record.expiresAtMs,
      credentialType: "product-session"
    };
  }

  async revokeSession(input: RevokeSessionInput | string): Promise<void> {
    const token = typeof input === "string" ? input : input.sessionId;
    if (typeof token === "string" && token.length > 0 && token.length <= 256) {
      await this.options.sessions.revoke(await digest(token), this.now());
    }
  }

  /** Issuer-qualified subject used by Space ownership and membership. */
  subjectFor(userId: string): string {
    return this.issuer + "#" + encodeURIComponent(userId);
  }

  private liveFlow(flowId: string): PendingFlow | undefined {
    const now = this.now();
    this.prune(now);
    return this.flows.get(flowId);
  }

  private prune(now: number): void {
    for (const [id, flow] of this.flows) {
      if (flow.expiresAtMs <= now) {
        this.flows.delete(id);
      }
    }
  }
}

function assertLoopbackRedirect(value: string): void {
  const url = new URL(value);
  if (url.protocol !== "http:" || url.hostname !== "127.0.0.1" || !url.port ||
    url.username || url.password || url.search || url.hash || url.href !== value) {
    throw new Error("product_login_redirect_must_be_ipv4_loopback");
  }
}

function randomToken(bytes: number): string {
  return Buffer.from(crypto.getRandomValues(new Uint8Array(bytes))).toString("base64url");
}

async function digest(value: string): Promise<string> {
  const hash = await crypto.subtle.digest("SHA-256", new TextEncoder().encode(value));
  return Buffer.from(hash).toString("base64url");
}

function constantTimeEqual(left: string, right: string): boolean {
  if (left.length !== right.length) {
    return false;
  }
  let difference = 0;
  for (let index = 0; index < left.length; index += 1) {
    difference |= left.charCodeAt(index) ^ right.charCodeAt(index);
  }
  return difference === 0;
}
