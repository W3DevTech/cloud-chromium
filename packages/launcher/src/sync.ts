import { and, eq, gte, inArray, lt, ne, notExists, notInArray, or, sql } from "drizzle-orm";
import { accountProfile, cloudInstall, deviceSpaceSnapshot, syncEntity, syncProfileState, type AuthDatabase } from "@cloud-chrome/auth";
import { rowBytes } from "./sync-backend";
import { SYNC_HISTORY_RETENTION_DAYS } from "./sync-engine";
import { syncProtocol } from "./sync-proto";

/** Limits on what one install may upload (design section D). */
export const SYNC_MAX_SPACES = 64;
export const SYNC_MAX_TABS_PER_SPACE = 200;
export const SYNC_MAX_PAYLOAD_BYTES = 256 * 1024;
/** Snapshots of installs not seen for this long are dropped by the reaper. */
export const SYNC_SNAPSHOT_TTL_MS = 30 * 24 * 3600_000;
/** Most profiles one account may hold, tombstones included. Both `PUT /api/sync/profiles` and a first sync request count. */
export const SYNC_MAX_PROFILES = 100;
/** Chromium has 56 default avatar icons (indexes 0 to 55); anything else crashes icon lookups. */
export const SYNC_MAX_AVATAR_INDEX = 55;

export interface SyncedTab {
  title: string;
  url: string;
  active: boolean;
}

export interface SyncedSpace {
  spaceId: string;
  name: string;
  tabs: SyncedTab[];
}

export interface DeviceSnapshot {
  installId: string;
  deviceName: string;
  updatedAtMs: number;
  spaces: SyncedSpace[];
}

export interface SyncedProfile {
  profileSyncId: string;
  name: string;
  avatarIndex: number;
  updatedAtMs: number;
  /** The person deleted the profile from the account: its sync data goes. */
  deleted: boolean;
  /** Not listed in "Profiles on your account"; its sync data stays and keeps syncing. */
  hidden: boolean;
}

export interface ProfileUpsert {
  profileSyncId: string;
  name: string;
  avatarIndex: number;
  deleted: boolean;
  hidden?: boolean;
}

export interface SyncStore {
  putSnapshot(userId: string, installId: string, deviceName: string, spaces: SyncedSpace[], nowMs: number): Promise<void>;
  /** The account's snapshots, except the one for `exceptInstallId`. */
  listSnapshots(userId: string, exceptInstallId?: string): Promise<DeviceSnapshot[]>;
  /** Removes one install's snapshot from an account, as when the install unlinks. */
  deleteSnapshot(userId: string, installId: string): Promise<void>;
  /**
   * Drops snapshots of installs not seen since `cutoffMs`, snapshots of installs
   * no longer linked to their account, and profile tombstones older than the
   * cutoff, and Chromium sync data of profiles with no row on any account (a
   * profile deleted by an upload keeps its data until its tombstone is that old; one deleted with
   * `DELETE /api/sync/profiles/<id>` has none left) and history
   * entities past their retention. Returns how many snapshots went.
   */
  reap(cutoffMs: number): Promise<number>;
  listProfiles(userId: string): Promise<SyncedProfile[]>;
  /**
   * The first sync request of a new profile arrives before (or without) its
   * `PUT /api/sync/profiles`: an ID nobody has registered is registered to
   * this account, under a placeholder name that the browser's next profile
   * upload replaces. An ID another account owns is `taken`; one the account
   * deleted stays `deleted`.
   */
  claimProfile(userId: string, profileSyncId: string, nowMs: number): Promise<"owned" | "claimed" | "taken" | "deleted" | "limit">;
  /**
   * Throws SyncProfileTakenError, storing nothing, if any ID belongs to another
   * account, and SyncProfileLimitError if the account would pass SYNC_MAX_PROFILES.
   */
  upsertProfiles(userId: string, profiles: ProfileUpsert[], nowMs: number): Promise<void>;
  /**
   * Ends a profile of the account now: its row becomes a tombstone (`deleted`, not
   * hidden, with a neutral name and picture, so nothing about it is kept) and no
   * upload can undelete it. `deleted` also when it already was; `not_found` when
   * the account has no such profile, whoever else might own the ID. The profile's
   * Chromium sync data is removed by the caller (SyncProtocolServer.deleteProfileData);
   * this is only the part that stops the account from using the ID.
   */
  deleteProfile(userId: string, profileSyncId: string, nowMs: number): Promise<"deleted" | "not_found">;
}

