import { and, count, eq, inArray, ne, sql } from "drizzle-orm";
import { cloudSandbox, type AuthDatabase } from "@cloud-chrome/auth";

export type SandboxStatus = "stopped" | "starting" | "running" | "error";

/** One approved account and its boat sandbox, if one was made. */
export interface SandboxRecord {
  userId: string;
  approvedAtMs: number;
  sandboxId?: string;
  workerOrigin?: string;
  status: SandboxStatus;
  generation: number;
  startRequestedAtMs?: number;
  workerStartedAtMs?: number;
  lastActiveAtMs?: number;
  lastError?: string;
}

/** Fields to change; `null` clears an optional field. */
export interface SandboxPatch {
  sandboxId?: string | null;
  workerOrigin?: string | null;
  status?: SandboxStatus;
  generation?: number;
  workerStartedAtMs?: number | null;
  lastActiveAtMs?: number | null;
  lastError?: string | null;
}

export interface SandboxRegistry {
  get(userId: string): Promise<SandboxRecord | undefined>;
  getBySandbox(sandboxId: string): Promise<SandboxRecord | undefined>;
  /** Approve an account for a cloud sandbox. Approving twice changes nothing. */
  approve(userId: string, nowMs: number): Promise<void>;
  revokeApproval(userId: string): Promise<SandboxRecord | undefined>;
  /**
   * Mark the account as starting unless `cap` other accounts are already
   * starting or running. Atomic across launcher instances.
   */
  reserveStart(userId: string, cap: number, nowMs: number): Promise<"reserved" | "busy">;
  update(userId: string, patch: SandboxPatch): Promise<void>;
  /** Records that are starting or running. */
  listActive(): Promise<SandboxRecord[]>;
}

const ACTIVE: SandboxStatus[] = ["starting", "running"];

export class MemorySandboxRegistry implements SandboxRegistry {
  private readonly records = new Map<string, SandboxRecord>();

  async get(userId: string): Promise<SandboxRecord | undefined> {
    const record = this.records.get(userId);
    return record === undefined ? undefined : { ...record };
  }

  async getBySandbox(sandboxId: string): Promise<SandboxRecord | undefined> {
    for (const record of this.records.values()) {
      if (record.sandboxId === sandboxId) {
        return { ...record };
      }
    }
    return undefined;
  }

  async approve(userId: string, nowMs: number): Promise<void> {
    if (!this.records.has(userId)) {
      this.records.set(userId, { userId, approvedAtMs: nowMs, status: "stopped", generation: 0 });
    }
  }

  async revokeApproval(userId: string): Promise<SandboxRecord | undefined> {
    const record = this.records.get(userId);
    this.records.delete(userId);
    return record;
  }

  async reserveStart(userId: string, cap: number, nowMs: number): Promise<"reserved" | "busy"> {
    const record = this.records.get(userId);
    if (record === undefined) {
      throw new Error("sandbox_not_approved");
    }
    if (ACTIVE.includes(record.status)) {
      return "reserved";
    }
    const others = [...this.records.values()].filter((other) => other.userId !== userId && ACTIVE.includes(other.status));
    if (others.length >= cap) {
      return "busy";
    }
    record.status = "starting";
    record.startRequestedAtMs = nowMs;
    record.lastActiveAtMs = nowMs;
    delete record.lastError;
    return "reserved";
  }

  async update(userId: string, patch: SandboxPatch): Promise<void> {
    const record = this.records.get(userId);
    if (record === undefined) {
      return;
    }
    for (const [key, value] of Object.entries(patch)) {
      if (value === null) {
        delete (record as unknown as Record<string, unknown>)[key];
      } else if (value !== undefined) {
        (record as unknown as Record<string, unknown>)[key] = value;
      }
    }
  }

  async listActive(): Promise<SandboxRecord[]> {
    return [...this.records.values()].filter((record) => ACTIVE.includes(record.status)).map((record) => ({ ...record }));
  }
}

export class DrizzleSandboxRegistry implements SandboxRegistry {
  constructor(private readonly db: AuthDatabase) {}

