import {
  IdentityProviderError,
  type GetSessionInput,
  type IdentityProviderCapabilities,
  type LoginProvider,
  type LoginStart,
  type ProductSession,
  type RevokeSessionInput
} from "@cloud-chrome/identity";

export interface LauncherSessionProviderOptions {
  /** The launcher, for example https://cloudchromium.w3dev.app. */
  launcherOrigin: string;
  sandboxId: string;
  /** Per-sandbox secret the launcher gave this worker at start. */
  sandboxSecret: string;
  /** How long an active answer is reused. */
  cacheMs?: number;
  fetch?: typeof fetch;
  now?: () => number;
}

interface CachedAnswer {
  session?: ProductSession;
  untilMs: number;
}

const NEGATIVE_CACHE_MS = 5_000;
const MAX_CACHE_ENTRIES = 256;

/**
 * A verify-only product identity for a worker in a launcher-managed sandbox.
 * Sign-in happens at the launcher; the worker asks the launcher whether a
 * bearer is a live session for this sandbox's owner. It holds no database
 * credentials, and logout at the launcher takes effect within `cacheMs`.
 */
export class LauncherSessionProvider implements LoginProvider {
  readonly providerId = "cloudchromium-launcher";
  readonly capabilities: IdentityProviderCapabilities;
  private readonly origin: string;
  private readonly cacheMs: number;
  private readonly fetchImpl: typeof fetch;
  private readonly now: () => number;
  private readonly cache = new Map<string, CachedAnswer>();

  constructor(private readonly options: LauncherSessionProviderOptions) {
    const url = new URL(options.launcherOrigin);
    const loopback = url.hostname === "127.0.0.1" || url.hostname === "localhost";
    if ((url.protocol !== "https:" && !(loopback && url.protocol === "http:")) || url.origin !== options.launcherOrigin.replace(/\/$/, "")) {
      throw new Error("launcher_origin_must_be_an_https_origin");
    }
    if (!/^bx_[a-z0-9]{6,32}$/.test(options.sandboxId) || options.sandboxSecret.length < 32) {
      throw new Error("launcher_sandbox_identity_invalid");
    }
    this.origin = url.origin;
    this.cacheMs = options.cacheMs ?? 30_000;
    this.fetchImpl = options.fetch ?? fetch;
    this.now = options.now ?? Date.now;
    this.capabilities = Object.freeze({
      providerId: this.providerId,
      issuer: this.origin + "/auth",
      supportsPkce: "unsupported",
      tokenType: "opaque",
      supportsRefreshTokens: "unsupported"
    });
  }

  getCapabilities(): IdentityProviderCapabilities {
    return { ...this.capabilities };
  }

  beginLogin(): LoginStart {
    throw new IdentityProviderError("INVALID_ARGUMENT", "Sign in at " + this.origin);
  }

  completeLogin(): ProductSession {
    throw new IdentityProviderError("INVALID_ARGUMENT", "Sign in at " + this.origin);
  }

  async getSession(input: GetSessionInput | string): Promise<ProductSession | undefined> {
    const token = typeof input === "string" ? input : input.sessionId;
    const now = typeof input === "string" ? this.now() : input.nowMs ?? this.now();
    if (typeof token !== "string" || token.length === 0 || token.length > 256) {
      return undefined;
    }
    const key = await digest(token);
    const cached = this.cache.get(key);
    if (cached !== undefined && cached.untilMs > this.now()) {
      return cached.session !== undefined && cached.session.expiresAtMs > now ? { ...cached.session } : undefined;
    }
    const response = await this.fetchImpl(this.origin + "/api/sessions/introspect", {
      method: "POST",
      headers: { "content-type": "application/json", authorization: "Bearer " + this.options.sandboxSecret },
      body: JSON.stringify({ sandboxId: this.options.sandboxId, token }),
      signal: AbortSignal.timeout(5_000)
    });
    if (!response.ok) {
      await response.body?.cancel();
      // Fail closed without caching, so a launcher outage does not stick.
      throw new Error("launcher_introspection_failed_" + response.status);
    }
    const body = await response.json() as {
      active?: unknown; subjectId?: unknown; issuedAtMs?: unknown; expiresAtMs?: unknown;
    };
    let session: ProductSession | undefined;
    if (body.active === true && typeof body.subjectId === "string" &&
      typeof body.issuedAtMs === "number" && typeof body.expiresAtMs === "number") {
      session = {
        sessionId: token,
        subjectId: body.subjectId,
        issuedAtMs: body.issuedAtMs,
        expiresAtMs: body.expiresAtMs,
        credentialType: "product-session"
      };
    }
    this.remember(key, {
      ...(session === undefined ? {} : { session }),
      untilMs: this.now() + (session === undefined ? NEGATIVE_CACHE_MS : this.cacheMs)
    });
    return session !== undefined && session.expiresAtMs > now ? { ...session } : undefined;
  }

  async revokeSession(input: RevokeSessionInput | string): Promise<void> {
    const token = typeof input === "string" ? input : input.sessionId;
    if (typeof token !== "string" || token.length === 0 || token.length > 256) {
      return;
    }
    this.cache.delete(await digest(token));
    const response = await this.fetchImpl(this.origin + "/api/product/logout", {
      method: "POST",
      headers: { authorization: "Bearer " + token },
      signal: AbortSignal.timeout(5_000)
    });
    await response.body?.cancel();
    if (!response.ok) {
      throw new Error("launcher_logout_failed_" + response.status);
    }
  }

  private remember(key: string, answer: CachedAnswer): void {
    if (this.cache.size >= MAX_CACHE_ENTRIES) {
      const now = this.now();
      for (const [entry, value] of this.cache) {
        if (value.untilMs <= now) this.cache.delete(entry);
      }
      if (this.cache.size >= MAX_CACHE_ENTRIES) {
        this.cache.delete(this.cache.keys().next().value!);
      }
    }
    this.cache.set(key, answer);
  }
}

export interface LauncherHeartbeatOptions {
  launcherOrigin: string;
  sandboxId: string;
  sandboxSecret: string;
  idleForMs: () => number;
  intervalMs?: number;
  fetch?: typeof fetch;
  log?: (entry: Record<string, unknown>) => void;
}

/**
 * Report idle time to the launcher every minute. The launcher stops the
 * sandbox once the idle window passes; the worker does not stop itself.
 */
export function startLauncherHeartbeat(options: LauncherHeartbeatOptions): () => void {
  const fetchImpl = options.fetch ?? fetch;
  const log = options.log ?? ((entry) => console.log(JSON.stringify(entry)));
  const beat = async () => {
    try {
      const response = await fetchImpl(options.launcherOrigin + "/api/sandboxes/heartbeat", {
        method: "POST",
        headers: { "content-type": "application/json", authorization: "Bearer " + options.sandboxSecret },
        body: JSON.stringify({ sandboxId: options.sandboxId, idleForMs: options.idleForMs() }),
        signal: AbortSignal.timeout(10_000)
      });
      const body = await response.json().catch(() => ({})) as { action?: unknown };
      if (!response.ok || body.action === "stop") {
        log({ service: "cloud-chrome-control-plane", heartbeat: response.status, action: body.action });
      }
    } catch (error) {
      log({ service: "cloud-chrome-control-plane", heartbeat: "failed", error: String(error) });
    }
  };
  const timer = setInterval(() => void beat(), options.intervalMs ?? 60_000);
  void beat();
  return () => clearInterval(timer);
}

async function digest(value: string): Promise<string> {
  const hash = await crypto.subtle.digest("SHA-256", new TextEncoder().encode(value));
  return Buffer.from(hash).toString("base64url");
}
