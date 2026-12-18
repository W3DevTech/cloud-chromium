import { BOOTING_STATES, READY_STATES, type BoatApi } from "./boat";
import type { SandboxRecord, SandboxRegistry } from "./registry";
import { installKey } from "./installs";
import { nativeBridgeToken, principalProof, sandboxSecret, verifySandboxSecret } from "./secret";

/** What `/api/sandbox` tells the app. The app polls until `running`. */
export type LaunchStatus =
  | { state: "waitlist" }
  | { state: "stopped" }
  | { state: "busy"; retryAfterSeconds: number }
  | { state: "starting"; phase: LaunchPhase; retryAfterSeconds: number }
  | { state: "running"; workerOrigin: string; nativeBridgeToken: string };

export type LaunchPhase = "creating" | "booting" | "resuming" | "stopping" | "hosting" | "worker";

export interface LauncherOptions {
  registry: SandboxRegistry;
  boat: BoatApi;
  /** Signs per-sandbox secrets. At least 32 characters. */
  launcherSecret: string;
  /** This launcher's origin, given to workers for introspection. */
  launcherOrigin: string;
  /** Saved boat snapshot that new sandboxes are created from. */
  goldenSnapshot: string;
  maxRunning?: number;
  idleStopMs?: number;
  sandboxType?: "small" | "default" | "large";
  /** Worker port inside the sandbox. */
  workerPort?: number;
  /** Shell command that starts the worker; it reads the CLOUD_CHROME_* variables it is given. */
  workerStartCommand?: string;
  fetch?: typeof fetch;
  now?: () => number;
}

export interface IntrospectResult {
  active: boolean;
  subjectId?: string;
  issuedAtMs?: number;
  expiresAtMs?: number;
}

export interface HeartbeatResult {
  action: "continue" | "stop";
}

export class LauncherError extends Error {
  constructor(readonly status: number, readonly code: string, message: string, readonly headers: Record<string, string> = {}) {
    super(message);
    this.name = "LauncherError";
  }
}

export const DEFAULT_WORKER_START = "bash $HOME/cc/infra/boat/start-worker.sh";

/**
 * Runs before the worker start command. It moves the bridge credential from
 * the command's environment into a private file (directory 0700, file 0600, as
 * the worker requires) and points CLOUD_CHROME_NATIVE_BRIDGE_TOKEN_FILE at it.
 * Done here rather than in start-worker.sh so sandboxes from the current
 * golden snapshot get it without a rebuild.
 */
export const BRIDGE_FILE_PREFIX = [
  "umask 077",
  "d=\"${CLOUD_CHROME_STATE_DIR:-$HOME/state}/bridge\"",
  "mkdir -p \"$d\"",
  "chmod 700 \"$d\"",
  "f=\"$d/native-bridge.token\"",
  "rm -f \"$f\"",
  "printf %s \"$CLOUD_CHROME_BRIDGE_VALUE\" > \"$f\"",
  "chmod 600 \"$f\"",
  "unset CLOUD_CHROME_BRIDGE_VALUE",
  "export CLOUD_CHROME_NATIVE_BRIDGE_TOKEN_FILE=\"$f\"",
  ""
].join("; ");
const WORKER_RESTART_AFTER_MS = 90_000;
const START_GIVE_UP_MS = 10 * 60_000;
const HEARTBEAT_GRACE_MS = 5 * 60_000;
const BACKSTOP_TTL_SECONDS = 12 * 3600;
/** How long an install's sandbox is kept after the account's sandbox won (decision Q4). */
export const INSTALL_SANDBOX_KEEP_MS = 7 * 24 * 3600_000;

/** What `linkInstall` did with the install's own sandbox. */
export type LinkOutcome = "none" | "adopted" | "kept_account" | "approval_only";

/**
 * Starts, finds and stops one boat sandbox per approved account.
 *
 * Every call to `ensure` advances the sandbox by at most one step and returns
 * at once, so no request waits for a boot. The registry, not this object,
 * holds all state, so any serverless instance can serve the next poll.
 */
export class Launcher {
  private readonly maxRunning: number;
  private readonly idleStopMs: number;
  private readonly workerPort: number;
  private readonly now: () => number;
  private readonly fetchImpl: typeof fetch;

  constructor(private readonly options: LauncherOptions) {
    if (options.launcherSecret.length < 32) {
      throw new Error("launcher_secret_too_short");
    }
    this.maxRunning = options.maxRunning ?? 3;
    this.idleStopMs = options.idleStopMs ?? 15 * 60_000;
    this.workerPort = options.workerPort ?? 8787;
    this.now = options.now ?? Date.now;
    this.fetchImpl = options.fetch ?? fetch;
  }

