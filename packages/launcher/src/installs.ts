import { and, count, eq, gte, isNotNull, isNull } from "drizzle-orm";
import { cloudInstall, type AuthDatabase } from "@cloud-chrome/auth";

/**
 * Installations of the browser that turned on Cloud browsing (decision D6).
 * Each gets an id and a token. The token is shown once, to the browser that
 * registered; only its SHA-256 is stored.
 */
export interface InstallRegistration {
  installId: string;
  installToken: string;
}

export interface ResolvedInstall {
  installId: string;
  /** When the install registered; the start of its token's life. */
  createdAtMs: number;
  /** The account the install is linked to, when it is. */
  userId?: string;
}

/** `conflict`: the install already belongs to another account. */
export type LinkResult = "linked" | "unchanged" | "conflict" | "unknown";

export interface InstallRegistry {
  /** Registers a new install, unless `dailyCap` installs registered in the last 24 hours. */
  register(nowMs: number, dailyCap: number): Promise<InstallRegistration | "cap_reached">;
  /** The install a token belongs to, or undefined. Records that the install was seen. */
  resolve(token: string, nowMs: number): Promise<ResolvedInstall | undefined>;
  exists(installId: string): Promise<boolean>;
  /** The account an install is linked to, or undefined when unlinked or unknown. */
  linkedUser(installId: string): Promise<string | undefined>;
  /** Links an install to an account. Linking to the same account again changes nothing. */
  link(installId: string, userId: string, nowMs: number): Promise<LinkResult>;
  /**
   * Unlinks an install; with `onlyUserId`, only when it is linked to that
   * account. Returns the account it was linked to, or undefined if it was not.
   */
  unlink(installId: string, onlyUserId?: string): Promise<string | undefined>;
}

/** The sandbox registry key of an install. User ids never contain a colon. */
export function installKey(installId: string): string {
  return "install:" + installId;
}

export const INSTALL_TOKEN_PATTERN = /^cci_[A-Za-z0-9_-]{43}$/;
const DAY_MS = 24 * 3600_000;

export function newInstallRegistration(): InstallRegistration {
  const bytes = crypto.getRandomValues(new Uint8Array(32));
  return {
    installId: crypto.randomUUID(),
    installToken: "cci_" + Buffer.from(bytes).toString("base64url")
  };
}

export async function hashInstallToken(token: string): Promise<string> {
  const digest = await crypto.subtle.digest("SHA-256", new TextEncoder().encode(token));
  return Buffer.from(digest).toString("hex");
}

export class MemoryInstallRegistry implements InstallRegistry {
  private readonly installs = new Map<string, { tokenHash: string; createdAtMs: number; lastSeenAtMs?: number; userId?: string; linkedAtMs?: number }>();

  async register(nowMs: number, dailyCap: number): Promise<InstallRegistration | "cap_reached"> {
    const recent = [...this.installs.values()].filter((install) => install.createdAtMs >= nowMs - DAY_MS).length;
    if (recent >= dailyCap) {
      return "cap_reached";
    }
    const registration = newInstallRegistration();
    this.installs.set(registration.installId, {
      tokenHash: await hashInstallToken(registration.installToken), createdAtMs: nowMs
    });
    return registration;
  }

  async resolve(token: string, nowMs: number): Promise<ResolvedInstall | undefined> {
    if (!INSTALL_TOKEN_PATTERN.test(token)) {
      return undefined;
    }
    const tokenHash = await hashInstallToken(token);
    for (const [installId, install] of this.installs) {
      if (install.tokenHash === tokenHash) {
        install.lastSeenAtMs = nowMs;
        return install.userId === undefined
          ? { installId, createdAtMs: install.createdAtMs }
          : { installId, createdAtMs: install.createdAtMs, userId: install.userId };
      }
    }
    return undefined;
  }

  async exists(installId: string): Promise<boolean> {
    return this.installs.has(installId);
  }

  async linkedUser(installId: string): Promise<string | undefined> {
    return this.installs.get(installId)?.userId;
  }

