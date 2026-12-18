import {
  bigint, boolean, customType, foreignKey, index, integer, jsonb, pgTable, primaryKey, text, timestamp, uniqueIndex, uuid
} from "drizzle-orm/pg-core";

const bytea = customType<{ data: Uint8Array; driverData: Uint8Array }>({ dataType: () => "bytea" });

// Better Auth core tables. Property names are the field names Better Auth
// expects; column names follow Postgres snake_case.

export const user = pgTable("user", {
  id: text("id").primaryKey(),
  name: text("name").notNull(),
  email: text("email").notNull().unique(),
  emailVerified: boolean("email_verified").notNull().default(false),
  image: text("image"),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
  updatedAt: timestamp("updated_at", { withTimezone: true }).notNull().defaultNow()
});

export const session = pgTable("session", {
  id: text("id").primaryKey(),
  expiresAt: timestamp("expires_at", { withTimezone: true }).notNull(),
  token: text("token").notNull().unique(),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
  updatedAt: timestamp("updated_at", { withTimezone: true }).notNull().defaultNow(),
  ipAddress: text("ip_address"),
  userAgent: text("user_agent"),
  userId: text("user_id").notNull().references(() => user.id, { onDelete: "cascade" })
}, (table) => [index("session_user_id_idx").on(table.userId)]);

export const account = pgTable("account", {
  id: text("id").primaryKey(),
  accountId: text("account_id").notNull(),
  providerId: text("provider_id").notNull(),
  userId: text("user_id").notNull().references(() => user.id, { onDelete: "cascade" }),
  accessToken: text("access_token"),
  refreshToken: text("refresh_token"),
  idToken: text("id_token"),
  accessTokenExpiresAt: timestamp("access_token_expires_at", { withTimezone: true }),
  refreshTokenExpiresAt: timestamp("refresh_token_expires_at", { withTimezone: true }),
  scope: text("scope"),
  password: text("password"),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
  updatedAt: timestamp("updated_at", { withTimezone: true }).notNull().defaultNow()
}, (table) => [index("account_user_id_idx").on(table.userId)]);

export const verification = pgTable("verification", {
  id: text("id").primaryKey(),
  identifier: text("identifier").notNull(),
  value: text("value").notNull(),
  expiresAt: timestamp("expires_at", { withTimezone: true }).notNull(),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
  updatedAt: timestamp("updated_at", { withTimezone: true }).notNull().defaultNow()
}, (table) => [index("verification_identifier_idx").on(table.identifier)]);

/**
 * Short-lived product sessions handed to the browser and CLI after a
 * completed sign-in. Only a SHA-256 digest of the bearer is stored.
 */
export const productSession = pgTable("product_session", {
  tokenHash: text("token_hash").primaryKey(),
  userId: text("user_id").notNull().references(() => user.id, { onDelete: "cascade" }),
  subjectId: text("subject_id").notNull(),
  issuedAt: timestamp("issued_at", { withTimezone: true }).notNull(),
  expiresAt: timestamp("expires_at", { withTimezone: true }).notNull(),
  revokedAt: timestamp("revoked_at", { withTimezone: true })
}, (table) => [
  index("product_session_user_id_idx").on(table.userId),
  index("product_session_expires_at_idx").on(table.expiresAt)
]);

/**
 * Pending product sign-ins. The launcher runs on serverless instances that do
 * not share memory, so a flow started on one must be readable on another.
 * Only a digest of the one-time code is stored.
 */
export const productLoginFlow = pgTable("product_login_flow", {
  flowId: text("flow_id").primaryKey(),
  state: text("state").notNull(),
  redirectUri: text("redirect_uri").notNull(),
  expiresAt: timestamp("expires_at", { withTimezone: true }).notNull(),
  codeHash: text("code_hash"),
  codeUserId: text("code_user_id").references(() => user.id, { onDelete: "cascade" }),
  codeExpiresAt: timestamp("code_expires_at", { withTimezone: true }),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow()
}, (table) => [index("product_login_flow_expires_at_idx").on(table.expiresAt)]);

/**
 * One row per installation of the browser that turned on Cloud browsing
 * (decision D6). The browser keeps the token; only its SHA-256 is stored.
 */
export const cloudInstall = pgTable("cloud_install", {
  installId: text("install_id").primaryKey(),
  tokenHash: text("token_hash").notNull().unique(),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
  lastSeenAt: timestamp("last_seen_at", { withTimezone: true }),
  /** The account this install is signed in to; null while unlinked. */
  userId: text("user_id").references(() => user.id, { onDelete: "set null" }),
  linkedAt: timestamp("linked_at", { withTimezone: true })
}, (table) => [
  index("cloud_install_created_at_idx").on(table.createdAt),
  index("cloud_install_user_id_idx").on(table.userId)
]);

/**
 * The Spaces and open tabs one install last uploaded for its account, shown
 * on the account's other installs. Removed with the account or the install.
 */
export const deviceSpaceSnapshot = pgTable("device_space_snapshot", {
  userId: text("user_id").notNull().references(() => user.id, { onDelete: "cascade" }),
  installId: text("install_id").notNull().references(() => cloudInstall.installId, { onDelete: "cascade" }),
  deviceName: text("device_name").notNull(),
  payload: jsonb("payload").notNull(),
  updatedAt: timestamp("updated_at", { withTimezone: true }).notNull().defaultNow()
}, (table) => [
  primaryKey({ columns: [table.userId, table.installId] }),
  index("device_space_snapshot_updated_at_idx").on(table.updatedAt)
]);

/**
 * The profiles an account syncs across its installs. `profile_sync_id` is
 * chosen by the browser and also keys the profile's sync data. Deleting a
 * profile keeps a tombstone (`deleted`) so other installs learn about it.
 */