  /** Current state without changing anything. */
  async describe(userId: string): Promise<LaunchStatus> {
    const record = await this.options.registry.get(userId);
    if (record === undefined) {
      return { state: "waitlist" };
    }
    if (record.status === "running" && record.workerOrigin !== undefined && record.sandboxId !== undefined) {
      return {
        state: "running", workerOrigin: record.workerOrigin,
        nativeBridgeToken: await nativeBridgeToken(this.options.launcherSecret, record.sandboxId)
      };
    }
    if (record.status === "starting") {
      return { state: "starting", phase: "booting", retryAfterSeconds: 2 };
    }
    return { state: "stopped" };
  }

  /** Make progress towards a running worker for this account. */
  async ensure(userId: string, subjectId: string): Promise<LaunchStatus> {
    const registry = this.options.registry;
    let record = await registry.get(userId);
    if (record === undefined) {
      return { state: "waitlist" };
    }
    const now = this.now();
    if (record.status !== "starting" && record.status !== "running") {
      if (await registry.reserveStart(userId, this.maxRunning, now) === "busy") {
        return { state: "busy", retryAfterSeconds: 30 };
      }
      record = (await registry.get(userId))!;
    }
    try {
      return await this.advance(record, subjectId, now);
    } catch (error) {
      await registry.update(userId, { lastError: describeError(error) });
      throw error;
    }
  }

  private async advance(record: SandboxRecord, subjectId: string, now: number): Promise<LaunchStatus> {
    const { registry, boat } = this.options;
    const userId = record.userId;
    if (record.sandboxId === undefined) {
      const created = await boat.create({
        from: this.options.goldenSnapshot,
        idempotencyKey: "cloudchromium-" + userId + "-" + record.generation,
        type: this.options.sandboxType ?? "small",
        labels: { app: "cloudchromium", role: "worker", account: userId },
        ttlSeconds: BACKSTOP_TTL_SECONDS
      });
      await registry.update(userId, { sandboxId: created.id, workerOrigin: null, workerStartedAtMs: null });
      return starting("creating", 2);
    }
    const sandbox = await boat.get(record.sandboxId);
    if (sandbox === undefined) {
      // Deleted outside the launcher. Start over with a new sandbox and key.
      await registry.update(userId, {
        sandboxId: null, workerOrigin: null, workerStartedAtMs: null, generation: record.generation + 1
      });
      return starting("creating", 1);
    }
    if (sandbox.state === "archived" || sandbox.state === "error") {
      await boat.resume(sandbox.id);
      await registry.update(userId, { workerStartedAtMs: null });
      return starting("resuming", 3);
    }
    if (sandbox.state === "archiving") {
      return starting("stopping", 5);
    }
    if (BOOTING_STATES.has(sandbox.state) || !READY_STATES.has(sandbox.state)) {
      return starting("booting", 2);
    }
    let origin = record.workerOrigin;
    if (origin === undefined) {
      origin = await boat.host(sandbox.id, this.workerPort);
      await registry.update(userId, { workerOrigin: origin });
    }
    const handover = record.previousPrincipal !== undefined;
    // During an owner handover a healthy worker proves nothing until the start
    // command has run since the re-key: an old worker that survived a quick
    // resume still runs under the previous owner. Then it must also show the
    // new owner's proof.
    const startedSinceRekey = record.workerStartedAtMs !== undefined;
    if ((!handover || startedSinceRekey) &&
      await this.healthy(origin, handover ? await principalProof(subjectId) : undefined)) {
      if (record.status !== "running") {
        await registry.update(userId, { status: "running", lastActiveAtMs: now, lastError: null });
      }
      if (handover) {
        // The worker is up under its new owner, so its migration has run.
        await registry.update(userId, { previousPrincipal: null });
      }
      return {
        state: "running", workerOrigin: origin,
        nativeBridgeToken: await nativeBridgeToken(this.options.launcherSecret, sandbox.id)
      };
    }
    if (record.workerStartedAtMs === undefined || now - record.workerStartedAtMs > WORKER_RESTART_AFTER_MS) {
      await boat.run(sandbox.id, {
        command: BRIDGE_FILE_PREFIX + (this.options.workerStartCommand ?? DEFAULT_WORKER_START),
        detached: true,
        env: {
          CLOUD_CHROME_BRIDGE_VALUE: await nativeBridgeToken(this.options.launcherSecret, sandbox.id),
          CLOUD_CHROME_LAUNCHER_ORIGIN: this.options.launcherOrigin,
          CLOUD_CHROME_SANDBOX_ID: sandbox.id,
          CLOUD_CHROME_SANDBOX_SECRET: await sandboxSecret(this.options.launcherSecret, sandbox.id),
          CLOUD_CHROME_PRINCIPAL_ID: subjectId,
          ...(record.previousPrincipal === undefined ? {} : { CLOUD_CHROME_PREVIOUS_PRINCIPAL_ID: record.previousPrincipal })
        }
      });
      await registry.update(userId, { workerStartedAtMs: now });
    }
    return starting("worker", 2);
  }

