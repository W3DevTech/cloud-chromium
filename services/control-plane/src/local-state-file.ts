import { randomUUID } from "node:crypto";
import { constants } from "node:fs";
import { open, link, lstat, mkdir, readFile, rename, rm, stat, unlink } from "node:fs/promises";
import process from "node:process";
import { dirname, resolve } from "node:path";
import {
  JsonControlPlanePersistence,
  type ControlPlaneFileAdapter
} from "./persistence";
import type { SpaceAuthorizationService } from "./authorization";
import type { SpaceRegistry } from "./spaces";
import type { InMemoryStore } from "./store";
import type { NativeControlAckState } from "./native-control-ack";
import {
  emptyTabCheckpointFile,
  validateTabCheckpointFile,
  type TabCheckpointFile
} from "./tab-checkpoints";

/** Local atomic file adapter for the standalone server's private state snapshot. */
export class AtomicControlPlaneFileAdapter implements ControlPlaneFileAdapter {
  async read(path: string): Promise<string | undefined> {
    try {
      return await readFile(path, "utf8");
    } catch (error) {
      if (errorCode(error) === "ENOENT") {
        return undefined;
      }
      throw error;
    }
  }

  async write(path: string, contents: string): Promise<void> {
    const directory = dirname(path);
    await mkdir(directory, { recursive: true, mode: 0o700 });
    const temporaryPath = path + "." + process.pid + "." + randomUUID() + ".tmp";
    try {
      const file = await open(temporaryPath, "wx", 0o600);
      try {
        await file.writeFile(contents, "utf8");
        await file.sync();
      } finally {
        await file.close();
      }
      await rename(temporaryPath, path);
      const directoryHandle = await open(directory, "r");
      try {
        await directoryHandle.sync();
      } finally {
        await directoryHandle.close();
      }
    } catch (error) {
      await rm(temporaryPath, { force: true }).catch(() => undefined);
      throw error;
    }
  }
}

/**
 * The process that holds the Linux writer lock of this state file, as its marker
 * says; undefined when nobody does.
 */
export async function stateFileHolder(path: string): Promise<number | undefined> {
  const raw = await readFile(resolve(path) + ".lock", "utf8").catch(() => undefined);
  const record = raw === undefined ? undefined : parseLockRecord(raw);
  if (record?.linux === undefined) return undefined;
  const bootId = (await readFile("/proc/sys/kernel/random/boot_id", "utf8")).trim();
  return record.linux.bootId === bootId && await linuxProcessStartTime(record.pid) === record.linux.startTime
    ? record.pid : undefined;
}

/**
 * A single-writer lease for the local validated JSON snapshot. On Linux the
 * kernel lock dies with the process. A compatible marker keeps pre-upgrade
 * processes out while retaining their existing recovery policy.
 */
export class LocalControlPlaneStateFile {
  readonly persistence: JsonControlPlanePersistence;
  private lockHandle: Awaited<ReturnType<typeof open>> | undefined;
  private kernelLock: Awaited<ReturnType<typeof open>> | undefined;
  private lockToken: string | undefined;
  private closed = false;
  private pendingSave: Promise<void> = Promise.resolve();
  private pendingAuxSave: Promise<void> = Promise.resolve();
  private readonly auxiliaryAdapter = new AtomicControlPlaneFileAdapter();

  private constructor(readonly path: string) {
    this.persistence = new JsonControlPlanePersistence(
      path,
      new AtomicControlPlaneFileAdapter()
    );
  }

  static async acquire(path: string): Promise<LocalControlPlaneStateFile> {
    const resolvedPath = resolve(path);
    const state = new LocalControlPlaneStateFile(resolvedPath);
    await state.acquireWriter();
    return state;
  }

  saveFrom(
    spaces: SpaceRegistry,
    authorization: SpaceAuthorizationService,
    store: InMemoryStore,
    nativeControl?: NativeControlAckState
  ): ReturnType<JsonControlPlanePersistence["saveFrom"]> {
    if (this.closed) {
      return Promise.reject(new Error("control_plane_state_file_closed"));
    }
    const save = this.persistence.saveFrom(spaces, authorization, store, nativeControl);
    this.pendingSave = save.then(() => undefined, () => undefined);
    return save;
  }

  async loadTabCheckpoints(): Promise<TabCheckpointFile> {
    if (this.closed) {
      throw new Error("control_plane_state_file_closed");
    }
    const raw = await this.auxiliaryAdapter.read(this.path + ".tabs.json");
    if (raw === undefined || raw.trim().length === 0) {
      return emptyTabCheckpointFile();
    }
    let parsed: unknown;
    try {
      parsed = JSON.parse(raw);
    } catch {
      throw new Error("standalone_tab_checkpoint_json_invalid");
    }
    return validateTabCheckpointFile(parsed);
  }

