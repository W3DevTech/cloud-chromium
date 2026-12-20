import { IdentityProviderError } from "@cloud-chrome/identity";
import type { BetterAuthLoginProvider, ProductAuthRoutes } from "@cloud-chrome/auth";
import { createAnalyticsIngest, type AnalyticsIngest } from "./analytics";
import { BoatApiError } from "./boat";
import { installKey, type InstallRegistry } from "./installs";
import { errorCodeOf, Launcher, LauncherError } from "./launcher";
import {
  parseProfileUpserts, parseSyncedSpaces, SYNC_MAX_PAYLOAD_BYTES, SYNC_SNAPSHOT_TTL_MS, SyncProfileLimitError, SyncProfileTakenError, SyncValidationError,
  type SyncStore
} from "./sync";
import { constantTimeEqual } from "./secret";
import { SyncProtocolError, type SyncProtocolServer } from "./sync-engine";
import { gunzipSync } from "node:zlib";

export interface LauncherHandlerOptions {
  provider: BetterAuthLoginProvider;
  authRoutes: ProductAuthRoutes;
  launcher: Launcher;
  /** Browser installations that use Cloud browsing without an account (decision D6). */
  installs: InstallRegistry;
  /** Most installs that may register in any 24 hours. */
  installDailyCap?: number;
  /** Synced Spaces and profiles (design D and E); the `/api/sync/*` routes answer 404 without it. */
  sync?: SyncStore;
  /**
   * Sync protocol requests one account may make per minute, counted per server
   * instance (default 300). Past it the route answers 429 with `retry-after`.
   */
  syncCommandsPerMinute?: number;
  /**
   * Chromium's sync protocol (design F), at `POST /api/sync/<profileSyncId>/command/`.
   * Needs `sync` to check that the account owns the profile. Without it the
   * route answers 503, which is also what a launcher without
   * `CLOUD_CHROME_SYNC_KEYSTORE_SECRET` does.
   */
  syncProtocol?: SyncProtocolServer;
  /**
   * Usage statistics ingest (`/api/analytics/events/`). Without it the route
   * still validates and answers, but drops every event.
   */
  analytics?: AnalyticsIngest;
  /** Bearer the scheduler sends to `/api/cron/reap` (Vercel sends `CRON_SECRET`). */
  cronSecret: string;
}

export type LauncherHandler = (request: Request) => Promise<Response | undefined>;

const MAX_BODY_BYTES = 16 * 1024;
/** Sync protocol requests: under Vercel's 4.5 MB body limit, and the same after decompression. */
const SYNC_COMMAND_MAX_BYTES = 4_500_000;
const SYNC_COMMAND_PATH = /^\/api\/sync\/([0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12})\/command\/?$/;
const SYNC_PROFILE_PATH = /^\/api\/sync\/profiles\/([0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12})$/;
const ANALYTICS_PATH = /^\/api\/analytics\/events\/*$/;
const INTROSPECT_CACHE_HINT_SECONDS = 30;
const DEFAULT_INSTALL_DAILY_CAP = 50;
/** Install tokens do not expire; a worker re-checks them after this long. */
const INSTALL_TOKEN_CHECK_MS = 3600_000;

/**
 * Request handling for the launcher at cloudchromium.w3dev.app. Returns
 * undefined for paths it does not own, so the host can serve its own pages.
 *
 * - `/auth/*`                         sign-in and sign-up (Better Auth)
 * - `POST /api/product/login/start`   start a loopback sign-in
 * - `POST /api/product/login/complete` exchange the code for a product session
 * - `POST /api/product/logout`        revoke the product session
 * - `POST /api/installs`              register a browser install; returns its id and token once
 * - `POST /api/installs/link`         link an install (body `installToken`) to the signed-in account
 * - `POST /api/installs/unlink`       unlink; bearer is the install token, or a session with body `installId`
 * - `PUT|GET /api/sync/spaces`       a linked install's Spaces and tabs, and the account's other installs'
 * - `PUT|GET /api/sync/profiles`      the account's synced profiles
 * - `DELETE /api/sync/profiles/<profileSyncId>` deletes the profile now: its sync data is removed and the
 *   profile becomes a tombstone that no upload undoes (200 `{ status: "deleted" }`, also when it already was;
 *   404 when the account has no such profile)
 * - `POST /api/sync/<profileSyncId>/command/` Chromium sync protocol for one synced profile
 * - `GET  /api/sandbox`               the account's or install's sandbox state
 * - `POST /api/sandbox`               start that sandbox; poll until `running`
 * - `POST /api/sessions/introspect`   a worker checks a product session or install token
 * - `POST /api/sandboxes/heartbeat`   a worker reports idle time
 * - `POST /api/analytics/events/`     opt-in usage statistics (see analytics.ts); anonymous, no bearer
 * - `GET|POST /api/cron/reap`         stop quiet or stuck sandboxes
 */