  /** Check a worker's per-sandbox secret and return its registry record. */
  async authenticateSandbox(sandboxId: string, secret: string): Promise<SandboxRecord> {
    if (typeof sandboxId !== "string" || typeof secret !== "string" ||
      !await verifySandboxSecret(this.options.launcherSecret, sandboxId, secret)) {
      throw new LauncherError(401, "NOT_AUTHORIZED", "Unknown sandbox credential");
    }
    const record = await this.options.registry.getBySandbox(sandboxId);
    if (record === undefined) {
      throw new LauncherError(401, "NOT_AUTHORIZED", "Sandbox is not registered");
    }
    return record;
  }

  /** A worker reports how long it has had no viewer and no command. */
  async heartbeat(record: SandboxRecord, idleForMs: number): Promise<HeartbeatResult> {
    if (!Number.isFinite(idleForMs) || idleForMs < 0) {
      throw new LauncherError(400, "INVALID_ARGUMENT", "idleForMs must be a non-negative number");
    }
    const now = this.now();
    await this.options.registry.update(record.userId, { lastActiveAtMs: now - Math.min(idleForMs, now) });
    if (idleForMs >= this.idleStopMs && record.status === "running") {
      await this.stop(record, "idle");
      return { action: "stop" };
    }
    return { action: "continue" };
  }

  /**
   * An install signed in to an account. The account keeps one sandbox:
   * - the account has none: the install's sandbox (stopped first) becomes the
   *   account's, and its next start migrates the worker's owner;
   * - the account has one: the install's is stopped and deleted after 7 days.
   * Safe to repeat: the adopted install's row is gone after the first call,
   * and a kept sandbox's deletion deadline is set once and never pushed back.
   */
  async linkInstall(installId: string, userId: string, installSubjectId: string): Promise<LinkOutcome> {
    const { registry } = this.options;
    const fromKey = installKey(installId);
    const install = await registry.get(fromKey);
    if (install === undefined) {
      return "none";
    }
    if (install.sandboxId !== undefined && (install.status === "starting" || install.status === "running")) {
      await this.stop(install, "linked to an account");
    }
    const account = await registry.get(userId);
    if (account === undefined || account.sandboxId === undefined) {
      const result = await registry.rekey(fromKey, userId, install.sandboxId === undefined ? undefined : installSubjectId);
      if (result === "rekeyed") {
        // A worker found before the move runs under the install's owner. Forget
        // it, so the next start replaces it rather than trusting its health.
        await registry.update(userId, { workerOrigin: null, workerStartedAtMs: null });
        return install.sandboxId === undefined ? "approval_only" : "adopted";
      }
    }
    // The account's sandbox wins. Keep the install's for a week in case of unlink.
    if (install.sandboxId === undefined) {
      await registry.revokeApproval(fromKey);
      return "kept_account";
    }
    // Set once: repeating the link (sign in again, a retry) must not push the deletion back.
    if (install.deleteAfterMs === undefined) {
      await registry.update(fromKey, { deleteAfterMs: this.now() + INSTALL_SANDBOX_KEEP_MS });
    }
    return "kept_account";
  }

  /** An install signed out of its account: its own key works again, and a kept sandbox is no longer to be deleted. */
  async unlinkInstall(installId: string): Promise<void> {
    await this.options.registry.update(installKey(installId), { deleteAfterMs: null });
  }

  /**
   * Stop sandboxes whose worker went quiet (no heartbeat) or never came up,
   * and delete install sandboxes whose 7 days are over. Run from a scheduler;
   * returns the ids it stopped.
   */
  async reap(): Promise<string[]> {
    return (await this.reapDetailed()).stopped;
  }

