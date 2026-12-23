// Update the worker inside one existing boat.dev sandbox in place. A rebuilt
// golden image only reaches new sandboxes. The browser profile and the rest of
// ~/state stay as they are.
//
//   BOAT_API_KEY_FILE=~/.boat-key bun infra/boat/update-worker.ts <sandbox-id> \
//     <full-40-char-commit>|--working-tree [--apply] [--start] [--keep-running]
//
// Without --apply it only reads and says what it would do. --start allows
// starting a stopped sandbox, which may cost money; a sandbox started here is
// stopped again at the end unless --keep-running is given. It never creates,
// deletes, resizes or snapshots a sandbox. The worker is replaced by a detached
// command inside the sandbox, so losing the connection does not interrupt the
// check or the rollback. Exit codes: 0 done, 1 failed (or
// rolled back), 2 usage, 3 the sandbox must be started first.
import { readFile } from "node:fs/promises";
import { fileURLToPath } from "node:url";
import { BoatHttpClient, READY_STATES, type BoatApi, type BoatCommandResult } from "../../packages/launcher/src/boat";

export type UpdateBoat = Pick<BoatApi, "get" | "resume" | "stop" | "run"> & Pick<BoatHttpClient, "exec">;

export interface UpdateOptions {
  boat: UpdateBoat;
  sandboxId: string;
  /** A full commit id, or "--working-tree". */
  revision: string;
  apply?: boolean;
  start?: boolean;
  keepRunning?: boolean;
  log?: (line: string) => void;
  /** The release as a .tar.gz; read from this checkout by default. */
  archive?: (revision: string) => Uint8Array;
  /** How long the new worker may take to answer. */
  healthSeconds?: number;
  sleep?: (ms: number) => Promise<unknown>;
  now?: () => Date;
  /** Checked between steps; the replacement itself is never interrupted. */
  signal?: AbortSignal;
}

/** The folders the worker needs; the two app manifests only satisfy the workspace list. */
const RELEASE_PATHS = ["package.json", "tsconfig.base.json", "tsconfig.json", "SKILL.md", "apps/site/package.json",
  "apps/cli/package.json", "packages", "services", "infra"];
const REPO = fileURLToPath(new URL("../..", import.meta.url));

export function releaseArchive(revision: string): Uint8Array {
  const tar = Bun.spawnSync(revision === "--working-tree"
    ? ["tar", "czf", "-", "--exclude=node_modules", "--exclude=*.local.md", "--exclude=.env*", ...RELEASE_PATHS]
    : ["git", "archive", "--format=tar.gz", revision, "--", ...RELEASE_PATHS], { cwd: REPO });
  if (tar.exitCode !== 0) throw new Error("could not pack the release: " + tar.stderr.toString().slice(-500));
  const names = Bun.spawnSync(["tar", "tzf", "-"], { stdin: tar.stdout }).stdout.toString().split("\n");
  for (const name of ["infra/boat/start-worker.sh", "infra/boat/worker-entry.ts", "services/control-plane/src/serve.ts", "SKILL.md"]) {
    if (!names.includes(name)) throw new Error("the release has no " + name);
  }
  return tar.stdout;
}

