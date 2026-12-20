import { and, asc, eq, gt, inArray, or, sql, type SQL } from "drizzle-orm";
import { syncEntity, syncProfileState, type AuthDatabase } from "@cloud-chrome/auth";

/** One stored Chromium sync entity (see the `sync_entity` table). */
export interface SyncEntityRow {
  idString: string;
  dataType: number;
  parentId: string | null;
  version: number;
  ctime: number;
  mtime: number;
  name: string;
  clientTagHash: string | null;
  serverDefinedUniqueTag: string | null;
  originatorCacheGuid: string | null;
  originatorClientItemId: string | null;
  folder: boolean;
  deleted: boolean;
  uniquePosition: Uint8Array | null;
  specifics: Uint8Array;
}

/** Fixed per-row overhead counted against the quota (index entries, tuple headers, tags). */
export const SYNC_ROW_OVERHEAD_BYTES = 256;

const utf8 = (value: string | null): number => value === null ? 0 : Buffer.byteLength(value);

/**
 * What a row costs: every stored column plus a fixed overhead. The quota, the
 * byte counter and the size of a download all use this one measure.
 */
export function rowBytes(row: SyncEntityRow): number {
  return row.specifics.length + (row.uniquePosition?.length ?? 0) + utf8(row.name) + utf8(row.idString) + utf8(row.parentId) +
    utf8(row.clientTagHash) + utf8(row.serverDefinedUniqueTag) + utf8(row.originatorCacheGuid) + utf8(row.originatorClientItemId) +
    SYNC_ROW_OVERHEAD_BYTES;
}

/** The same measure as `rowBytes`, computed by Postgres. */
const rowBytesSql = sql<number>`(octet_length(${syncEntity.specifics}) + coalesce(octet_length(${syncEntity.uniquePosition}), 0) +
  octet_length(${syncEntity.name}) + octet_length(${syncEntity.idString}) + coalesce(octet_length(${syncEntity.parentId}), 0) +
  coalesce(octet_length(${syncEntity.clientTagHash}), 0) + coalesce(octet_length(${syncEntity.serverDefinedUniqueTag}), 0) +
  coalesce(octet_length(${syncEntity.originatorCacheGuid}), 0) + coalesce(octet_length(${syncEntity.originatorClientItemId}), 0) +
  ${SYNC_ROW_OVERHEAD_BYTES})::bigint`;

/** Longest a sync request may hold its transaction (and so the connection) open. */
export const SYNC_STATEMENT_TIMEOUT_MS = 10_000;

/** Per-profile state (the `sync_profile_state` table). The engine edits it in place. */
export interface SyncProfileRow {
  storeBirthday: string;
  /** Keystore keys sealed with `KeystoreSealer`. */
  keystoreKeys: string;
  /** The last version handed out; entity versions are `nextVersion` after increment. */
  nextVersion: number;
  /** Total `rowBytes` of stored entities (the quota counter). */
  bytesUsed: number;
}

export interface UpdateQuery {
  dataType: number;
  /** Entities with a version greater than this. */
  afterVersion: number;
  includeTombstones: boolean;
}

/** All reads and writes of one request. Changes commit together, or not at all. */
export interface SyncTransaction {
  readonly profile: SyncProfileRow;
  get(idString: string): Promise<SyncEntityRow | undefined>;
  getByClientTag(dataType: number, clientTagHash: string): Promise<SyncEntityRow | undefined>;
  /** Inserts or replaces the entity with this id. */
  put(row: SyncEntityRow): Promise<void>;
  /** `put` for many rows at once. */
  putMany(rows: SyncEntityRow[]): Promise<void>;
  /** Number of entities of the profile, tombstones included. */
  countEntities(): Promise<number>;
  /** Live (not deleted) entities whose parent is `parentId`. */
  children(parentId: string): Promise<SyncEntityRow[]>;
  /**
   * Matching entities by ascending version: at most `limit` of them, and, after
   * the first, only while their `rowBytes` together stay within `maxBytes`. The
   * limits apply in the database, so a large profile is never loaded whole.
   * `more` says that matching entities remain beyond the rows returned.
   */
  listUpdates(queries: UpdateQuery[], limit: number, maxBytes: number): Promise<{ rows: SyncEntityRow[]; more: boolean }>;
  countUpdates(queries: UpdateQuery[]): Promise<number>;
  /** Removes every entity of the profile (CLEAR_SERVER_DATA). */
  deleteAll(): Promise<void>;
}