export function createLauncherHandler(options: LauncherHandlerOptions): LauncherHandler {
  const { provider, launcher, installs } = options;
  const installDailyCap = options.installDailyCap ?? DEFAULT_INSTALL_DAILY_CAP;

  /** The sandbox key and owner of a bearer: an install token or a product session. */
  async function caller(token: string): Promise<{ key: string; subjectId: string } | undefined> {
    const install = await installs.resolve(token, Date.now());
    if (install !== undefined) {
      // A linked install is its account's; an unlinked one keeps its own key.
      // Same subject format as accounts (`<origin>/auth#<id>`), which workers require.
      const key = install.userId ?? installKey(install.installId);
      return { key, subjectId: provider.subjectFor(key) };
    }
    const session = await provider.getSession(token);
    const userId = session === undefined ? undefined : provider.userIdFor(session.subjectId);
    return session === undefined || userId === undefined ? undefined : { key: userId, subjectId: session.subjectId };
  }
  const sync = options.sync;
  const analytics = options.analytics ?? createAnalyticsIngest();

  /**
   * The account behind a sync request: a linked install's token, or a product
   * session. An unlinked install is refused with 403. `installId` is the
   * install the request speaks for, when it is known.
   */
  async function syncCaller(
    request: Request, claimedInstallId: string | undefined
  ): Promise<{ userId: string; installId?: string }> {
    const token = bearer(request);
    const install = await installs.resolve(token, Date.now());
    if (install !== undefined) {
      if (install.userId === undefined) {
        throw new LauncherError(403, "INSTALL_NOT_LINKED", "Sign in to link this install to an account");
      }
      if (claimedInstallId !== undefined && claimedInstallId !== install.installId) {
        throw new LauncherError(403, "INSTALL_MISMATCH", "installId does not match the token");
      }
      return { userId: install.userId, installId: install.installId };
    }
    const session = await provider.getSession(token);
    const userId = session === undefined ? undefined : provider.userIdFor(session.subjectId);
    if (userId === undefined) {
      throw new LauncherError(401, "NOT_AUTHORIZED", "Sign in again");
    }
    if (claimedInstallId !== undefined && await installs.linkedUser(claimedInstallId) !== userId) {
      throw new LauncherError(403, "INSTALL_NOT_LINKED", "That install is not linked to your account");
    }
    return claimedInstallId === undefined ? { userId } : { userId, installId: claimedInstallId };
  }
  if (options.syncProtocol !== undefined && options.sync === undefined) {
    throw new Error("sync_protocol_needs_sync_store");
  }
  const commandLimit = options.syncCommandsPerMinute ?? 300;
  const commandWindows = new Map<string, { startedMs: number; count: number }>();
  /** A fixed one-minute window per account; entries are dropped once their window has passed. */
  function checkCommandRate(userId: string): void {
    const now = Date.now();
    if (commandWindows.size > 10_000) {
      for (const [key, window] of commandWindows) if (now - window.startedMs >= 60_000) commandWindows.delete(key);
    }
    let window = commandWindows.get(userId);
    if (window === undefined || now - window.startedMs >= 60_000) {
      window = { startedMs: now, count: 0 };
      commandWindows.set(userId, window);
    }
    window.count += 1;
    if (window.count > commandLimit) {
      const retry = Math.max(1, Math.ceil((window.startedMs + 60_000 - now) / 1000));
      throw new LauncherError(429, "RATE_LIMITED", "Too many sync requests; retry in " + retry + " seconds", { "retry-after": String(retry) });
    }
  }
  async function handleSyncCommand(request: Request, profileSyncId: string): Promise<Response> {
    if (request.method !== "POST") {
      throw new LauncherError(405, "METHOD_NOT_ALLOWED", "Use POST");
    }
    if (options.syncProtocol === undefined || sync === undefined) {
      return json({ errorCode: "SYNC_UNAVAILABLE", message: "Browser sync is not configured on this server" }, 503);
    }
    const { userId } = await syncCaller(request, undefined);
    checkCommandRate(userId);
    const id = profileSyncId.toLowerCase();
    // A new profile's first request can beat its profile upload; see claimProfile.
    const status = await sync.claimProfile(userId, id, Date.now());
    if (status === "limit") {
      throw new LauncherError(403, "PROFILE_LIMIT_REACHED", "This account has reached its limit of synced profiles");
    }
    if (status === "taken" || status === "deleted") {
      throw new LauncherError(403, "PROFILE_NOT_FOUND", "That profile is not on your account");
    }
    const reply = await options.syncProtocol.handle(id, await readBinary(request, SYNC_COMMAND_MAX_BYTES));
    return new Response(reply as Uint8Array<ArrayBuffer>, {
      status: 200, headers: { "content-type": "application/octet-stream", "cache-control": "no-store" }
    });
  }
  if (options.cronSecret.length < 16) {
    throw new Error("cron_secret_too_short");
  }
  async function handleDeleteProfile(request: Request, profileSyncId: string, store: SyncStore): Promise<Response> {
    const { userId } = await syncCaller(request, undefined);
    checkCommandRate(userId);
    const id = profileSyncId.toLowerCase();
    // First the account stops using the ID (a request then gets 403 and no upload brings the profile back), then
    // the data goes. A request that was already running finishes first (the backend waits for it).
    if (await store.deleteProfile(userId, id, Date.now()) === "not_found") {
      throw new LauncherError(404, "PROFILE_NOT_FOUND", "That profile is not on your account");
    }
    await options.syncProtocol?.deleteProfileData(id);
    return json({ status: "deleted", profileSyncId: id });
  }
  async function handleSync(request: Request, path: string, store: SyncStore): Promise<Response> {
    const now = Date.now();
    if (path === "/api/sync/profiles") {
      if (request.method === "GET") {
        const { userId } = await syncCaller(request, undefined);
        return json({ profiles: await store.listProfiles(userId) });
      }
      const body = await readJson(request, SYNC_MAX_PAYLOAD_BYTES);
      const { userId } = await syncCaller(request, undefined);
      const profiles = validated(() => parseProfileUpserts(body.profiles));
      try {
        await store.upsertProfiles(userId, profiles, now);
      } catch (error) {
        if (error instanceof SyncProfileTakenError) {
          throw new LauncherError(409, "PROFILE_ID_TAKEN", "That profile ID belongs to another account");
        }
        if (error instanceof SyncProfileLimitError) {
          throw new LauncherError(403, "PROFILE_LIMIT_REACHED", "This account has reached its limit of synced profiles");
        }
        throw error;
      }
      return json({ profiles: await store.listProfiles(userId) });
    }
    if (request.method === "GET") {
      const claimed = new URL(request.url).searchParams.get("installId") ?? undefined;
      const caller = await syncCaller(request, claimed);
      const devices = await store.listSnapshots(caller.userId, caller.installId);
      return json({ devices: devices.map(({ updatedAtMs, ...device }) => ({ ...device, updatedAt: new Date(updatedAtMs).toISOString() })) });
    }
    const body = await readJson(request, SYNC_MAX_PAYLOAD_BYTES);
    const installId = field(body, "installId");
    const caller = await syncCaller(request, installId);
    const deviceName = validated(() => {
      const value = body.deviceName;
      if (typeof value !== "string" || value.trim() === "" || value.length > 100) {
        throw new SyncValidationError("deviceName is invalid");
      }
      return value;
    });
    const spaces = validated(() => parseSyncedSpaces(body.spaces));
    await store.putSnapshot(caller.userId, installId, deviceName, spaces, now);
    return json({ status: "stored", spaces: spaces.length });
  }

  return async (request) => {
    const path = new URL(request.url).pathname;
    if (path === options.authRoutes.prefix || path.startsWith(options.authRoutes.prefix + "/")) {
      return options.authRoutes.handle(request);
    }
    if (!path.startsWith("/api/")) {
      return undefined;
    }
    try {
      if (path === "/api/product/login/start") {
        requireMethod(request, "POST");
        const body = await readJson(request);
        return json(await provider.beginLogin({ redirectUri: field(body, "redirectUri") }), 201);
      }
      if (path === "/api/product/login/complete") {
        requireMethod(request, "POST");
        const body = await readJson(request);
        return json(await provider.completeLogin({
          flowId: field(body, "flowId"),
          state: field(body, "state"),
          redirectUri: field(body, "redirectUri"),
          code: field(body, "code")
        }), 201);
      }
      if (path === "/api/product/logout") {
        requireMethod(request, "POST");
        await provider.revokeSession(bearer(request));
        return json({ status: "revoked" });
      }
      if (path === "/api/installs") {
        requireMethod(request, "POST");
        const registration = await installs.register(Date.now(), installDailyCap);
        if (registration === "cap_reached") {
          throw new LauncherError(429, "INSTALL_CAP_REACHED", "Too many new installs today; retry tomorrow");
        }
        return json(registration, 201);
      }
      if (path === "/api/installs/link") {
        requireMethod(request, "POST");
        const session = await provider.getSession(bearer(request));
        const userId = session === undefined ? undefined : provider.userIdFor(session.subjectId);
        if (userId === undefined) {
          throw new LauncherError(401, "NOT_AUTHORIZED", "Sign in again");
        }
        const install = await installs.resolve(field(await readJson(request), "installToken"), Date.now());
        if (install === undefined) {
          throw new LauncherError(404, "INSTALL_NOT_FOUND", "Unknown install token");
        }
        // Holding the token proves the install is yours, unless another account already has it.
        if (await installs.link(install.installId, userId, Date.now()) === "conflict") {
          throw new LauncherError(409, "INSTALL_LINKED_TO_OTHER_ACCOUNT", "This install belongs to another account");
        }
        await launcher.linkInstall(install.installId, userId, provider.subjectFor(installKey(install.installId)));
        return json({ status: "linked", installId: install.installId, subjectId: provider.subjectFor(userId) });
      }
      if (path === "/api/installs/unlink") {
        requireMethod(request, "POST");
        const token = bearer(request);
        const install = await installs.resolve(token, Date.now());
        let installId: string;
        let onlyUserId: string | undefined;
        if (install !== undefined) {
          installId = install.installId;
        } else {
          const session = await provider.getSession(token);
          onlyUserId = session === undefined ? undefined : provider.userIdFor(session.subjectId);
          if (onlyUserId === undefined) {
            throw new LauncherError(401, "NOT_AUTHORIZED", "Sign in again");
          }
          installId = field(await readJson(request), "installId");
        }
        const previousUserId = await installs.unlink(installId, onlyUserId);
        if (previousUserId === undefined) {
          throw new LauncherError(404, "INSTALL_NOT_LINKED", "This install is not linked to your account");
        }
        // Its open tabs and Spaces must not stay listed on the account's other devices.
        await sync?.deleteSnapshot(previousUserId, installId);
        await launcher.unlinkInstall(installId);
        return json({ status: "unlinked", installId, subjectId: provider.subjectFor(installKey(installId)) });
      }
      if (ANALYTICS_PATH.test(path)) {
        return await analytics.handle(request);
      }
      const command = SYNC_COMMAND_PATH.exec(path);
      if (command !== null) {
        return await handleSyncCommand(request, command[1]!);
      }
      const profileRoute = SYNC_PROFILE_PATH.exec(path);
      if (profileRoute !== null) {
        if (sync === undefined) {
          return json({ errorCode: "NOT_FOUND" }, 404);
        }
        requireMethod(request, "DELETE");
        return await handleDeleteProfile(request, profileRoute[1]!, sync);
      }
      if (path === "/api/sync/spaces" || path === "/api/sync/profiles") {
        if (sync === undefined) {
          return json({ errorCode: "NOT_FOUND" }, 404);
        }
        if (request.method !== "GET" && request.method !== "PUT") {
          throw new LauncherError(405, "METHOD_NOT_ALLOWED", "Use GET or PUT");
        }
        return await handleSync(request, path, sync);
      }
      if (path === "/api/sandbox") {
        if (request.method !== "GET" && request.method !== "POST") {
          throw new LauncherError(405, "METHOD_NOT_ALLOWED", "Use GET or POST");
        }
        const owner = await caller(bearer(request));
        if (owner === undefined) {
          throw new LauncherError(401, "NOT_AUTHORIZED", "Sign in again");
        }
        const status = request.method === "GET"
          ? await launcher.describe(owner.key)
          : await launcher.ensure(owner.key, owner.subjectId);
        const headers: Record<string, string> = "retryAfterSeconds" in status
          ? { "retry-after": String(status.retryAfterSeconds) } : {};
        // A running sandbox also names the subject its worker knows the caller as.
        const body = status.state === "running" ? { ...status, subjectId: owner.subjectId } : status;
        return json(body, status.state === "busy" ? 503 : 200, headers);
      }
      if (path === "/api/sessions/introspect") {
        requireMethod(request, "POST");
        const body = await readJson(request);
        const record = await launcher.authenticateSandbox(field(body, "sandboxId"), bearer(request));
        const token = field(body, "token");
        const install = await installs.resolve(token, Date.now());
        if (install !== undefined) {
          const key = install.userId ?? installKey(install.installId);
          if (key !== record.userId) {
            return json({ active: false });
          }
          const now = Date.now();
          return json({
            active: true,
            subjectId: provider.subjectFor(key),
            // Workers read their clock before asking, so "now" here would be in their future.
            issuedAtMs: install.createdAtMs,
            expiresAtMs: now + INSTALL_TOKEN_CHECK_MS,
            cacheSeconds: INTROSPECT_CACHE_HINT_SECONDS
          });
        }
        const session = await provider.getSession(token);
        if (session === undefined || provider.userIdFor(session.subjectId) !== record.userId) {
          return json({ active: false });
        }
        return json({
          active: true,
          subjectId: session.subjectId,
          issuedAtMs: session.issuedAtMs,
          expiresAtMs: session.expiresAtMs,
          cacheSeconds: INTROSPECT_CACHE_HINT_SECONDS
        });
      }
      if (path === "/api/sandboxes/heartbeat") {
        requireMethod(request, "POST");
        const body = await readJson(request);
        const record = await launcher.authenticateSandbox(field(body, "sandboxId"), bearer(request));
        const idleForMs = typeof body.idleForMs === "number" ? body.idleForMs : NaN;
        return json(await launcher.heartbeat(record, idleForMs));
      }
      if (path === "/api/cron/reap") {
        if (request.method !== "GET" && request.method !== "POST") {
          throw new LauncherError(405, "METHOD_NOT_ALLOWED", "Use GET or POST");
        }
        if (!constantTimeEqual(bearer(request), options.cronSecret)) {
          throw new LauncherError(401, "NOT_AUTHORIZED", "Unknown scheduler");
        }
        // Do every part of the work, then report: a failure in one part must not skip the others.
        const reaped = await launcher.reapDetailed();
        const failed = [...(reaped.failed ?? [])];
        let snapshotsDropped: number | undefined;
        if (sync !== undefined) {
          try {
            snapshotsDropped = await sync.reap(Date.now() - SYNC_SNAPSHOT_TTL_MS);
          } catch (error) {
            const failure = { step: "sync-reap" as const, errorCode: errorCodeOf(error) };
            failed.push(failure);
            console.error(JSON.stringify({ service: "cloudchromium-launcher", reap: failure.step, sandboxId: null, error: failure.errorCode }));
          }
        }
        const body = { stopped: reaped.stopped, deleted: reaped.deleted, ...(snapshotsDropped === undefined ? {} : { snapshotsDropped }) };
        if (failed.length === 0) return json(body);
        // A 5xx makes the scheduler's `curl --fail-with-body` go red, while the body says what did get done.
        return json({
          ...body, errorCode: "REAP_INCOMPLETE", failed,
          counts: { stopped: reaped.stopped.length, deleted: reaped.deleted.length, failed: failed.length }
        }, 502);
      }
      return json({ errorCode: "NOT_FOUND" }, 404);
    } catch (error) {
      return errorResponse(error);
    }
  };
}