/** What a deleted profile is called on the account; its own name and picture are not kept. */
export const DELETED_PROFILE_NAME = "Deleted profile";

export class SyncValidationError extends Error {}

/** A profile ID that another account already owns; its sync data is not ours to read or write. */
export class SyncProfileTakenError extends Error {
  constructor() {
    super("profile_sync_id_taken");
    this.name = "SyncProfileTakenError";
  }
}

/** The account already has `SYNC_MAX_PROFILES` profiles (tombstones included). */
export class SyncProfileLimitError extends Error {
  constructor() {
    super("profile_limit_reached");
    this.name = "SyncProfileLimitError";
  }
}

const URL_MAX = 4096;
const TITLE_MAX = 1024;
const NAME_MAX = 200;
const UUID = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/i;

function record(value: unknown, what: string): Record<string, unknown> {
  if (typeof value !== "object" || value === null || Array.isArray(value)) {
    throw new SyncValidationError(what + " must be an object");
  }
  return value as Record<string, unknown>;
}

function text(value: unknown, what: string, max: number, allowEmpty = false): string {
  if (typeof value !== "string" || (!allowEmpty && value.trim() === "") || value.length > max) {
    throw new SyncValidationError(what + " is invalid");
  }
  return value;
}

/** Only http and https; the fragment is dropped, as it never reaches a server. */
export function cleanSyncUrl(value: unknown): string {
  const raw = text(value, "url", URL_MAX);
  let url: URL;
  try {
    url = new URL(raw);
  } catch {
    throw new SyncValidationError("url is invalid");
  }
  if (url.protocol !== "http:" && url.protocol !== "https:") {
    throw new SyncValidationError("only http and https urls can sync");
  }
  url.hash = "";
  return url.href;
}

export function parseSyncedSpaces(value: unknown): SyncedSpace[] {
  if (!Array.isArray(value)) {
    throw new SyncValidationError("spaces must be an array");
  }
  if (value.length > SYNC_MAX_SPACES) {
    throw new SyncValidationError("at most " + SYNC_MAX_SPACES + " spaces");
  }
  const seen = new Set<string>();
  return value.map((entry) => {
    const space = record(entry, "space");
    const spaceId = text(space.spaceId, "spaceId", 128);
    if (seen.has(spaceId)) {
      throw new SyncValidationError("duplicate spaceId");
    }
    seen.add(spaceId);
    if (!Array.isArray(space.tabs)) {
      throw new SyncValidationError("tabs must be an array");
    }
    if (space.tabs.length > SYNC_MAX_TABS_PER_SPACE) {
      throw new SyncValidationError("at most " + SYNC_MAX_TABS_PER_SPACE + " tabs per space");
    }
    return {
      spaceId,
      name: text(space.name, "name", NAME_MAX, true),
      tabs: space.tabs.map((tabEntry) => {
        const tab = record(tabEntry, "tab");
        if (typeof tab.active !== "boolean") {
          throw new SyncValidationError("active must be a boolean");
        }
        return { title: text(tab.title, "title", TITLE_MAX, true), url: cleanSyncUrl(tab.url), active: tab.active };
      })
    };
  });
}