export interface SyncBackend {
  /**
   * Removes everything the server holds for the profile: its entities, its
   * keystore keys and its state. Waits for a request of the profile that is
   * running (they are serial), so nothing half written is left. Returns
   * whether the profile had any state. A later request starts the profile
   * over, which is why the caller first stops the account from claiming it.
   */
  deleteProfile(profileSyncId: string): Promise<boolean>;
  /**
   * Runs `fn` with the profile locked, so requests for one profile are serial.
   * `init` supplies the first state when the profile has none yet.
   */
  transaction<T>(
    profileSyncId: string,
    init: () => Promise<Pick<SyncProfileRow, "storeBirthday" | "keystoreKeys">>,
    fn: (tx: SyncTransaction) => Promise<T>
  ): Promise<T>;
}

function matches(row: SyncEntityRow, queries: UpdateQuery[]): boolean {
  return queries.some((q) => row.dataType === q.dataType && row.version > q.afterVersion && (q.includeTombstones || !row.deleted));
}

/** Test and development backend. Requests of one profile run one at a time, and a failed request leaves no trace. */
export class MemorySyncBackend implements SyncBackend {
  private readonly profiles = new Map<string, { profile: SyncProfileRow; entities: Map<string, SyncEntityRow> }>();
  private readonly tails = new Map<string, Promise<unknown>>();

  /** Entities of a profile, for tests. */
  entities(profileSyncId: string): SyncEntityRow[] {
    return [...(this.profiles.get(profileSyncId)?.entities.values() ?? [])];
  }

  profileState(profileSyncId: string): SyncProfileRow | undefined {
    return this.profiles.get(profileSyncId)?.profile;
  }

  async deleteProfile(profileSyncId: string): Promise<boolean> {
    const previous = this.tails.get(profileSyncId) ?? Promise.resolve();
    const run = previous.catch(() => undefined).then(() => this.profiles.delete(profileSyncId));
    this.tails.set(profileSyncId, run);
    return run;
  }

  async transaction<T>(
    profileSyncId: string,
    init: () => Promise<Pick<SyncProfileRow, "storeBirthday" | "keystoreKeys">>,
    fn: (tx: SyncTransaction) => Promise<T>
  ): Promise<T> {
    const previous = this.tails.get(profileSyncId) ?? Promise.resolve();
    const run = previous.catch(() => undefined).then(async () => {
      let stored = this.profiles.get(profileSyncId);
      if (stored === undefined) {
        stored = { profile: { ...(await init()), nextVersion: 0, bytesUsed: 0 }, entities: new Map() };
      }
      const working = { profile: { ...stored.profile }, entities: new Map([...stored.entities].map(([id, row]) => [id, { ...row }])) };
      const tx: SyncTransaction = {
        profile: working.profile,
        get: async (id) => working.entities.get(id),
        getByClientTag: async (dataType, hash) =>
          [...working.entities.values()].find((row) => row.dataType === dataType && row.clientTagHash === hash),
        put: async (row) => {
          const clash = row.clientTagHash === null ? undefined : [...working.entities.values()].find((other) =>
            other.idString !== row.idString && other.dataType === row.dataType && other.clientTagHash === row.clientTagHash);
          if (clash !== undefined) {
            throw new Error("sync_entity_client_tag_not_unique");
          }
          working.entities.set(row.idString, { ...row });
        },
        putMany: async (rows) => { for (const row of rows) await tx.put(row); },
        countEntities: async () => working.entities.size,
        children: async (parentId) => [...working.entities.values()].filter((row) => row.parentId === parentId && !row.deleted),
        listUpdates: async (queries, limit, maxBytes) => {
          const all = [...working.entities.values()].filter((row) => matches(row, queries)).sort((a, b) => a.version - b.version);
          const rows: SyncEntityRow[] = [];
          let size = 0;
          for (const row of all) {
            if (rows.length >= limit || (rows.length > 0 && size + rowBytes(row) > maxBytes)) break;
            rows.push(row);
            size += rowBytes(row);
          }
          return { rows, more: rows.length < all.length };
        },
        countUpdates: async (queries) => [...working.entities.values()].filter((row) => matches(row, queries)).length,
        deleteAll: async () => { working.entities.clear(); }
      };
      const result = await fn(tx);
      this.profiles.set(profileSyncId, working);
      return result;
    });
    this.tails.set(profileSyncId, run);
    return run;
  }
}