  async get(userId: string): Promise<SandboxRecord | undefined> {
    const rows = await this.db.select().from(cloudSandbox).where(eq(cloudSandbox.userId, userId)).limit(1);
    return rows[0] === undefined ? undefined : fromRow(rows[0]);
  }

  async getBySandbox(sandboxId: string): Promise<SandboxRecord | undefined> {
    const rows = await this.db.select().from(cloudSandbox).where(eq(cloudSandbox.sandboxId, sandboxId)).limit(1);
    return rows[0] === undefined ? undefined : fromRow(rows[0]);
  }

  async approve(userId: string, nowMs: number): Promise<void> {
    await this.db.insert(cloudSandbox).values({ userId, approvedAt: new Date(nowMs) }).onConflictDoNothing();
  }

  async revokeApproval(userId: string): Promise<SandboxRecord | undefined> {
    const rows = await this.db.delete(cloudSandbox).where(eq(cloudSandbox.userId, userId)).returning();
    return rows[0] === undefined ? undefined : fromRow(rows[0]);
  }

  async reserveStart(userId: string, cap: number, nowMs: number): Promise<"reserved" | "busy"> {
    return this.db.transaction(async (tx) => {
      // One lock for the whole cap, held until the transaction ends.
      await tx.execute(sql`select pg_advisory_xact_lock(hashtext('cloudchromium:sandbox-cap'))`);
      const rows = await tx.select().from(cloudSandbox).where(eq(cloudSandbox.userId, userId)).limit(1);
      const record = rows[0];
      if (record === undefined) {
        throw new Error("sandbox_not_approved");
      }
      if (ACTIVE.includes(record.status as SandboxStatus)) {
        return "reserved" as const;
      }
      const active = await tx.select({ value: count() }).from(cloudSandbox)
        .where(and(inArray(cloudSandbox.status, ACTIVE), ne(cloudSandbox.userId, userId)));
      if ((active[0]?.value ?? 0) >= cap) {
        return "busy" as const;
      }
      const now = new Date(nowMs);
      await tx.update(cloudSandbox).set({
        status: "starting", startRequestedAt: now, lastActiveAt: now, lastError: null, updatedAt: now
      }).where(eq(cloudSandbox.userId, userId));
      return "reserved" as const;
    });
  }

  async update(userId: string, patch: SandboxPatch): Promise<void> {
    const date = (value: number | null | undefined) => value === undefined ? undefined : value === null ? null : new Date(value);
    const values = {
      sandboxId: patch.sandboxId,
      workerOrigin: patch.workerOrigin,
      status: patch.status,
      generation: patch.generation,
      workerStartedAt: date(patch.workerStartedAtMs),
      lastActiveAt: date(patch.lastActiveAtMs),
      lastError: patch.lastError,
      updatedAt: new Date()
    };
    await this.db.update(cloudSandbox)
      .set(Object.fromEntries(Object.entries(values).filter(([, value]) => value !== undefined)))
      .where(eq(cloudSandbox.userId, userId));
  }

  async listActive(): Promise<SandboxRecord[]> {
    const rows = await this.db.select().from(cloudSandbox).where(inArray(cloudSandbox.status, ACTIVE));
    return rows.map(fromRow);
  }
}

function fromRow(row: typeof cloudSandbox.$inferSelect): SandboxRecord {
  const record: SandboxRecord = {
    userId: row.userId,
    approvedAtMs: row.approvedAt.getTime(),
    status: row.status as SandboxStatus,
    generation: row.generation
  };
  if (row.sandboxId !== null) record.sandboxId = row.sandboxId;
  if (row.workerOrigin !== null) record.workerOrigin = row.workerOrigin;
  if (row.startRequestedAt !== null) record.startRequestedAtMs = row.startRequestedAt.getTime();
  if (row.workerStartedAt !== null) record.workerStartedAtMs = row.workerStartedAt.getTime();
  if (row.lastActiveAt !== null) record.lastActiveAtMs = row.lastActiveAt.getTime();
  if (row.lastError !== null) record.lastError = row.lastError;
  return record;
}
