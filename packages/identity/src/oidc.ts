import * as oidc from "openid-client";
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
} from "./provider";

export interface OpenIdLoginOptions {
  issuer: URL;
  clientId: string;
  redirectUri: URL;
  /** Transport supplied by the application, never by a login request. */
  fetch?: oidc.CustomFetch;
}

interface PendingLogin {
  state: string;
  verifier: string;
  nonce: string;
  callerVerifier?: string;
  expiresAtMs: number;
}

const LOGIN_TTL_MS = 5 * 60_000;
const SESSION_TTL_MS = 15 * 60_000;

/** A public-client adapter for an explicitly selected HTTPS OIDC issuer. */
export class OpenIdLoginProvider implements LoginProvider {
  readonly providerId = "openid-connect";
  readonly capabilities: IdentityProviderCapabilities;
  private readonly flows = new Map<string, PendingLogin>();
  private readonly sessions = new Map<string, ProductSession>();

  private constructor(
    private readonly config: oidc.Configuration,
    private readonly redirectUri: string
  ) {
    this.capabilities = Object.freeze({
      providerId: this.providerId,
      issuer: config.serverMetadata().issuer,
      supportsPkce: "supported",
      tokenType: "opaque",
      supportsRefreshTokens: "unsupported"
    });
  }

  static async discover(options: OpenIdLoginOptions): Promise<OpenIdLoginProvider> {
    const { issuer, clientId, redirectUri } = options;
    const redirect = redirectUri.href;
    const loopback = redirectUri.hostname === "127.0.0.1" || redirectUri.hostname === "[::1]";
    if (
      issuer.protocol !== "https:" || issuer.username || issuer.password || issuer.search || issuer.hash ||
      !clientId.trim() || redirectUri.username || redirectUri.password || redirectUri.search ||
      redirectUri.hash || (redirectUri.protocol !== "https:" && !(loopback && redirectUri.protocol === "http:"))
    ) {
      throw new IdentityProviderError("INVALID_ARGUMENT", "Invalid OIDC issuer, client or redirect");
    }
    const config = await oidc.discovery(
      new URL(issuer.href),
      clientId,
      { token_endpoint_auth_method: "none" },
      oidc.None(),
      { timeout: 10, [oidc.customFetch]: options.fetch }
    );
    const metadata = config.serverMetadata();
    if (!metadata.supportsPKCE("S256") || !metadata.authorization_endpoint ||
      !metadata.token_endpoint || !metadata.jwks_uri) {
      throw new IdentityProviderError("INVALID_ARGUMENT", "Issuer must publish S256 PKCE and OIDC endpoints");
    }
    config.timeout = 10;
    oidc.enableNonRepudiationChecks(config);
    return new OpenIdLoginProvider(config, redirect);
  }

  getCapabilities(): IdentityProviderCapabilities {
    return { ...this.capabilities };
  }

  async beginLogin(input: BeginLoginInput): Promise<LoginStart> {
    this.requireRedirect(input.redirectUri);
    const now = Date.now();
    this.prune(now);
    if (this.flows.size >= 512) {
      throw new IdentityProviderError("INVALID_ARGUMENT", "Too many pending OIDC logins");
    }
    const verifier = input.codeVerifier ?? input.verifier ?? oidc.randomPKCECodeVerifier();
    if (!/^[A-Za-z0-9._~-]{43,128}$/.test(verifier)) {
      throw new IdentityProviderError("INVALID_ARGUMENT", "Invalid PKCE verifier");
    }
    const state = input.state ?? oidc.randomState();
    const nonce = input.nonce ?? oidc.randomNonce();
    if (!/^[A-Za-z0-9._~-]{22,256}$/.test(state) || !/^[A-Za-z0-9._~-]{22,256}$/.test(nonce)) {
      throw new IdentityProviderError("INVALID_ARGUMENT", "Invalid OIDC state or nonce");
    }
    const flowId = crypto.randomUUID();
    const expiresAtMs = now + LOGIN_TTL_MS;
    this.flows.set(flowId, {
      state,
      verifier,
      nonce,
      callerVerifier: input.codeVerifier ?? input.verifier,
      expiresAtMs
    });
    try {
      const url = oidc.buildAuthorizationUrl(this.config, {
        redirect_uri: this.redirectUri,
        scope: "openid",
        response_type: "code",
        state,
        nonce,
        code_challenge: await oidc.calculatePKCECodeChallenge(verifier),
        code_challenge_method: "S256"
      });
      return { flowId, authorizationUrl: url.href, state, expiresAtMs, capabilities: this.getCapabilities() };
    } catch {
      this.flows.delete(flowId);
      throw new IdentityProviderError("LOGIN_CODE_INVALID", "Could not start the OIDC login");
    }
  }

