import { and, asc, eq, gt, or, sql, type SQL } from "drizzle-orm";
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

/** Per-profile state (the `sync_profile_state` table). The engine edits it in place. */
export interface SyncProfileRow {
  storeBirthday: string;
  /** Keystore keys sealed with `KeystoreSealer`. */
  keystoreKeys: string;
  /** The last version handed out; entity versions are `nextVersion` after increment. */
  nextVersion: number;
  /** Total bytes of stored specifics (the quota counter). */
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
  /** Live (not deleted) entities whose parent is `parentId`. */
  children(parentId: string): Promise<SyncEntityRow[]>;
  /** Matching entities by ascending version, at most `limit`. */
  listUpdates(queries: UpdateQuery[], limit: number): Promise<SyncEntityRow[]>;
  countUpdates(queries: UpdateQuery[]): Promise<number>;
  /** Removes every entity of the profile (CLEAR_SERVER_DATA). */
  deleteAll(): Promise<void>;
}

export interface SyncBackend {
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
        children: async (parentId) => [...working.entities.values()].filter((row) => row.parentId === parentId && !row.deleted),
        listUpdates: async (queries, limit) => [...working.entities.values()].filter((row) => matches(row, queries))
          .sort((a, b) => a.version - b.version).slice(0, limit),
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
  const { profileSyncId: _profile, ...rest } = row;
  return rest;
}

/** Postgres backend: one transaction per request, serialised per profile by a row lock. */
export class DrizzleSyncBackend implements SyncBackend {
  constructor(private readonly db: AuthDatabase) {}

  async transaction<T>(
    profileSyncId: string,
    init: () => Promise<Pick<SyncProfileRow, "storeBirthday" | "keystoreKeys">>,
    fn: (tx: SyncTransaction) => Promise<T>
  ): Promise<T> {
    return this.db.transaction(async (db: Transaction) => {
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
            set: { ...row, idString: undefined }
          });
        },
        children: async (parentId) => (await db.select().from(syncEntity)
          .where(and(mine, eq(syncEntity.parentId, parentId), eq(syncEntity.deleted, false)))).map(fromDatabase),
        listUpdates: async (queries, limit) => queries.length === 0 ? [] : (await db.select().from(syncEntity)
          .where(where(queries)).orderBy(asc(syncEntity.version)).limit(limit)).map(fromDatabase),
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
