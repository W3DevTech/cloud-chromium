import { spawn } from "node:child_process";
import { constants } from "node:fs";
import { access, lstat, open } from "node:fs/promises";
import { join } from "node:path";
import type { Readable, Writable } from "node:stream";
import process from "node:process";
import { fileURLToPath } from "node:url";
import { CLEAR_SINGLETONS_ARGUMENT } from "./chromium-guardian";

export interface GuardedChromiumProcess {
  kill(signal?: string): void;
  readonly exited: Promise<number>;
  /** With `devToolsPipe`: the browser reads `input` and writes `output`. */
  readonly devToolsPipe?: { input: Writable; output: Readable };
}

export interface GuardedChromiumOptions {
  /** Hand the browser two pipes for DevTools (handles 3 and 4) instead of a port. Linux only. */
  devToolsPipe?: boolean;
  /**
   * What `flock` starts, followed by the guardian's own arguments. A compiled
   * program has no script file and names itself and a hidden subcommand, which
   * calls `runChromiumGuardian`.
   */
  guardianCommand?: readonly string[];
  /**
   * Remove the `Singleton*` links a browser left in the profile before the next
   * one starts. They name the computer, so after a crash and a change of the
   * computer's name the profile would not open. Only done under the profile lock.
   */
  clearProfileSingletons?: boolean;
  /**
   * Start `flock` and the guardian in a process group of their own, so that a
   * signal to the caller's group, as Ctrl+C in a terminal sends, does not close
   * the browser while its tabs are being saved. They still stop when their input
   * closes, so a caller that dies is still cleaned up after.
   */
  ownProcessGroup?: boolean;
}

const lockFileName = ".cloud-chromium-writer.lock";
const conflictExit = 75;
const readyMessage = "chromium_worker_spawned\n";
const guardianPath = fileURLToPath(new URL("./posix-chromium-worker.ts", import.meta.url));

/** Acquire the profile lock before deleting discovery metadata or starting Chrome. */
export async function launchGuardedChromium(
  profilePath: string,
  useEphemeralPort: boolean,
  command: readonly string[],
  startupTimeoutMs: number,
  options: GuardedChromiumOptions = {}
): Promise<GuardedChromiumProcess> {
  if (process.platform !== "linux" && process.platform !== "darwin") {
    throw new Error("chromium_profile_guard_posix_required");
  }
  const pipe = options.devToolsPipe === true;
  // The macOS lock helper closes every handle but the standard three.
  if (pipe && process.platform !== "linux") {
    throw new Error("chromium_devtools_pipe_requires_linux");
  }
  const lockPath = join(profilePath, lockFileName);
  const directory = await lstat(profilePath);
  if (!directory.isDirectory() || directory.uid !== process.getuid?.() ||
      (directory.mode & 0o022) !== 0) {
    throw new Error("chromium_profile_guard_directory_not_private");
  }
  // Retain the inode across shutdowns. Unlinking an advisory lock allows two
  // processes to lock different files under the same name.
  const handle = await open(
    lockPath,
    constants.O_CREAT | constants.O_RDONLY | constants.O_NOFOLLOW | constants.O_NONBLOCK,
    0o600
  );
  try {
    const info = await handle.stat();
    if (!info.isFile() || info.nlink !== 1 || info.uid !== process.getuid?.() ||
        (info.mode & 0o077) !== 0) {
      throw new Error("chromium_profile_guard_lock_invalid");
    }
  } finally {
    await handle.close();
  }

  const mac = process.platform === "darwin";
  const executable = mac ? "/usr/bin/python3" : await findFlock();
  const lockArgs = mac
    ? ["-I", fileURLToPath(new URL("./macos-profile-lock.py", import.meta.url))]
    : ["--nonblock", "--conflict-exit-code", String(conflictExit)];
  const child = spawn(executable, [
    ...lockArgs, lockPath, ...(options.guardianCommand ?? [process.execPath, guardianPath]),
    ...(options.clearProfileSingletons ? [CLEAR_SINGLETONS_ARGUMENT] : []), profilePath,
    pipe ? "pipe" : useEphemeralPort ? "ephemeral" : "fixed", ...command
  ], {
    stdio: pipe ? ["pipe", "pipe", "ignore", "pipe", "pipe"] : ["pipe", "pipe", "ignore"],
    detached: options.ownProcessGroup === true
  });
  const stdin = child.stdin!;
  const stdout = child.stdout!;
  stdin.on("error", () => undefined);
  const devToolsPipe = pipe ? { input: child.stdio[3] as Writable, output: child.stdio[4] as Readable } : undefined;
  devToolsPipe?.input.on("error", () => undefined);
  devToolsPipe?.output.on("error", () => undefined);

  const exited = new Promise<number>((resolve) => {
    child.once("error", () => resolve(1));
    child.once("close", (code) => resolve(code ?? 1));
  });
  const stop = () => {
    // The guardian owns graceful termination and escalation. Killing flock
    // here could drop the lock before shutdown has finished.
    stdin.end();
  };
  try {
    await waitForSpawn(stdout, exited, startupTimeoutMs);
  } catch (error) {
    stop();
    throw error;
  }
  return { kill: stop, exited, ...(devToolsPipe === undefined ? {} : { devToolsPipe }) };
}

async function findFlock(): Promise<string> {
  for (const path of ["/usr/bin/flock", "/bin/flock"]) {
    if (await access(path, constants.X_OK).then(() => true, () => false)) {
      return path;
    }
  }
  throw new Error("chromium_profile_guard_flock_required");
}

async function waitForSpawn(
  output: NodeJS.ReadableStream,
  exited: Promise<number>,
  timeoutMs: number
): Promise<void> {
  let line = "";
  let timer: ReturnType<typeof setTimeout> | undefined;
  const spawned = new Promise<void>((resolve, reject) => {
    output.on("error", reject);
    output.on("data", (chunk) => {
      line += String(chunk);
      if (line === readyMessage) {
        resolve();
      } else if (!readyMessage.startsWith(line)) {
        reject(new Error("chromium_profile_guard_invalid_response"));
      }
    });
    timer = setTimeout(() => {
      reject(new Error("chromium_profile_guard_startup_timeout"));
    }, timeoutMs);
  });
  try {
    await Promise.race([spawned, exited.then((code) => {
      throw new Error(code === conflictExit
        ? "chromium_profile_writer_already_running"
        : "chromium_profile_guard_start_failed");
    })]);
  } finally {
    clearTimeout(timer);
  }
}