function errorResponse(error: unknown): Response {
  if (error instanceof LauncherError) {
    return json({ errorCode: error.code, message: error.message }, error.status, error.headers);
  }
  if (error instanceof SyncProtocolError) {
    return json({ errorCode: error.code, message: error.message }, error.status);
  }
  if (error instanceof IdentityProviderError) {
    return json({ errorCode: error.code, message: error.message }, 400);
  }
  if (error instanceof BoatApiError) {
    console.error(JSON.stringify({ service: "cloudchromium-launcher", error: error.code, status: error.status }));
    return json({ errorCode: "SANDBOX_PROVIDER_UNAVAILABLE", message: "The cloud provider did not respond; retry shortly" }, 502);
  }
  console.error(JSON.stringify({ service: "cloudchromium-launcher", error: describeForLog(error) }));
  return json({ errorCode: "LAUNCHER_UNAVAILABLE", message: "Retry shortly" }, 503);
}

/**
 * What may be logged about an unexpected error. A failed Drizzle query carries
 * its SQL and every parameter in its message, and sync parameters are the
 * user's bookmarks, history, tabs and keystore keys, so a database error is
 * reduced to its class and SQLSTATE code (never the driver's `detail`, which can
 * hold values). Other errors keep their message.
 */
export function describeForLog(error: unknown): string {
  const chain: unknown[] = [];
  for (let current: unknown = error; typeof current === "object" && current !== null && chain.length < 8; current = (current as { cause?: unknown }).cause) {
    chain.push(current);
  }
  const database = chain.some((entry) => {
    const record = entry as { name?: unknown; query?: unknown; params?: unknown; message?: unknown };
    return record.name === "DrizzleQueryError" || record.query !== undefined || record.params !== undefined ||
      (typeof record.message === "string" && record.message.startsWith("Failed query:"));
  });
  if (!database) {
    return error instanceof Error ? error.message : String(error);
  }
  const code = chain.map((entry) => (entry as { code?: unknown }).code).find((value) => typeof value === "string" && /^[0-9A-Z]{5}$/.test(value));
  return "database_error" + (code === undefined ? "" : ":" + code);
}