export function parseProfileUpserts(value: unknown): ProfileUpsert[] {
  if (!Array.isArray(value)) {
    throw new SyncValidationError("profiles must be an array");
  }
  if (value.length > SYNC_MAX_PROFILES) {
    throw new SyncValidationError("at most " + SYNC_MAX_PROFILES + " profiles");
  }
  const seen = new Set<string>();
  return value.map((entry) => {
    const profile = record(entry, "profile");
    const id = text(profile.profileSyncId, "profileSyncId", 36);
    if (!UUID.test(id)) {
      throw new SyncValidationError("profileSyncId must be a uuid");
    }
    const profileSyncId = id.toLowerCase();
    if (seen.has(profileSyncId)) {
      throw new SyncValidationError("duplicate profileSyncId");
    }
    seen.add(profileSyncId);
    const avatarIndex = profile.avatarIndex;
    if (typeof avatarIndex !== "number" || !Number.isInteger(avatarIndex) || avatarIndex < 0 || avatarIndex > SYNC_MAX_AVATAR_INDEX) {
      throw new SyncValidationError("avatarIndex is invalid");
    }
    const deleted = profile.deleted ?? false;
    if (typeof deleted !== "boolean") {
      throw new SyncValidationError("deleted must be a boolean");
    }
    const hidden = profile.hidden ?? false;
    if (typeof hidden !== "boolean") {
      throw new SyncValidationError("hidden must be a boolean");
    }
    return { profileSyncId, name: text(profile.name, "name", NAME_MAX), avatarIndex, deleted, hidden };
  });
}

export class MemorySyncStore implements SyncStore {
  private readonly snapshots = new Map<string, DeviceSnapshot & { userId: string }>();
  private readonly profiles = new Map<string, SyncedProfile & { userId: string }>();

  async putSnapshot(userId: string, installId: string, deviceName: string, spaces: SyncedSpace[], nowMs: number): Promise<void> {
    this.snapshots.set(userId + "\0" + installId, { userId, installId, deviceName, spaces, updatedAtMs: nowMs });
  }

  async deleteSnapshot(userId: string, installId: string): Promise<void> {
    this.snapshots.delete(userId + "\0" + installId);
  }

  async listSnapshots(userId: string, exceptInstallId?: string): Promise<DeviceSnapshot[]> {
    return [...this.snapshots.values()]
      .filter((row) => row.userId === userId && row.installId !== exceptInstallId)
      .map(({ userId: _owner, ...snapshot }) => snapshot);
  }

  async reap(cutoffMs: number): Promise<number> {
    let dropped = 0;
    for (const [key, row] of this.snapshots) {
      if (row.updatedAtMs < cutoffMs) {
        this.snapshots.delete(key);
        dropped += 1;
      }
    }
    for (const [key, row] of this.profiles) {
      if (row.deleted && row.updatedAtMs < cutoffMs) {
        this.profiles.delete(key);
      }
    }
    return dropped;
  }

  async listProfiles(userId: string): Promise<SyncedProfile[]> {
    return [...this.profiles.values()].filter((row) => row.userId === userId)
      .map(({ userId: _owner, ...profile }) => profile);
  }

  async claimProfile(userId: string, profileSyncId: string, nowMs: number): Promise<"owned" | "claimed" | "taken" | "deleted" | "limit"> {
    const id = profileSyncId.toLowerCase();
    const existing = [...this.profiles.values()].find((row) => row.profileSyncId.toLowerCase() === id);
    if (existing === undefined) {
      if ([...this.profiles.values()].filter((row) => row.userId === userId).length >= SYNC_MAX_PROFILES) {
        return "limit";
      }
      this.profiles.set(userId + "\0" + id, { userId, profileSyncId: id, name: CLAIMED_PROFILE_NAME, avatarIndex: 0, deleted: false, hidden: false, updatedAtMs: nowMs });
      return "claimed";
    }
    return existing.userId !== userId ? "taken" : existing.deleted ? "deleted" : "owned";
  }