type Transaction = Parameters<Parameters<AuthDatabase["transaction"]>[0]>[0];

function fromDatabase(row: typeof syncEntity.$inferSelect): SyncEntityRow {
  const { profileSyncId: _profile, storedAt: _stored, ...rest } = row;
  return rest;
}

/** Postgres backend: one transaction per request, serialised per profile by a row lock. */
export class DrizzleSyncBackend implements SyncBackend {
  constructor(private readonly db: AuthDatabase) {}

  async deleteProfile(profileSyncId: string): Promise<boolean> {
    return this.db.transaction(async (db: Transaction) => {
      await db.execute(sql`select set_config('lock_timeout', ${String(SYNC_STATEMENT_TIMEOUT_MS)}, true)`);
      // The same row lock a sync request takes first, so a running request finishes before the data goes. The
      // entities go with the row (the foreign key cascades).
      await db.select().from(syncProfileState).where(eq(syncProfileState.profileSyncId, profileSyncId)).for("update");
      const gone = await db.delete(syncProfileState).where(eq(syncProfileState.profileSyncId, profileSyncId))
        .returning({ id: syncProfileState.profileSyncId });
      return gone.length > 0;
    });
  }

  async transaction<T>(
    profileSyncId: string,
    init: () => Promise<Pick<SyncProfileRow, "storeBirthday" | "keystoreKeys">>,
    fn: (tx: SyncTransaction) => Promise<T>
  ): Promise<T> {
    return this.db.transaction(async (db: Transaction) => {
      // Bounds every statement of the request, so one runaway request cannot hold the connection.
      await db.execute(sql`select set_config('statement_timeout', ${String(SYNC_STATEMENT_TIMEOUT_MS)}, true), set_config('lock_timeout', ${String(SYNC_STATEMENT_TIMEOUT_MS)}, true)`);
      const lock = () => db.select().from(syncProfileState).where(eq(syncProfileState.profileSyncId, profileSyncId)).for("update");
      let [state] = await lock();
      if (state === undefined) {
        const first = await init();
        await db.insert(syncProfileState).values({ profileSyncId, ...first }).onConflictDoNothing();
        [state] = await lock();
      }
      if (state === undefined) {
        throw new Error("sync_profile_state_missing");
      }
      const profile: SyncProfileRow = {
        storeBirthday: state.storeBirthday, keystoreKeys: state.keystoreKeys,
        nextVersion: state.nextVersion, bytesUsed: state.bytesUsed
      };
      const mine = eq(syncEntity.profileSyncId, profileSyncId);
      const where = (queries: UpdateQuery[]): SQL => and(mine, or(...queries.map((q) => and(
        eq(syncEntity.dataType, q.dataType), gt(syncEntity.version, q.afterVersion),
        q.includeTombstones ? undefined : eq(syncEntity.deleted, false)
      ))))!;
      const tx: SyncTransaction = {
        profile,
        get: async (id) => {
          const [row] = await db.select().from(syncEntity).where(and(mine, eq(syncEntity.idString, id)));
          return row === undefined ? undefined : fromDatabase(row);
        },
        getByClientTag: async (dataType, hash) => {
          const [row] = await db.select().from(syncEntity)
            .where(and(mine, eq(syncEntity.dataType, dataType), eq(syncEntity.clientTagHash, hash)));
          return row === undefined ? undefined : fromDatabase(row);
        },
        put: async (row) => {
          await db.insert(syncEntity).values({ profileSyncId, ...row }).onConflictDoUpdate({
            target: [syncEntity.profileSyncId, syncEntity.idString],
            set: { ...row, idString: undefined, storedAt: new Date() }
          });
        },
        putMany: async (rows) => {
          for (let start = 0; start < rows.length; start += 500) {
            await db.insert(syncEntity).values(rows.slice(start, start + 500).map((row) => ({ profileSyncId, ...row }))).onConflictDoUpdate({
              target: [syncEntity.profileSyncId, syncEntity.idString],
              set: {
                dataType: sql`excluded.data_type`, parentId: sql`excluded.parent_id`, version: sql`excluded.version`,
                ctime: sql`excluded.ctime`, mtime: sql`excluded.mtime`, name: sql`excluded.name`,
                clientTagHash: sql`excluded.client_tag_hash`, serverDefinedUniqueTag: sql`excluded.server_defined_unique_tag`,
                originatorCacheGuid: sql`excluded.originator_cache_guid`, originatorClientItemId: sql`excluded.originator_client_item_id`,
                folder: sql`excluded.folder`, deleted: sql`excluded.deleted`, uniquePosition: sql`excluded.unique_position`,
                specifics: sql`excluded.specifics`, storedAt: new Date()
              }
            });
          }
        },
        countEntities: async () => {
          const [result] = await db.select({ count: sql<number>`count(*)::int` }).from(syncEntity).where(mine);
          return result?.count ?? 0;
        },
        children: async (parentId) => (await db.select().from(syncEntity)
          .where(and(mine, eq(syncEntity.parentId, parentId), eq(syncEntity.deleted, false)))).map(fromDatabase),
        listUpdates: async (queries, limit, maxBytes) => {
          if (queries.length === 0) return { rows: [], more: false };
          // Sizes first (a few small columns), then only the rows that fit the byte limit.
          const sizes = await db.select({ idString: syncEntity.idString, size: rowBytesSql }).from(syncEntity)
            .where(where(queries)).orderBy(asc(syncEntity.version)).limit(limit + 1);
          const fit: string[] = [];
          let total = 0;
          for (const entry of sizes.slice(0, limit)) {
            const size = Number(entry.size);
            if (fit.length > 0 && total + size > maxBytes) break;
            fit.push(entry.idString);
            total += size;
          }
          if (fit.length === 0) return { rows: [], more: false };
          const rows = await db.select().from(syncEntity).where(and(mine, inArray(syncEntity.idString, fit))).orderBy(asc(syncEntity.version));
          return { rows: rows.map(fromDatabase), more: sizes.length > fit.length };
        },
        countUpdates: async (queries) => {
          if (queries.length === 0) return 0;
          const [result] = await db.select({ count: sql<number>`count(*)::int` }).from(syncEntity).where(where(queries));
          return result?.count ?? 0;
        },
        deleteAll: async () => { await db.delete(syncEntity).where(mine); }
      };
      const result = await fn(tx);
      await db.update(syncProfileState).set({
        storeBirthday: profile.storeBirthday, keystoreKeys: profile.keystoreKeys,
        nextVersion: profile.nextVersion, bytesUsed: profile.bytesUsed, updatedAt: new Date()
      }).where(eq(syncProfileState.profileSyncId, profileSyncId));
      return result;
    });
  }
}