export const accountProfile = pgTable("account_profile", {
  userId: text("user_id").notNull().references(() => user.id, { onDelete: "cascade" }),
  profileSyncId: uuid("profile_sync_id").notNull(),
  name: text("name").notNull(),
  avatarIndex: integer("avatar_index").notNull().default(0),
  updatedAt: timestamp("updated_at", { withTimezone: true }).notNull().defaultNow(),
  deleted: boolean("deleted").notNull().default(false),
  // Not listed in "Profiles on your account"; unlike `deleted` it keeps the profile's sync data.
  hidden: boolean("hidden").notNull().default(false)
}, (table) => [
  primaryKey({ columns: [table.userId, table.profileSyncId] }),
  // One owner per profile ID: the ID names the profile's sync data, so a second
  // account registering it would be handed the first account's data.
  uniqueIndex("account_profile_profile_sync_id_idx").on(table.profileSyncId)
]);

/**
 * Per-profile state of the Chromium sync protocol server (design F). One row
 * per `account_profile.profile_sync_id`, created on the profile's first sync
 * request. `keystore_keys` is the AES-GCM sealed JSON list of the profile's
 * keystore keys (`CLOUD_CHROME_SYNC_KEYSTORE_SECRET`); `next_version` is the
 * last entity version handed out; `bytes_used` the sum of stored specifics.
 */
export const syncProfileState = pgTable("sync_profile_state", {
  profileSyncId: uuid("profile_sync_id").primaryKey(),
  storeBirthday: text("store_birthday").notNull(),
  keystoreKeys: text("keystore_keys").notNull(),
  nextVersion: bigint("next_version", { mode: "number" }).notNull().default(0),
  bytesUsed: bigint("bytes_used", { mode: "number" }).notNull().default(0),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
  updatedAt: timestamp("updated_at", { withTimezone: true }).notNull().defaultNow()
});

/**
 * One Chromium sync entity. `specifics` is the serialized EntitySpecifics,
 * stored as opaque bytes; `data_type` is its field number. A deleted entity
 * stays as a tombstone (empty specifics) so other clients learn the deletion.
 */
export const syncEntity = pgTable("sync_entity", {
  profileSyncId: uuid("profile_sync_id").notNull(),
  idString: text("id_string").notNull(),
  dataType: integer("data_type").notNull(),
  parentId: text("parent_id"),
  version: bigint("version", { mode: "number" }).notNull(),
  ctime: bigint("ctime", { mode: "number" }).notNull().default(0),
  mtime: bigint("mtime", { mode: "number" }).notNull().default(0),
  name: text("name").notNull().default(""),
  clientTagHash: text("client_tag_hash"),
  serverDefinedUniqueTag: text("server_defined_unique_tag"),
  originatorCacheGuid: text("originator_cache_guid"),
  originatorClientItemId: text("originator_client_item_id"),
  folder: boolean("folder").notNull().default(false),
  deleted: boolean("deleted").notNull().default(false),
  uniquePosition: bytea("unique_position"),
  specifics: bytea("specifics").notNull(),
  /** When the row was last written; history entities expire by it. */
  storedAt: timestamp("stored_at", { withTimezone: true }).notNull().defaultNow()
}, (table) => [
  primaryKey({ columns: [table.profileSyncId, table.idString] }),
  foreignKey({ columns: [table.profileSyncId], foreignColumns: [syncProfileState.profileSyncId], name: "sync_entity_profile_fk" }).onDelete("cascade"),
  uniqueIndex("sync_entity_client_tag_idx").on(table.profileSyncId, table.dataType, table.clientTagHash),
  index("sync_entity_version_idx").on(table.profileSyncId, table.dataType, table.version),
  index("sync_entity_parent_idx").on(table.profileSyncId, table.parentId),
  index("sync_entity_stored_at_idx").on(table.dataType, table.storedAt)
]);

/**
 * One row per account or installation approved for a cloud sandbox. A row
 * exists only after an operator approves it; the launcher fills in the boat
 * sandbox. `user_id` is a Better Auth user id, or `install:<installId>` for an
 * installation, so it no longer references the user table.
 *
 * status: stopped | starting | running | stopping | error
 */
export const cloudSandbox = pgTable("cloud_sandbox", {
  userId: text("user_id").primaryKey(),
  approvedAt: timestamp("approved_at", { withTimezone: true }).notNull(),
  sandboxId: text("sandbox_id").unique(),
  workerOrigin: text("worker_origin"),
  status: text("status").notNull().default("stopped"),
  /** Bumped for each new boat sandbox so create requests get a fresh idempotency key. */
  generation: integer("generation").notNull().default(0),
  startRequestedAt: timestamp("start_requested_at", { withTimezone: true }),
  workerStartedAt: timestamp("worker_started_at", { withTimezone: true }),
  lastActiveAt: timestamp("last_active_at", { withTimezone: true }),
  lastError: text("last_error"),
  /** Set when an install's sandbox became the account's: the worker owner it must migrate from on next start. */
  previousPrincipal: text("previous_principal"),
  /** Set on an install's sandbox that lost to the account's; the reaper deletes the sandbox after this time. */
  deleteAfter: timestamp("delete_after", { withTimezone: true }),
  updatedAt: timestamp("updated_at", { withTimezone: true }).notNull().defaultNow()
}, (table) => [index("cloud_sandbox_status_idx").on(table.status)]);

export const authSchema = {
  user, session, account, verification, productSession, productLoginFlow, cloudInstall, deviceSpaceSnapshot, accountProfile, syncProfileState, syncEntity, cloudSandbox
};