  async upsertProfiles(userId: string, profiles: ProfileUpsert[], nowMs: number): Promise<void> {
    const taken = new Set(profiles.map((profile) => profile.profileSyncId.toLowerCase()));
    for (const row of this.profiles.values()) {
      if (row.userId !== userId && taken.has(row.profileSyncId.toLowerCase())) {
        throw new SyncProfileTakenError();
      }
    }
    const mine = new Set([...this.profiles.values()].filter((row) => row.userId === userId).map((row) => row.profileSyncId.toLowerCase()));
    if (mine.size + profiles.filter((profile) => !mine.has(profile.profileSyncId.toLowerCase())).length > SYNC_MAX_PROFILES) {
      throw new SyncProfileLimitError();
    }
    for (const profile of profiles) {
      const key = userId + "\0" + profile.profileSyncId;
      // A deleted profile stays deleted: no upload brings it back.
      const existing = this.profiles.get(key);
      if (existing?.deleted === true) {
        this.profiles.set(key, { ...existing, updatedAtMs: nowMs });
        continue;
      }
      this.profiles.set(key, { userId, ...profile, hidden: profile.hidden ?? false, updatedAtMs: nowMs });
    }
  }

  async deleteProfile(userId: string, profileSyncId: string, nowMs: number): Promise<"deleted" | "not_found"> {
    const key = userId + "\0" + profileSyncId.toLowerCase();
    const row = this.profiles.get(key);
    if (row === undefined) return "not_found";
    if (!row.deleted) {
      this.profiles.set(key, { ...row, name: DELETED_PROFILE_NAME, avatarIndex: 0, deleted: true, hidden: false, updatedAtMs: nowMs });
    }
    return "deleted";
  }
}

export const CLAIMED_PROFILE_NAME = "Synced profile";

export class DrizzleSyncStore implements SyncStore {
  constructor(private readonly db: AuthDatabase) {}

  async putSnapshot(userId: string, installId: string, deviceName: string, spaces: SyncedSpace[], nowMs: number): Promise<void> {
    const updatedAt = new Date(nowMs);
    await this.db.insert(deviceSpaceSnapshot)
      .values({ userId, installId, deviceName, payload: spaces, updatedAt })
      .onConflictDoUpdate({
        target: [deviceSpaceSnapshot.userId, deviceSpaceSnapshot.installId],
        set: { deviceName, payload: spaces, updatedAt }
      });
  }

  async deleteSnapshot(userId: string, installId: string): Promise<void> {
    await this.db.delete(deviceSpaceSnapshot)
      .where(and(eq(deviceSpaceSnapshot.userId, userId), eq(deviceSpaceSnapshot.installId, installId)));
  }

  async listSnapshots(userId: string, exceptInstallId?: string): Promise<DeviceSnapshot[]> {
    const rows = await this.db.select().from(deviceSpaceSnapshot).where(
      exceptInstallId === undefined
        ? eq(deviceSpaceSnapshot.userId, userId)
        : and(eq(deviceSpaceSnapshot.userId, userId), ne(deviceSpaceSnapshot.installId, exceptInstallId))
    );
    return rows.map((row) => ({
      installId: row.installId,
      deviceName: row.deviceName,
      updatedAtMs: row.updatedAt.getTime(),
      spaces: row.payload as SyncedSpace[]
    }));
  }