  saveTabCheckpoints(checkpoints: TabCheckpointFile): Promise<void> {
    if (this.closed) {
      throw new Error("control_plane_state_file_closed");
    }
    const validated = validateTabCheckpointFile(checkpoints);
    const save = this.pendingAuxSave.then(() => this.auxiliaryAdapter.write(
      this.path + ".tabs.json", JSON.stringify(validated, null, 2) + "\n"
    ));
    this.pendingAuxSave = save.then(() => undefined, () => undefined);
    return save;
  }

  async close(): Promise<void> {
    if (this.closed) {
      return;
    }
    this.closed = true;
    await this.pendingSave;
    await this.pendingAuxSave;
    const handle = this.lockHandle;
    const token = this.lockToken;
    this.lockHandle = undefined;
    this.lockToken = undefined;
    try {
      if (token !== undefined) {
        const raw = await readFile(this.path + ".lock", "utf8");
        const record = parseLockRecord(raw);
        if (record?.token === token && record.pid === process.pid) {
          await unlink(this.path + ".lock");
        }
      }
    } catch (error) {
      if (errorCode(error) !== "ENOENT") {
        throw error;
      }
    } finally {
      try {
        await handle?.close();
      } finally {
        await this.kernelLock?.close();
        this.kernelLock = undefined;
      }
    }
  }

  private async acquireWriter(): Promise<void> {
    const directory = dirname(this.path);
    await mkdir(directory, { recursive: true, mode: 0o700 });
    if (((await stat(directory)).mode & 0o022) !== 0) {
      throw new Error("control_plane_state_directory_group_or_world_writable");
    }
    const lockPath = this.path + ".lock";
    if (process.platform === "linux") {
      this.kernelLock = await lockLinuxState(this.path + ".flock");
      try {
        await this.acquireCompatibleLinuxMarker(lockPath);
      } catch (error) {
        await this.kernelLock.close();
        this.kernelLock = undefined;
        throw error;
      }
      return;
    }
    if (await this.createLock(lockPath)) {
      return;
    }

    const raw = await readFile(lockPath, "utf8").catch((error: unknown) => {
      if (errorCode(error) === "ENOENT") {
        return undefined;
      }
      throw error;
    });
    if (raw === undefined) {
      if (await this.createLock(lockPath)) {
        return;
      }
      throw new Error("control_plane_state_already_in_use");
    }

    const record = parseLockRecord(raw);
    if (record === undefined) {
      throw new Error("control_plane_state_lock_invalid_manual_recovery_required");
    }
    if (isProcessAlive(record.pid)) {
      throw new Error("control_plane_state_already_in_use");
    }
    throw new Error("control_plane_state_lock_stale_manual_recovery_required");
  }

  private async acquireCompatibleLinuxMarker(lockPath: string): Promise<void> {
    const bootId = (await readFile("/proc/sys/kernel/random/boot_id", "utf8")).trim();
    const ownStartTime = await linuxProcessStartTime(process.pid);
    if (!isUuid(bootId) || ownStartTime === undefined) {
      throw new Error("control_plane_state_lock_identity_unavailable");
    }
    const existingInfo = await lstat(lockPath).catch((error: unknown) => {
      if (errorCode(error) === "ENOENT") {
        return undefined;
      }
      throw error;
    });
    if (existingInfo !== undefined) {
      if (!existingInfo.isFile()) {
        throw new Error("control_plane_state_lock_invalid_manual_recovery_required");
      }
      // An older binary can release its marker without taking our kernel
      // lock. If it disappears here, the link below still arbitrates entry.
      const raw = await readFile(lockPath, "utf8").catch((error: unknown) => {
        if (errorCode(error) === "ENOENT") {
          return undefined;
        }
        throw error;
      });
      const existing = raw === undefined ? undefined : parseLockRecord(raw);
      if (raw !== undefined && existing === undefined) {
        throw new Error("control_plane_state_lock_invalid_manual_recovery_required");
      }
      if (existing !== undefined) {
        if (existing.linux === undefined) {
          if (isProcessAlive(existing.pid)) {
            throw new Error("control_plane_state_already_in_use");
          }
          throw new Error("control_plane_state_lock_stale_manual_recovery_required");
        }
        if (existing.linux.bootId === bootId &&
            await linuxProcessStartTime(existing.pid) === existing.linux.startTime) {
          throw new Error("control_plane_state_already_in_use");
        }
        await unlink(lockPath);
      }
    }

    const token = randomUUID();
    const temporaryPath = lockPath + "." + token + ".tmp";
    const handle = await open(temporaryPath, "wx", 0o600);
    try {
      await handle.writeFile(JSON.stringify({
        pid: process.pid,
        token,
        linux: { version: 1, bootId, startTime: ownStartTime }
      }) + "\n", "utf8");
      await handle.sync();
      // Publish a complete record without overwriting a legacy writer that
      // raced to create the marker after the old one was removed.
      await link(temporaryPath, lockPath).catch((error: unknown) => {
        if (errorCode(error) === "EEXIST") {
          throw new Error("control_plane_state_already_in_use");
        }
        throw error;
      });
      this.lockToken = token;
    } finally {
      await handle.close();
      await unlink(temporaryPath).catch(() => undefined);
    }
  }