/** Returns the process exit code. */
export async function updateWorker(options: UpdateOptions): Promise<number> {
  const { boat, sandboxId: id, revision } = options;
  const log = options.log ?? console.log;
  const sleep = options.sleep ?? Bun.sleep;
  const apply = options.apply === true;
  if (!/^bx_[a-z0-9]{6,32}$/.test(id)) throw new Error("invalid_sandbox_id");
  if (revision !== "--working-tree" && !/^[0-9a-f]{40}$/.test(revision)) throw new Error("invalid_revision");
  const healthSeconds = options.healthSeconds ?? 90;
  const stamp = (options.now?.() ?? new Date()).toISOString().replace(/\D/g, "").slice(0, 17);
  const script = await readFile(new URL("update-worker-remote.sh", import.meta.url), "utf8");

  /** Run one mode of the sandbox script and collect its "cc:name=value" lines. */
  const remote = async (...args: string[]) => {
    const result = await boat.exec(id, { command: "bash -s -- " + args.join(" "), stdin: script, timeoutSeconds: 600 });
    const values: Record<string, string> = {};
    for (const match of result.stdout.matchAll(/^cc:([a-z_]+)=(.*)$/gm)) values[match[1]!] = match[2]!;
    return { ...result, values };
  };
  const failure = (what: string, result: BoatCommandResult & { values: Record<string, string> }) =>
    what + ": " + (result.values.error ?? "exit code " + result.exitCode) +
    (result.stderr ? "\n" + result.stderr.slice(-2000) : "");

  let sandbox = await boat.get(id);
  if (sandbox === undefined) {
    log("Sandbox " + id + " does not exist. Nothing was done.");
    return 1;
  }
  log("Sandbox " + id + " is " + sandbox.state + ".");
  log(apply ? "Mode: apply." : "Mode: dry run. Nothing will be changed. Add --apply to update.");
  // Pack first: a wrong commit must fail before a sandbox is started.
  const archive = (options.archive ?? releaseArchive)(revision);
  let started = false;
  let hadWorker = false;
  const stopIfStarted = async () => {
    if (!started) return;
    if (options.keepRunning) {
      log("The sandbox was started by this run and is left running (--keep-running). It may cost money until stopped.");
      return;
    }
    // Someone may have opened the cloud browser meanwhile; the launcher then stops it when idle.
    if (!hadWorker && (await remote("inspect").catch(() => undefined))?.values.running === "yes") {
      log("The launcher started the worker during this run, so the sandbox is in use and is left running.");
      return;
    }
    for (let attempt = 1; ; attempt += 1) {
      try {
        await boat.stop(id);
        log("Stopped the sandbox again, as it was before this run.");
        return;
      } catch (error) {
        if (attempt === 3) {
          log("WARNING: could not stop the sandbox this run started (" + String(error) + "). Stop it by hand; it may cost money.");
          return;
        }
        await sleep(3_000);
      }
    }
  };

  if (!READY_STATES.has(sandbox.state)) {
    if (sandbox.state !== "archived" && sandbox.state !== "error") {
      log("The sandbox is changing state. Run this again in a moment. Nothing was done.");
      return 1;
    }
    log("The sandbox must be started before it can be read or updated. Starting it may cost money.");
    if (!apply || !options.start) {
      log("It was not started. To start and update it, run with --apply --start.");
      return apply ? 3 : 0;
    }
  } else if (options.start) {
    log("The sandbox is already running, so --start does nothing.");
  }

  try {
    if (!READY_STATES.has(sandbox.state)) {
      log("Starting the sandbox (--start).");
      started = true;
      await boat.resume(id);
      for (let i = 0; !READY_STATES.has(sandbox?.state ?? ""); i += 1) {
        if (i >= 180) throw new Error("the sandbox did not become ready: " + sandbox?.state);
        await sleep(1_000);
        sandbox = await boat.get(id);
      }
    }

    options.signal?.throwIfAborted();
    const before = await remote("inspect");
    if (before.exitCode !== 0) throw new Error(failure("could not read the sandbox", before));
    const now = before.values;
    if (now.installed === undefined) throw new Error("boat returned no command output, so the sandbox cannot be read. Nothing was changed.");
    hadWorker = now.running === "yes";
    log("Worker: installed " + now.installed + ", revision " + now.revision + ", viewer commands " + now.viewer_commands +
      ", running " + now.running + ", healthy " + now.healthy + ". Profiles: " + now.profiles +
      ". Free disk: " + Math.round(Number(now.free_kb) / 1024) + " MiB.");
    if (now.installed !== "yes") {
      log("There is no worker in ~/cc to update. Nothing was changed.");
      return 1;
    }

    if (!apply) {
      log("Would send " + revision + " to ~/cc-new-<time>, run bun install there and try it with a temporary empty profile " +
        "and with a copy of the saved Space records.");
      log("Would move ~/cc to ~/cc-previous-<time> (kept) and the new release to ~/cc, and copy ~/state " +
        "(without caches) to ~/state-backup-<time> (kept).");
      log(now.running === "yes"
        ? "Would restart the worker (about a minute offline; the sandbox itself is not restarted), check /healthz, " +
          "and put the old worker back if the check fails."
        : "No worker is running, so none would be started here; the launcher starts it on next use.");
      return 0;
    }

    log("Sending the release (" + Math.round(archive.length / 1024) + " KiB).");
    const sent = await boat.exec(id, {
      command: "set -e; umask 077; d=\"$HOME/cc-new-" + stamp + "\"; mkdir \"$d\"; " +
        "base64 -d | tar xzf - -C \"$d\" || { rm -rf \"$d\"; exit 1; }; printf '%s\\n' " + (revision === "--working-tree" ? "working-tree" : revision) + " > \"$d/REVISION\"",
      stdin: Buffer.from(archive).toString("base64"),
      timeoutSeconds: 600
    });
    if (sent.exitCode !== 0) throw new Error("could not send the release; the worker is unchanged\n" + sent.stderr.slice(-2000));

    options.signal?.throwIfAborted();
    log("Installing and trying the new worker.");
    const prepared = await remote("prepare", stamp, String(healthSeconds));
    if (prepared.exitCode !== 0 || prepared.values.prepared !== "yes") {
      throw new Error(failure("the new release was not installed; the worker is unchanged", prepared));
    }

    options.signal?.throwIfAborted();
    log("Replacing the worker. Do not stop the sandbox now.");
    const swapScript = "\"$HOME/cc-update-" + stamp + ".sh\"";
    const placed = await boat.exec(id, { command: "umask 077; cat > " + swapScript, stdin: script, timeoutSeconds: 60 });
    if (placed.exitCode !== 0) throw new Error("could not send the update script; the worker is unchanged\n" + placed.stderr.slice(-2000));
    // Detached, as the launcher starts the worker: neither this connection nor
    // the command's time limit can end the swap or the new worker.
    const launch = await boat.run(id, {
      command: "bash " + swapScript + " swap " + [stamp, healthSeconds, id].join(" "), detached: true
    }).then(() => undefined, (error: unknown) => error);
    let swapped: Awaited<ReturnType<typeof remote>> | undefined;
    for (let i = 0, missing = 0; i < 600; i += 1) {
      await sleep(2_000);
      const answer = await remote("result", stamp).catch(() => undefined);
      if (answer?.values.finished === "yes") {
        swapped = answer;
        break;
      }
      if (answer?.values.started === "no" && (missing += 1) >= 15) {
        // Without the staged release a late start refuses to change anything.
        await boat.exec(id, { command: "rm -rf \"$HOME/cc-new-" + stamp + "\" " + swapScript, timeoutSeconds: 60 }).catch(() => undefined);
        throw new Error("the replacement did not start; the worker is unchanged" + (launch === undefined ? "" : ": " + String(launch)));
      }
    }
    if (swapped === undefined) {
      log("Lost contact while the worker was being replaced. The sandbox finishes or rolls back by itself; " +
        "see ~/cc-update-" + stamp + ".log there, or run again without --apply.");
      return 1;
    }
    const { result, backup, failed, state_backup: stateBackup } = swapped.values;
    if (backup) log("The old worker files are in " + backup + ".");
    if (stateBackup) log("A copy of the browser state from before the update is in " + stateBackup + ". It holds sign-ins; delete it when no longer needed.");
    if (result === "updated") {
      log("Updated. The new worker is healthy.");
      return 0;
    }
    if (result === "swapped") {
      log("Updated the files. No worker was running; the launcher starts the new one on next use. " +
        "It passed the trial run, but was not checked with the real profile.");
      return 0;
    }
    const why = swapped.values.reason ?? "the new worker failed its health check";
    if (result === "rolled_back") {
      log("Rolled back: " + why + ". The old worker is back and healthy. The failed release is in " + failed + ".");
    } else if (result === "rollback_unhealthy") {
      log("Rolled back: " + why + ". The old files are back, but the old worker does not answer yet. " +
        "See ~/state/worker.log in the sandbox; the launcher also restarts it on next use.");
    } else if (result === "rolled_back_files") {
      log("Rolled back: " + why + ". The old files are back; no worker was running.");
    } else {
      log(failure("The swap did not finish. Run again without --apply to see the state", swapped));
    }
    return 1;
  } finally {
    await stopIfStarted();
  }
}