function requireMethod(request: Request, method: string): void {
  if (request.method !== method) {
    throw new LauncherError(405, "METHOD_NOT_ALLOWED", "Use " + method);
  }
}

function bearer(request: Request): string {
  const header = request.headers.get("authorization") ?? "";
  const match = /^Bearer ([A-Za-z0-9._~+/=-]{16,512})$/.exec(header);
  if (match === null) {
    throw new LauncherError(401, "NOT_AUTHORIZED", "Missing bearer credential");
  }
  return match[1]!;
}

function validated<T>(parse: () => T): T {
  try {
    return parse();
  } catch (error) {
    if (error instanceof SyncValidationError) {
      throw new LauncherError(400, "INVALID_ARGUMENT", error.message);
    }
    throw error;
  }
}

async function readJson(request: Request, maxBytes = MAX_BODY_BYTES): Promise<Record<string, unknown>> {
  const type = request.headers.get("content-type") ?? "";
  if (!type.toLowerCase().startsWith("application/json")) {
    throw new LauncherError(415, "INVALID_ARGUMENT", "Send application/json");
  }
  const text = await request.text();
  if (Buffer.byteLength(text) > maxBytes) {
    throw new LauncherError(413, "INVALID_ARGUMENT", "Body too large");
  }
  let value: unknown;
  try {
    value = JSON.parse(text);
  } catch {
    throw new LauncherError(400, "INVALID_ARGUMENT", "Body is not JSON");
  }
  if (typeof value !== "object" || value === null || Array.isArray(value)) {
    throw new LauncherError(400, "INVALID_ARGUMENT", "Body must be an object");
  }
  return value as Record<string, unknown>;
}

