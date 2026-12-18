import { and, eq, gte, lt, ne, notExists, notInArray, or, sql } from "drizzle-orm";
import { accountProfile, cloudInstall, deviceSpaceSnapshot, syncProfileState, type AuthDatabase } from "@cloud-chrome/auth";

/** Limits on what one install may upload (design section D). */
export const SYNC_MAX_SPACES = 64;
export const SYNC_MAX_TABS_PER_SPACE = 200;
export const SYNC_MAX_PAYLOAD_BYTES = 256 * 1024;
/** Snapshots of installs not seen for this long are dropped by the reaper. */
export const SYNC_SNAPSHOT_TTL_MS = 30 * 24 * 3600_000;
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
  deleted: boolean;
}

export interface ProfileUpsert {
  profileSyncId: string;
  name: string;
  avatarIndex: number;
  deleted: boolean;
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
   * cutoff. Returns how many snapshots went.
   */
  reap(cutoffMs: number): Promise<number>;
  listProfiles(userId: string): Promise<SyncedProfile[]>;
  upsertProfiles(userId: string, profiles: ProfileUpsert[], nowMs: number): Promise<void>;
}

export class SyncValidationError extends Error {}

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
    return { profileSyncId, name: text(profile.name, "name", NAME_MAX), avatarIndex, deleted };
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

  async upsertProfiles(userId: string, profiles: ProfileUpsert[], nowMs: number): Promise<void> {
    for (const profile of profiles) {
      this.profiles.set(userId + "\0" + profile.profileSyncId, { userId, ...profile, updatedAtMs: nowMs });
    }
  }
}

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
    // Chromium sync data (entities go with it, by cascade) of profiles that are deleted or gone.
    const live = this.db.select({ one: sql`1` }).from(accountProfile).where(and(
      eq(accountProfile.profileSyncId, syncProfileState.profileSyncId), eq(accountProfile.deleted, false)
    ));
    await this.db.delete(syncProfileState).where(notExists(live));
    return dropped.length;
  }

  async listProfiles(userId: string): Promise<SyncedProfile[]> {
    const rows = await this.db.select().from(accountProfile).where(eq(accountProfile.userId, userId));
    return rows.map((row) => ({
      profileSyncId: row.profileSyncId,
      name: row.name,
      avatarIndex: row.avatarIndex,
      updatedAtMs: row.updatedAt.getTime(),
      deleted: row.deleted
    }));
  }

  async upsertProfiles(userId: string, profiles: ProfileUpsert[], nowMs: number): Promise<void> {
    if (profiles.length === 0) return;
    const updatedAt = new Date(nowMs);
    await this.db.insert(accountProfile)
      .values(profiles.map((profile) => ({ userId, ...profile, updatedAt })))
      .onConflictDoUpdate({
        target: [accountProfile.userId, accountProfile.profileSyncId],
        set: {
          name: sql`excluded.name`, avatarIndex: sql`excluded.avatar_index`,
          deleted: sql`excluded.deleted`, updatedAt
        }
      });
  }
}