  async reap(cutoffMs: number): Promise<number> {
    const cutoff = new Date(cutoffMs);
    // An install is seen when it called the launcher or uploaded since the cutoff.
    const seen = this.db.select({ installId: cloudInstall.installId }).from(cloudInstall)
      .where(gte(cloudInstall.lastSeenAt, cutoff));
    // A snapshot also goes when its install is no longer linked to its account
    // (it signed out some other way than the unlink route), however fresh.
    const stillLinked = this.db.select({ one: sql`1` }).from(cloudInstall).where(and(
      eq(cloudInstall.installId, deviceSpaceSnapshot.installId), eq(cloudInstall.userId, deviceSpaceSnapshot.userId)
    ));
    const dropped = await this.db.delete(deviceSpaceSnapshot)
      .where(or(
        and(lt(deviceSpaceSnapshot.updatedAt, cutoff), notInArray(deviceSpaceSnapshot.installId, seen)),
        notExists(stillLinked)
      ))
      .returning({ installId: deviceSpaceSnapshot.installId });
    await this.db.delete(accountProfile)
      .where(and(eq(accountProfile.deleted, true), lt(accountProfile.updatedAt, cutoff)));
    // Chromium sync data (entities go with it, by cascade) of profiles no account has a row for. A
    // profile deleted by an upload keeps its data, for the same grace period as its tombstone, so a
    // mistaken delete (or another install that still syncs it) does not lose data at once. The
    // explicit delete (`DELETE /api/sync/profiles/<id>`) purges the data itself.
    const listed = this.db.select({ one: sql`1` }).from(accountProfile).where(
      eq(accountProfile.profileSyncId, syncProfileState.profileSyncId)
    );
    await this.db.delete(syncProfileState).where(notExists(listed));
    await this.expireHistory(Date.now());
    return dropped.length;
  }

  /** Drops HISTORY entities not written for `SYNC_HISTORY_RETENTION_DAYS`, profile by profile, and their bytes. */
  private async expireHistory(nowMs: number): Promise<void> {
    const history = syncProtocol().entitySpecifics.fields.history!.id;
    const before = new Date(nowMs - SYNC_HISTORY_RETENTION_DAYS * 24 * 3600_000);
    const stale = await this.db.selectDistinct({ id: syncEntity.profileSyncId }).from(syncEntity)
      .where(and(eq(syncEntity.dataType, history), lt(syncEntity.storedAt, before)));
    for (const { id } of stale) {
      await this.db.transaction(async (db) => {
        // Same order as a sync request (profile row first), so the two cannot deadlock.
        await db.select().from(syncProfileState).where(eq(syncProfileState.profileSyncId, id)).for("update");
        const gone = await db.delete(syncEntity).where(and(
          eq(syncEntity.profileSyncId, id), eq(syncEntity.dataType, history), lt(syncEntity.storedAt, before)
        )).returning();
        const freed = gone.reduce((sum, row) => sum + rowBytes(row), 0);
        await db.update(syncProfileState).set({ bytesUsed: sql`greatest(0, ${syncProfileState.bytesUsed} - ${freed})` })
          .where(eq(syncProfileState.profileSyncId, id));
      });
    }
  }

  async listProfiles(userId: string): Promise<SyncedProfile[]> {
    const rows = await this.db.select().from(accountProfile).where(eq(accountProfile.userId, userId));
    return rows.map((row) => ({
      profileSyncId: row.profileSyncId,
      name: row.name,
      avatarIndex: row.avatarIndex,
      updatedAtMs: row.updatedAt.getTime(),
      deleted: row.deleted,
      hidden: row.hidden
    }));
  }

  /** Serialises changes to one account's profile list, so the count and the insert cannot race. */
  private async withAccountLock<T>(userId: string, fn: (db: AuthDatabase) => Promise<T>): Promise<T> {
    return this.db.transaction(async (db) => {
      await db.execute(sql`select pg_advisory_xact_lock(hashtextextended(${"account_profile:" + userId}, 0))`);
      return fn(db as unknown as AuthDatabase);
    });
  }