  /**
   * One failing record never stops the run: each delete, each stop and each of the two
   * listings fails on its own and is reported in `failed` (only when something failed).
   * A record whose delete failed keeps its approval and deadline, so the next run retries it.
   * Failures are logged with the sandbox id and an error code only, never a message, token or user id.
   */
  async reapDetailed(): Promise<ReapResult> {
    const now = this.now();
    const stopped: string[] = [];
    const deleted: string[] = [];
    const failed: ReapFailure[] = [];
    const fail = (step: ReapFailure["step"], error: unknown, sandboxId?: string) => {
      const failure: ReapFailure = { step, errorCode: errorCodeOf(error), ...(sandboxId === undefined ? {} : { sandboxId }) };
      failed.push(failure);
      console.error(JSON.stringify({ service: "cloudchromium-launcher", reap: failure.step, sandboxId: sandboxId ?? null, error: failure.errorCode }));
    };
    let expired: SandboxRecord[] = [];
    try {
      expired = await this.options.registry.listExpired(now);
    } catch (error) {
      fail("list-expired", error);
    }
    for (const record of expired) {
      if (record.sandboxId !== undefined) {
        try {
          await this.options.boat.delete(record.sandboxId);
        } catch (error) {
          fail("delete", error, record.sandboxId);
          continue; // keep the record (and its approval) so the next run tries again
        }
        deleted.push(record.sandboxId);
      }
      try {
        await this.options.registry.revokeApproval(record.userId);
      } catch (error) {
        fail("revoke", error, record.sandboxId); // the delete is idempotent, so the retry is harmless
      }
    }
    let active: SandboxRecord[] = [];
    try {
      active = await this.options.registry.listActive();
    } catch (error) {
      fail("list-active", error);
    }
    for (const record of active) {
      const lastActive = record.lastActiveAtMs ?? record.startRequestedAtMs ?? 0;
      const stale = record.status === "running" && now - lastActive >= this.idleStopMs + HEARTBEAT_GRACE_MS;
      const stuck = record.status === "starting" && now - (record.startRequestedAtMs ?? 0) >= START_GIVE_UP_MS;
      if (stale || stuck) {
        try {
          await this.stop(record, stale ? "idle" : "start timed out");
          stopped.push(record.sandboxId ?? record.userId);
        } catch (error) {
          fail("stop", error, record.sandboxId);
        }
      }
    }
    return failed.length === 0 ? { stopped, deleted } : { stopped, deleted, failed };
  }

  /** Stop an account's sandbox now, keeping its disk. */
  async stop(record: SandboxRecord, reason: string): Promise<void> {
    if (record.sandboxId !== undefined) {
      const sandbox = await this.options.boat.get(record.sandboxId);
      if (sandbox !== undefined && sandbox.state !== "archived" && sandbox.state !== "archiving") {
        await this.options.boat.stop(record.sandboxId);
      }
    }
    await this.options.registry.update(record.userId, {
      status: "stopped",
      workerStartedAtMs: null,
      lastError: reason === "idle" ? null : reason
    });
  }

  /** A 200 from /healthz; with `proof`, also the worker's owner proof header. */
  private async healthy(origin: string, proof?: string): Promise<boolean> {
    try {
      const response = await this.fetchImpl(new URL("/healthz", origin), {
        signal: AbortSignal.timeout(3_000), redirect: "manual"
      });
      await response.body?.cancel();
      return response.status === 200 &&
        (proof === undefined || response.headers.get("x-cloud-chrome-principal") === proof);
    } catch {
      return false;
    }
  }
}

function starting(phase: LaunchPhase, retryAfterSeconds: number): LaunchStatus {
  return { state: "starting", phase, retryAfterSeconds };
}

/** A short machine code for an error: never its message, which may carry tokens or user data. */
export function errorCodeOf(error: unknown): string {
  const code = (error as { code?: unknown } | null)?.code;
  const candidate = typeof code === "string" || typeof code === "number" ? String(code) : error instanceof Error ? error.name : "UNKNOWN";
  return /^[A-Za-z0-9_.-]{1,64}$/.test(candidate) ? candidate : "UNKNOWN";
}

export interface ReapFailure {
  step: "delete" | "revoke" | "stop" | "list-expired" | "list-active" | "sync-reap";
  /** Absent for a record with no sandbox and for whole-step failures. */
  sandboxId?: string;
  errorCode: string;
}

export interface ReapResult { stopped: string[]; deleted: string[]; failed?: ReapFailure[] }

function describeError(error: unknown): string {
  const message = error instanceof Error ? error.message : String(error);
  return message.slice(0, 500);
}
