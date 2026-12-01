// Executed while the launcher owns the profile lock. EOF on stdin means the
// control-plane process stopped or disappeared without running cleanup.
import { spawn } from "node:child_process";
import { readdir, readFile, unlink } from "node:fs/promises";
import { join } from "node:path";
import process from "node:process";

async function run(): Promise<number> {
  const [profilePath, portMode, executable, ...args] = process.argv.slice(2);
  if (!profilePath || !executable || (portMode !== "ephemeral" && portMode !== "fixed")) {
    return 1;
  }
  let requestStop!: () => void;
  const stopRequested = new Promise<void>((resolve) => { requestStop = resolve; });
  process.stdin.on("end", requestStop);
  process.stdin.on("error", requestStop);
  process.on("SIGTERM", requestStop);
  process.on("SIGINT", requestStop);
  process.stdin.resume();
  try {
    if (portMode === "ephemeral") {
      await unlink(join(profilePath, "DevToolsActivePort")).catch((error: unknown) => {
        if (errorCode(error) !== "ENOENT") {
          throw error;
        }
      });
    }
    if (process.stdin.readableEnded) {
      return 1;
    }

    const browser = spawn(executable, args, { detached: true, stdio: "ignore" });
    const exit = new Promise<number>((resolve) => {
      browser.once("error", () => resolve(1));
      browser.once("close", (code) => resolve(code ?? 1));
    });
    if (browser.pid === undefined) {
      return await exit;
    }
    const group = -browser.pid;
    browser.once("spawn", () => {
      process.stdout.write("chromium_worker_spawned\n", (error) => {
        if (error) {
          requestStop();
        }
      });
    });
    process.stdout.on("error", requestStop);
    const outcome = await Promise.race([exit, stopRequested.then(() => undefined)]);
    // The browser may have exited before its children. Drain the group
    // while the lock is still held so it cannot overlap another writer.
    await terminateGroup(group, exit);
    return outcome ?? await exit;
  } finally {
    process.stdin.pause();
  }
}

async function terminateGroup(group: number, exit: Promise<number>): Promise<void> {
  if (!signalGroup(group, "SIGTERM")) {
    return;
  }
  const deadline = Date.now() + 2_000;
  while (Date.now() < deadline) {
    if (!signalGroup(group, 0)) {
      return;
    }
    await new Promise<void>((resolve) => setTimeout(resolve, 50));
  }
  signalGroup(group, "SIGKILL");
  await exit;
  // SIGKILL delivery does not imply that all descendants have exited.
  // Zombies retain their process group until reaped but cannot write.
  while (await groupHasLiveProcesses(-group).catch(() => true)) {
    await new Promise<void>((resolve) => setTimeout(resolve, 50));
  }
}

async function groupHasLiveProcesses(group: number): Promise<boolean> {
  if (!signalGroup(-group, 0)) {
    return false;
  }
  if (process.platform === "darwin") {
    const probe = Bun.spawnSync(["/bin/ps", "-axo", "pgid=,stat="]);
    if (!probe.success) throw new Error("chromium_process_group_probe_failed");
    return probe.stdout.toString().trim().split("\n").some((line) => {
      const [pgid, state] = line.trim().split(/\s+/);
      return Number(pgid) === group && state !== undefined && !state.startsWith("Z");
    });
  }
  for (const entry of await readdir("/proc")) {
    if (!/^[0-9]+$/.test(entry)) {
      continue;
    }
    const stat = await readFile("/proc/" + entry + "/stat", "utf8").catch((error: unknown) => {
      if (errorCode(error) === "ENOENT" || errorCode(error) === "ESRCH") {
        return undefined;
      }
      throw error;
    });
    if (stat === undefined) {
      continue;
    }
    // /proc/PID/stat begins with the PID and a parenthesized command name.
    // The command name may contain spaces or closing parentheses.
    const [state, , pgid] = stat.slice(stat.lastIndexOf(")") + 2).split(" ", 3);
    if (Number(pgid) === group && state !== "Z" && state !== "X") {
      return true;
    }
  }
  return false;
}

function signalGroup(group: number, signal: NodeJS.Signals | 0): boolean {
  try {
    process.kill(group, signal);
    return true;
  } catch (error) {
    if (errorCode(error) === "ESRCH") {
      return false;
    }
    throw error;
  }
}

function errorCode(error: unknown): unknown {
  return typeof error === "object" && error !== null && "code" in error
    ? error.code
    : undefined;
}

process.exitCode = await run().catch(() => 1);