  async claimProfile(userId: string, profileSyncId: string, nowMs: number): Promise<"owned" | "claimed" | "taken" | "deleted" | "limit"> {
    const id = profileSyncId.toLowerCase();
    return this.withAccountLock(userId, async (db) => {
      const [row] = await db.select({ userId: accountProfile.userId, deleted: accountProfile.deleted })
        .from(accountProfile).where(eq(accountProfile.profileSyncId, id)).limit(1);
      if (row !== undefined) {
        return row.userId !== userId ? "taken" : row.deleted ? "deleted" : "owned";
      }
      const [count] = await db.select({ count: sql<number>`count(*)::int` }).from(accountProfile).where(eq(accountProfile.userId, userId));
      if ((count?.count ?? 0) >= SYNC_MAX_PROFILES) {
        return "limit";
      }
      const claimed = await db.insert(accountProfile)
        .values({ userId, profileSyncId: id, name: CLAIMED_PROFILE_NAME, avatarIndex: 0, deleted: false, hidden: false, updatedAt: new Date(nowMs) })
        .onConflictDoNothing().returning({ id: accountProfile.profileSyncId });
      // Another account took the ID between the read and the insert.
      return claimed.length > 0 ? "claimed" : "taken";
    });
  }

  async upsertProfiles(userId: string, profiles: ProfileUpsert[], nowMs: number): Promise<void> {
    if (profiles.length === 0) return;
    const updatedAt = new Date(nowMs);
    const ids = profiles.map((profile) => profile.profileSyncId.toLowerCase());
    await this.withAccountLock(userId, async (db) => {
      const taken = await db.select({ id: accountProfile.profileSyncId }).from(accountProfile)
        .where(and(inArray(accountProfile.profileSyncId, ids), ne(accountProfile.userId, userId))).limit(1);
      if (taken.length > 0) {
        throw new SyncProfileTakenError();
      }
      const mine = await db.select({ id: accountProfile.profileSyncId }).from(accountProfile).where(eq(accountProfile.userId, userId));
      const known = new Set(mine.map((row) => row.id.toLowerCase()));
      if (mine.length + ids.filter((id) => !known.has(id)).length > SYNC_MAX_PROFILES) {
        throw new SyncProfileLimitError();
      }
      try {
        await db.insert(accountProfile)
          .values(profiles.map((profile) => ({ userId, ...profile, hidden: profile.hidden ?? false, updatedAt })))
          .onConflictDoUpdate({
            target: [accountProfile.userId, accountProfile.profileSyncId],
            // A deleted profile stays deleted, as it was left (no upload brings it back or renames it).
            set: {
              name: sql`case when ${accountProfile.deleted} then ${accountProfile.name} else excluded.name end`,
              avatarIndex: sql`case when ${accountProfile.deleted} then ${accountProfile.avatarIndex} else excluded.avatar_index end`,
              deleted: sql`${accountProfile.deleted} or excluded.deleted`,
              hidden: sql`case when ${accountProfile.deleted} then ${accountProfile.hidden} else excluded.hidden end`,
              updatedAt
            }
          });
      } catch (error) {
        // Two accounts claiming one ID at the same moment: the unique index decides.
        if (isUniqueViolation(error)) {
          throw new SyncProfileTakenError();
        }
        throw error;
      }
    });
  }

  async deleteProfile(userId: string, profileSyncId: string, nowMs: number): Promise<"deleted" | "not_found"> {
    const id = profileSyncId.toLowerCase();
    return this.withAccountLock(userId, async (db) => {
      const [row] = await db.select({ deleted: accountProfile.deleted }).from(accountProfile)
        .where(and(eq(accountProfile.userId, userId), eq(accountProfile.profileSyncId, id))).limit(1);
      if (row === undefined) return "not_found";
      if (!row.deleted) {
        await db.update(accountProfile)
          .set({ name: DELETED_PROFILE_NAME, avatarIndex: 0, deleted: true, hidden: false, updatedAt: new Date(nowMs) })
          .where(and(eq(accountProfile.userId, userId), eq(accountProfile.profileSyncId, id)));
      }
      return "deleted";
    });
  }
}

function isUniqueViolation(error: unknown): boolean {
  for (let current: unknown = error; typeof current === "object" && current !== null; current = (current as { cause?: unknown }).cause) {
    if ((current as { code?: unknown }).code === "23505") {
      return true;
    }
  }
  return false;
}