  async link(installId: string, userId: string, nowMs: number): Promise<LinkResult> {
    const install = this.installs.get(installId);
    if (install === undefined) return "unknown";
    if (install.userId === userId) return "unchanged";
    if (install.userId !== undefined) return "conflict";
    install.userId = userId;
    install.linkedAtMs = nowMs;
    return "linked";
  }

  async unlink(installId: string, onlyUserId?: string): Promise<string | undefined> {
    const install = this.installs.get(installId);
    const previous = install?.userId;
    if (install === undefined || previous === undefined || (onlyUserId !== undefined && previous !== onlyUserId)) {
      return undefined;
    }
    delete install.userId;
    delete install.linkedAtMs;
    return previous;
  }
}

export class DrizzleInstallRegistry implements InstallRegistry {
  constructor(private readonly db: AuthDatabase) {}

  async register(nowMs: number, dailyCap: number): Promise<InstallRegistration | "cap_reached"> {
    const recent = await this.db.select({ value: count() }).from(cloudInstall)
      .where(gte(cloudInstall.createdAt, new Date(nowMs - DAY_MS)));
    if ((recent[0]?.value ?? 0) >= dailyCap) {
      return "cap_reached";
    }
    const registration = newInstallRegistration();
    await this.db.insert(cloudInstall).values({
      installId: registration.installId,
      tokenHash: await hashInstallToken(registration.installToken),
      createdAt: new Date(nowMs)
    });
    return registration;
  }

  async resolve(token: string, nowMs: number): Promise<ResolvedInstall | undefined> {
    if (!INSTALL_TOKEN_PATTERN.test(token)) {
      return undefined;
    }
    const rows = await this.db.update(cloudInstall)
      .set({ lastSeenAt: new Date(nowMs) })
      .where(eq(cloudInstall.tokenHash, await hashInstallToken(token)))
      .returning({ installId: cloudInstall.installId, createdAt: cloudInstall.createdAt, userId: cloudInstall.userId });
    const row = rows[0];
    if (row === undefined) return undefined;
    return row.userId === null
      ? { installId: row.installId, createdAtMs: row.createdAt.getTime() }
      : { installId: row.installId, createdAtMs: row.createdAt.getTime(), userId: row.userId };
  }

  async link(installId: string, userId: string, nowMs: number): Promise<LinkResult> {
    // One conditional update, so two accounts racing for one install cannot both win.
    const changed = await this.db.update(cloudInstall)
      .set({ userId, linkedAt: new Date(nowMs) })
      .where(and(eq(cloudInstall.installId, installId), isNull(cloudInstall.userId)))
      .returning({ installId: cloudInstall.installId });
    if (changed.length > 0) return "linked";
    const rows = await this.db.select({ userId: cloudInstall.userId }).from(cloudInstall)
      .where(eq(cloudInstall.installId, installId)).limit(1);
    if (rows[0] === undefined) return "unknown";
    return rows[0].userId === userId ? "unchanged" : "conflict";
  }

  async unlink(installId: string, onlyUserId?: string): Promise<string | undefined> {
    const owner = onlyUserId === undefined ? isNotNull(cloudInstall.userId) : eq(cloudInstall.userId, onlyUserId);
    // Read the account first, then clear only if it is still that account.
    const before = await this.db.select({ userId: cloudInstall.userId }).from(cloudInstall)
      .where(and(eq(cloudInstall.installId, installId), owner)).limit(1);
    const previous = before[0]?.userId;
    if (previous === undefined || previous === null) return undefined;
    const changed = await this.db.update(cloudInstall).set({ userId: null, linkedAt: null })
      .where(and(eq(cloudInstall.installId, installId), eq(cloudInstall.userId, previous)))
      .returning({ installId: cloudInstall.installId });
    return changed.length > 0 ? previous : undefined;
  }

  async linkedUser(installId: string): Promise<string | undefined> {
    const rows = await this.db.select({ userId: cloudInstall.userId }).from(cloudInstall)
      .where(eq(cloudInstall.installId, installId)).limit(1);
    return rows[0]?.userId ?? undefined;
  }

  async exists(installId: string): Promise<boolean> {
    const rows = await this.db.select({ installId: cloudInstall.installId }).from(cloudInstall)
      .where(eq(cloudInstall.installId, installId)).limit(1);
    return rows.length > 0;
  }
}