if (import.meta.main) {
  const args = process.argv.slice(2);
  const flags = new Set(["--apply", "--start", "--keep-running"]);
  const [sandboxId, revision, ...extra] = args.filter((arg) => !flags.has(arg));
  const keyFile = process.env.BOAT_API_KEY_FILE;
  if (!sandboxId || !/^bx_[a-z0-9]{6,32}$/.test(sandboxId) || !revision || extra.length > 0 || !keyFile ||
    (revision !== "--working-tree" && !/^[0-9a-f]{40}$/.test(revision))) {
    console.error("usage: BOAT_API_KEY_FILE=<file> update-worker.ts <sandbox-id> <full-40-char-commit>|--working-tree" +
      " [--apply] [--start] [--keep-running]");
    process.exit(2);
  }
  const apiKey = (await readFile(keyFile, "utf8")).trim();
  const abort = new AbortController();
  for (const name of ["SIGINT", "SIGTERM"] as const) {
    process.on(name, () => {
      console.error("Stopping after the current step, then cleaning up. Please wait.");
      abort.abort(new Error("interrupted; the worker is unchanged"));
    });
  }
  process.exit(await updateWorker({
    signal: abort.signal,
    boat: new BoatHttpClient({ apiKey, timeoutMs: 660_000 }),
    sandboxId,
    revision,
    apply: args.includes("--apply"),
    start: args.includes("--start"),
    keepRunning: args.includes("--keep-running")
  }).catch((error: unknown) => {
    console.error(error instanceof Error ? error.message : String(error));
    return 1;
  }));
}
