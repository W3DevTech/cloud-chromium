import { and, count, eq, gt, isNull, lte } from "drizzle-orm";
import type { AuthDatabase } from "./db";
import { productLoginFlow } from "./schema";

/** A pending product sign-in between `login/start` and `login/complete`. */
export interface LoginFlowRecord {
  flowId: string;
  state: string;
  redirectUri: string;
  expiresAtMs: number;
  code?: { hash: string; userId: string; expiresAtMs: number };
}

/**
 * Storage for pending sign-ins. Serverless instances do not share memory, so
 * the launcher keeps flows in Postgres; one process may keep them in memory.
 */
export interface LoginFlowStore {
  /** Delete expired flows and return how many live flows remain. */
  prune(nowMs: number): Promise<number>;
  create(flow: LoginFlowRecord): Promise<void>;
  find(flowId: string, nowMs: number): Promise<LoginFlowRecord | undefined>;
  /** Attach a code to a live flow that has none. False when it is gone or already approved. */
  attachCode(flowId: string, code: NonNullable<LoginFlowRecord["code"]>, nowMs: number): Promise<boolean>;
  /** Remove a flow and return it, so that only one caller can ever consume it. */
  take(flowId: string): Promise<LoginFlowRecord | undefined>;
}

export class MemoryLoginFlowStore implements LoginFlowStore {
  private readonly flows = new Map<string, LoginFlowRecord>();

  async prune(nowMs: number): Promise<number> {
    for (const [id, flow] of this.flows) {
      if (flow.expiresAtMs <= nowMs) {
        this.flows.delete(id);
      }
    }
    return this.flows.size;
  }

  async create(flow: LoginFlowRecord): Promise<void> {
    this.flows.set(flow.flowId, structuredClone(flow));
  }

  async find(flowId: string, nowMs: number): Promise<LoginFlowRecord | undefined> {
    const flow = this.flows.get(flowId);
    return flow === undefined || flow.expiresAtMs <= nowMs ? undefined : structuredClone(flow);
  }

  async attachCode(flowId: string, code: NonNullable<LoginFlowRecord["code"]>, nowMs: number): Promise<boolean> {
    const flow = this.flows.get(flowId);
    if (flow === undefined || flow.expiresAtMs <= nowMs || flow.code !== undefined) {
      return false;
    }
    flow.code = { ...code };
    return true;
  }

  async take(flowId: string): Promise<LoginFlowRecord | undefined> {
    const flow = this.flows.get(flowId);
    this.flows.delete(flowId);
    return flow;
  }
}

export class DrizzleLoginFlowStore implements LoginFlowStore {
  constructor(private readonly db: AuthDatabase) {}

  async prune(nowMs: number): Promise<number> {
    const now = new Date(nowMs);
    await this.db.delete(productLoginFlow).where(lte(productLoginFlow.expiresAt, now));
    const rows = await this.db.select({ value: count() }).from(productLoginFlow);
    return rows[0]?.value ?? 0;
  }

  async create(flow: LoginFlowRecord): Promise<void> {
    await this.db.insert(productLoginFlow).values({
      flowId: flow.flowId,
      state: flow.state,
      redirectUri: flow.redirectUri,
      expiresAt: new Date(flow.expiresAtMs)
    });
  }

  async find(flowId: string, nowMs: number): Promise<LoginFlowRecord | undefined> {
    const rows = await this.db.select().from(productLoginFlow)
      .where(and(eq(productLoginFlow.flowId, flowId), gt(productLoginFlow.expiresAt, new Date(nowMs))))
      .limit(1);
    return rows[0] === undefined ? undefined : fromRow(rows[0]);
  }

  async attachCode(flowId: string, code: NonNullable<LoginFlowRecord["code"]>, nowMs: number): Promise<boolean> {
    const rows = await this.db.update(productLoginFlow).set({
      codeHash: code.hash,
      codeUserId: code.userId,
      codeExpiresAt: new Date(code.expiresAtMs)
    }).where(and(
      eq(productLoginFlow.flowId, flowId),
      gt(productLoginFlow.expiresAt, new Date(nowMs)),
      isNull(productLoginFlow.codeHash)
    )).returning({ flowId: productLoginFlow.flowId });
    return rows.length === 1;
  }

  async take(flowId: string): Promise<LoginFlowRecord | undefined> {
    const rows = await this.db.delete(productLoginFlow)
      .where(eq(productLoginFlow.flowId, flowId)).returning();
    return rows[0] === undefined ? undefined : fromRow(rows[0]);
  }
}

function fromRow(row: typeof productLoginFlow.$inferSelect): LoginFlowRecord {
  return {
    flowId: row.flowId,
    state: row.state,
    redirectUri: row.redirectUri,
    expiresAtMs: row.expiresAt.getTime(),
    ...(row.codeHash === null || row.codeUserId === null || row.codeExpiresAt === null ? {} : {
      code: { hash: row.codeHash, userId: row.codeUserId, expiresAtMs: row.codeExpiresAt.getTime() }
    })
  };
}
