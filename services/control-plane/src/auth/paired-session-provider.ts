/**
 * Identity of a computer the person owns: paired browsers sign in with their
 * own key, and every one of them is the same subject, `own:<machineId>`.
 * No account and no other server take part.
 *
 * A bearer lives in memory on both sides; here only its hash is kept.
 */
import { createHash, randomBytes } from "node:crypto";
import {
  IdentityProviderError,
  type GetSessionInput,
  type IdentityProviderCapabilities,
  type LoginProvider,
  type LoginStart,
  type ProductSession,
  type RevokeSessionInput
} from "@cloud-chrome/identity";
import { MACHINE_SESSION_TTL_MS } from "@cloud-chrome/contracts";
import type { PairingStore } from "./pairing-store";

/**
 * What the gateway keeps about a session has to follow renewal and removal:
 * open pictures check it, and they make no request that would refresh it.
 * Only this provider calls these.
 */
export interface PairedGatewayHooks {
  extendSession(sessionId: string, expiresAtMs: number): void;
  revokeSessions(matches: (sessionId: string) => boolean): void;
}

interface Session {
  deviceId: string;
  issuedAtMs: number;
  expiresAtMs: number;
}

export class PairedSessionProvider implements LoginProvider {
  readonly providerId = "cloudchromium-paired";
  readonly capabilities: IdentityProviderCapabilities;
  readonly subjectId: string;
  /** Keyed by the hash of the bearer. A device has at most one. */
  private readonly sessions = new Map<string, Session>();
  private gateway: PairedGatewayHooks | undefined;

  constructor(
    private readonly store: PairingStore,
    machineId: string,
    private readonly nowMs: () => number = Date.now
  ) {
    this.subjectId = "own:" + machineId;
    this.capabilities = Object.freeze({
      providerId: this.providerId,
      issuer: this.subjectId,
      supportsPkce: "unsupported",
      tokenType: "opaque",
      supportsRefreshTokens: "unsupported"
    });
  }

  bind(gateway: PairedGatewayHooks): void {
    this.gateway = gateway;
  }

  getCapabilities(): IdentityProviderCapabilities {
    return { ...this.capabilities };
  }

  beginLogin(): LoginStart {
    throw new IdentityProviderError("INVALID_ARGUMENT", "Pair with this computer");
  }

  completeLogin(): ProductSession {
    throw new IdentityProviderError("INVALID_ARGUMENT", "Pair with this computer");
  }

  getSession(input: GetSessionInput | string): ProductSession | undefined {
    const token = typeof input === "string" ? input : input.sessionId;
    const found = this.find(token);
    return found === undefined ? undefined : {
      sessionId: token,
      subjectId: this.subjectId,
      issuedAtMs: found.session.issuedAtMs,
      expiresAtMs: found.session.expiresAtMs,
      credentialType: "product-session"
    };
  }

  /** The device a bearer belongs to, while both are good. */
  deviceOf(token: string): string | undefined {
    return this.find(token)?.session.deviceId;
  }

  /**
   * A verified challenge starts a session. With the device's own current bearer
   * the same session lasts longer instead, so its open pictures and the records
   * that stop a command from running twice carry on.
   */
  createSession(input: unknown, bearer?: string): { token: string; expiresInMs: number; renewed: boolean } {
    const device = this.store.useChallenge(input);
    const current = bearer === undefined ? undefined : this.find(bearer);
    const nowMs = this.nowMs();
    const expiresAtMs = nowMs + MACHINE_SESSION_TTL_MS;
    if (current !== undefined && current.session.deviceId === device.id) {
      current.session.expiresAtMs = expiresAtMs;
      this.gateway?.extendSession(bearer!, expiresAtMs);
      return { token: bearer!, expiresInMs: MACHINE_SESSION_TTL_MS, renewed: true };
    }
    this.endSessions((session) => session.deviceId === device.id || session.expiresAtMs <= nowMs);
    const token = randomBytes(32).toString("base64url");
    this.sessions.set(digest(token), { deviceId: device.id, issuedAtMs: nowMs, expiresAtMs });
    return { token, expiresInMs: MACHINE_SESSION_TTL_MS, renewed: false };
  }

  revokeSession(input: RevokeSessionInput | string): void {
    const found = this.find(typeof input === "string" ? input : input.sessionId);
    if (found !== undefined) this.endSessions((_session, key) => key === found.key);
  }

  /** Ends the device's access at once: its bearer, its open pictures and its unused viewer tickets. */
  removeDevice(deviceId: string): { removed: boolean; persisted: boolean } {
    const result = this.store.remove(deviceId);
    this.endSessions((session) => session.deviceId === deviceId);
    return result;
  }

  private find(token: string): { key: string; session: Session } | undefined {
    if (typeof token !== "string" || token.length === 0 || token.length > 256) return undefined;
    const key = digest(token);
    const session = this.sessions.get(key);
    if (session === undefined) return undefined;
    if (session.expiresAtMs <= this.nowMs() || this.store.device(session.deviceId) === undefined) {
      this.endSessions((_session, other) => other === key);
      return undefined;
    }
    return { key, session };
  }

  private endSessions(matches: (session: Session, key: string) => boolean): void {
    const ended = new Set<string>();
    for (const [key, session] of this.sessions) {
      if (!matches(session, key)) continue;
      this.sessions.delete(key);
      ended.add(key);
    }
    if (ended.size > 0) this.gateway?.revokeSessions((sessionId) => ended.has(digest(sessionId)));
  }
}

function digest(token: string): string {
  return createHash("sha256").update(token).digest("base64url");
}
