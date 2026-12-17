import { count, eq, gte } from "drizzle-orm";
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
}

export interface InstallRegistry {
  /** Registers a new install, unless `dailyCap` installs registered in the last 24 hours. */
  register(nowMs: number, dailyCap: number): Promise<InstallRegistration | "cap_reached">;
  /** The install a token belongs to, or undefined. Records that the install was seen. */
  resolve(token: string, nowMs: number): Promise<ResolvedInstall | undefined>;
  exists(installId: string): Promise<boolean>;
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
  private readonly installs = new Map<string, { tokenHash: string; createdAtMs: number; lastSeenAtMs?: number }>();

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
        return { installId, createdAtMs: install.createdAtMs };
      }
    }
    return undefined;
  }

  async exists(installId: string): Promise<boolean> {
    return this.installs.has(installId);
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
      .returning({ installId: cloudInstall.installId, createdAt: cloudInstall.createdAt });
    const row = rows[0];
    return row === undefined ? undefined : { installId: row.installId, createdAtMs: row.createdAt.getTime() };
  }

  async exists(installId: string): Promise<boolean> {
    const rows = await this.db.select({ installId: cloudInstall.installId }).from(cloudInstall)
      .where(eq(cloudInstall.installId, installId)).limit(1);
    return rows.length > 0;
  }
}
