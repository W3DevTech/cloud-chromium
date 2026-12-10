import { eq } from "drizzle-orm";
import type { AuthDatabase } from "./db";
import { productSession } from "./schema";

export interface ProductSessionRecord {
  tokenHash: string;
  userId: string;
  subjectId: string;
  issuedAtMs: number;
  expiresAtMs: number;
  revokedAtMs?: number;
}

/** Durable storage for product bearer sessions, keyed by a token digest. */
export interface ProductSessionStore {
  create(record: ProductSessionRecord): Promise<void>;
  find(tokenHash: string): Promise<ProductSessionRecord | undefined>;
  revoke(tokenHash: string, atMs: number): Promise<void>;
}

export class DrizzleProductSessionStore implements ProductSessionStore {
  constructor(private readonly db: AuthDatabase) {}

  async create(record: ProductSessionRecord): Promise<void> {
    await this.db.insert(productSession).values({
      tokenHash: record.tokenHash,
      userId: record.userId,
      subjectId: record.subjectId,
      issuedAt: new Date(record.issuedAtMs),
      expiresAt: new Date(record.expiresAtMs)
    });
  }

  async find(tokenHash: string): Promise<ProductSessionRecord | undefined> {
    const rows = await this.db.select().from(productSession)
      .where(eq(productSession.tokenHash, tokenHash)).limit(1);
    const row = rows[0];
    if (row === undefined) {
      return undefined;
    }
    return {
      tokenHash: row.tokenHash,
      userId: row.userId,
      subjectId: row.subjectId,
      issuedAtMs: row.issuedAt.getTime(),
      expiresAtMs: row.expiresAt.getTime(),
      ...(row.revokedAt === null ? {} : { revokedAtMs: row.revokedAt.getTime() })
    };
  }

  async revoke(tokenHash: string, atMs: number): Promise<void> {
    await this.db.update(productSession).set({ revokedAt: new Date(atMs) })
      .where(eq(productSession.tokenHash, tokenHash));
  }
}

/** Process-local store for tests and fixtures. */
export class MemoryProductSessionStore implements ProductSessionStore {
  private readonly records = new Map<string, ProductSessionRecord>();

  async create(record: ProductSessionRecord): Promise<void> {
    if (this.records.has(record.tokenHash)) {
      throw new Error("product_session_exists");
    }
    this.records.set(record.tokenHash, { ...record });
  }

  async find(tokenHash: string): Promise<ProductSessionRecord | undefined> {
    const record = this.records.get(tokenHash);
    return record === undefined ? undefined : { ...record };
  }

  async revoke(tokenHash: string, atMs: number): Promise<void> {
    const record = this.records.get(tokenHash);
    if (record !== undefined && record.revokedAtMs === undefined) {
      record.revokedAtMs = atMs;
    }
  }
}