/** A binary request body, gunzipped when the client compressed it (Chromium does). */
async function readBinary(request: Request, maxBytes: number): Promise<Uint8Array> {
  const declared = Number(request.headers.get("content-length") ?? "0");
  if (declared > maxBytes) {
    throw new LauncherError(413, "INVALID_ARGUMENT", "Body too large");
  }
  const raw = new Uint8Array(await request.arrayBuffer());
  if (raw.length > maxBytes) {
    throw new LauncherError(413, "INVALID_ARGUMENT", "Body too large");
  }
  const encoding = (request.headers.get("content-encoding") ?? "").toLowerCase();
  if (encoding === "" || encoding === "identity") {
    return raw;
  }
  if (encoding !== "gzip") {
    throw new LauncherError(415, "INVALID_ARGUMENT", "Unsupported content-encoding");
  }
  try {
    return new Uint8Array(gunzipSync(raw, { maxOutputLength: maxBytes }));
  } catch {
    throw new LauncherError(400, "INVALID_ARGUMENT", "Body is not valid gzip");
  }
}

function field(body: Record<string, unknown>, name: string): string {
  const value = body[name];
  if (typeof value !== "string" || value.length === 0 || value.length > 2048) {
    throw new LauncherError(400, "INVALID_ARGUMENT", name + " is required");
  }
  return value;
}

function json(value: unknown, status = 200, headers: Record<string, string> = {}): Response {
  return new Response(JSON.stringify(value), {
    status,
    headers: { "content-type": "application/json", "cache-control": "no-store", ...headers }
  });
}
