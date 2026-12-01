import { spawn } from "node:child_process";
import { constants } from "node:fs";
import { access, lstat, open } from "node:fs/promises";
import { join } from "node:path";
import process from "node:process";
import { fileURLToPath } from "node:url";

export interface GuardedChromiumProcess {
  kill(signal?: string): void;
  readonly exited: Promise<number>;
}

const lockFileName = ".cloud-chromium-writer.lock";
const conflictExit = 75;
const readyMessage = "chromium_worker_spawned\n";
const guardianPath = fileURLToPath(new URL("./linux-chromium-worker.ts", import.meta.url));

/** Acquire the profile lock before deleting discovery metadata or starting Chrome. */
export async function launchGuardedChromium(
  profilePath: string,
  useEphemeralPort: boolean,
  command: readonly string[],
  startupTimeoutMs: number
): Promise<GuardedChromiumProcess> {
  if (process.platform !== "linux") {
    throw new Error("chromium_profile_guard_linux_required");
  }
  const executable = await findFlock();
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

  const child = spawn(executable, [
    "--nonblock", "--conflict-exit-code", String(conflictExit),
    lockPath, process.execPath, guardianPath, profilePath,
    useEphemeralPort ? "ephemeral" : "fixed", ...command
  ], { stdio: ["pipe", "pipe", "ignore"] });
  child.stdin.on("error", () => undefined);

  const exited = new Promise<number>((resolve) => {
    child.once("error", () => resolve(1));
    child.once("close", (code) => resolve(code ?? 1));
  });
  const stop = () => {
    // The guardian owns graceful termination and escalation. Killing flock
    // here could drop the lock before shutdown has finished.
    child.stdin.end();
  };
  try {
    await waitForSpawn(child.stdout, exited, startupTimeoutMs);
  } catch (error) {
    stop();
    throw error;
  }
  return { kill: stop, exited };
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