  async completeLogin(input: CompleteLoginInput): Promise<ProductSession> {
    this.requireRedirect(input.redirectUri);
    const flow = this.flows.get(input.flowId);
    if (flow === undefined) {
      throw new IdentityProviderError("LOGIN_FLOW_NOT_FOUND", "Unknown or already consumed OIDC login");
    }
    if (flow.expiresAtMs <= Date.now()) {
      this.flows.delete(input.flowId);
      throw new IdentityProviderError("LOGIN_EXPIRED", "OIDC login expired");
    }
    if (flow.state !== input.state) {
      throw new IdentityProviderError("LOGIN_STATE_MISMATCH", "OIDC callback state differs");
    }
    if (flow.callerVerifier !== (input.codeVerifier ?? input.verifier)) {
      throw new IdentityProviderError("LOGIN_VERIFIER_MISMATCH", "OIDC PKCE verifier differs");
    }
    if (!input.code || input.code.length > 4096) {
      throw new IdentityProviderError("LOGIN_CODE_INVALID", "Invalid authorization code");
    }
    // Consume before the network call so a concurrent callback cannot replay it.
    this.flows.delete(input.flowId);
    const callback = new URL(this.redirectUri);
    callback.searchParams.set("code", input.code);
    callback.searchParams.set("state", input.state);
    if (input.authorizationResponseIssuer !== undefined) {
      callback.searchParams.set("iss", input.authorizationResponseIssuer);
    }
    try {
      const tokens = await oidc.authorizationCodeGrant(this.config, callback, {
        expectedState: flow.state,
        expectedNonce: flow.nonce,
        pkceCodeVerifier: flow.verifier
      });
      const claims = tokens.claims();
      const now = Date.now();
      this.prune(now);
      if (!claims?.sub || !Number.isFinite(claims.exp) ||
        claims.exp * 1000 <= now || this.sessions.size >= 2048) {
        throw new Error("oidc_session_unavailable");
      }
      const session: ProductSession = {
        sessionId: crypto.randomUUID(),
        subjectId: claims.iss + "#" + encodeURIComponent(claims.sub),
        issuedAtMs: now,
        expiresAtMs: Math.min(now + SESSION_TTL_MS, claims.exp * 1000),
        credentialType: "product-session"
      };
      this.sessions.set(session.sessionId, session);
      return { ...session };
    } catch {
      throw new IdentityProviderError("LOGIN_CODE_INVALID", "OIDC code exchange or ID token validation failed");
    }
  }

  getSession(input: GetSessionInput | string): ProductSession | undefined {
    this.prune(Date.now());
    const session = this.sessions.get(typeof input === "string" ? input : input.sessionId);
    return session === undefined ? undefined : { ...session };
  }

  revokeSession(input: RevokeSessionInput | string): void {
    this.sessions.delete(typeof input === "string" ? input : input.sessionId);
  }

  private requireRedirect(redirect: string): void {
    if (redirect !== this.redirectUri) {
      throw new IdentityProviderError("LOGIN_REDIRECT_MISMATCH", "OIDC redirect does not match registration");
    }
  }

  private prune(now: number): void {
    for (const [id, flow] of this.flows) {
      if (flow.expiresAtMs <= now) {
        this.flows.delete(id);
      }
    }
    for (const [id, session] of this.sessions) {
      if (session.expiresAtMs <= now) {
        this.sessions.delete(id);
      }
    }
  }
}