  private async createLock(lockPath: string): Promise<boolean> {
    let handle: Awaited<ReturnType<typeof open>>;
    try {
      handle = await open(lockPath, "wx", 0o600);
    } catch (error) {
      if (errorCode(error) === "EEXIST") {
        return false;
      }
      throw error;
    }

    const token = randomUUID();
    try {
      await handle.writeFile(JSON.stringify({ pid: process.pid, token }) + "\n", "utf8");
      await handle.sync();
      this.lockHandle = handle;
      this.lockToken = token;
      return true;
    } catch (error) {
      await handle.close();
      await unlink(lockPath).catch(() => undefined);
      throw error;
    }
  }
}

interface Marker {
  pid: number;
  token: string;
  linux?: { version: 1; bootId: string; startTime: string };
}

function parseLockRecord(raw: string): Marker | undefined {
  try {
    const value: unknown = JSON.parse(raw);
    if (
      typeof value !== "object" || value === null ||
      !Number.isInteger((value as { pid?: unknown }).pid) ||
      (value as { pid: number }).pid <= 0 ||
      typeof (value as { token?: unknown }).token !== "string" ||
      (value as { token: string }).token.length === 0
    ) {
      return undefined;
    }
    const marker = value as Marker;
    if ("linux" in marker &&
        (typeof marker.linux !== "object" || marker.linux === null ||
          marker.linux.version !== 1 || !isUuid(marker.linux.bootId) ||
          typeof marker.linux.startTime !== "string" ||
          !/^[1-9][0-9]*$/.test(marker.linux.startTime) || !isUuid(marker.token))) {
      return undefined;
    }
    return marker;
  } catch {
    return undefined;
  }
}

function isUuid(value: unknown): value is string {
  return typeof value === "string" &&
    /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/.test(value);
}

async function linuxProcessStartTime(pid: number): Promise<string | undefined> {
  const raw = await readFile("/proc/" + pid + "/stat", "utf8").catch((error: unknown) => {
    if (errorCode(error) === "ENOENT" || errorCode(error) === "ESRCH") {
      return undefined;
    }
    throw error;
  });
  if (raw === undefined) {
    return undefined;
  }
  const endOfName = raw.lastIndexOf(")");
  const fields = raw.slice(endOfName + 2).split(" ");
  // The command (field 2) can contain spaces or parentheses. State is field
  // 3 and the start time is field 22 in procfs's stat format.
  const startTime = fields[19];
  if (endOfName === -1 || startTime === undefined || !/^[1-9][0-9]*$/.test(startTime)) {
    throw new Error("control_plane_state_lock_identity_unavailable");
  }
  return fields[0] === "Z" || fields[0] === "X" ? undefined : startTime;
}

async function lockLinuxState(path: string): Promise<Awaited<ReturnType<typeof open>>> {
  // Keep this inode across restarts. Unlinking it can let two processes lock
  // different files with the same path.
  const handle = await open(
    path,
    constants.O_CREAT | constants.O_RDONLY | constants.O_NOFOLLOW | constants.O_NONBLOCK,
    0o600
  );
  try {
    const info = await handle.stat();
    if (!info.isFile() || info.nlink !== 1 || info.uid !== process.getuid?.() ||
        (info.mode & 0o077) !== 0) {
      throw new Error("control_plane_state_kernel_lock_invalid");
    }
    const flock = await (linuxFlock ??= loadLinuxFlock());
    flock(handle.fd);
    return handle;
  } catch (error) {
    await handle.close();
    throw error;
  }
}

let linuxFlock: Promise<(fd: number) => void> | undefined;

async function loadLinuxFlock(): Promise<(fd: number) => void> {
  const { dlopen, FFIType, read } = await import("bun:ffi");
  const { symbols } = dlopen("libc.so.6", {
    flock: { args: [FFIType.int, FFIType.int], returns: FFIType.int },
    __errno_location: { args: [], returns: FFIType.ptr }
  });
  const lockExclusiveNonblocking = 2 | 4;
  return (fd: number) => {
    if (symbols.flock(fd, lockExclusiveNonblocking) === 0) {
      return;
    }
    const errnoPtr = symbols.__errno_location();
    const errno = errnoPtr === null ? undefined : read.i32(errnoPtr, 0);
    throw new Error(errno === 11
      ? "control_plane_state_already_in_use"
      : "control_plane_state_kernel_lock_failed");
  };
}

function isProcessAlive(pid: number): boolean {
  try {
    process.kill(pid, 0);
    return true;
  } catch (error) {
    return errorCode(error) !== "ESRCH";
  }
}

function errorCode(error: unknown): string | undefined {
  return typeof error === "object" && error !== null && "code" in error
    ? String(error.code)
    : undefined;
}
