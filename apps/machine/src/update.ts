/**
 * `cloudchromium update` (design section 3.6): downloads the newest release,
 * checks it, tries its browser, moves the `current` link to it, restarts the
 * service and puts the old release back if the new one does not answer. The old
 * release stays whole on disk until the new one runs, and an update that was cut
 * off before that is finished or undone by the next one.
 *
 * A copy in `/opt` is owned by root and is updated with `sudo`. Root then only
 * changes files; the browser is tried and the service restarted as the person.
 */
import { chmod, open, readdir, readFile, readlink, realpath, rename, rm, writeFile } from "node:fs/promises";
import { userInfo } from "node:os";
import { join } from "node:path";
import process from "node:process";
import { readMachineIdentity, stateFileHolder, tailscaleAddress } from "@cloud-chrome/control-plane";
import type { ServiceStatus } from "./admin";
import { browserStartProblem } from "./browser";
import { ask } from "./commands";
import { browserProblem } from "./computer";
import {
  installationOf, run, shellWord, systemctl, unitPath, unitSettings, userSystemd, usualUnitPath,
  switchCurrent, type Installation, type UserSystemd
} from "./host";
import type { ProgramContext } from "./program";
import {
  compareTags, fetchRelease, needsProgram, parseTag, placeRelease, readReleaseFile, stageRelease, textOf
} from "./release";
import { answersAs } from "./status";
import { laterTag, readKnownReleases, staleSentence } from "./update-check";

/** How long a restarted service gets to answer. */
const HEALTH_TIMEOUT_MS = 60_000;
/** It has to answer this long, or it is one that starts and dies. */
const STEADY_MS = 3_000;

export async function update(context: ProgramContext, requested?: string): Promise<number> {
  const { writeError, programPath, places } = context;
  const installation = programPath === undefined
    ? undefined : installationOf(programPath, context.environment, places);
  if (installation === undefined) {
    writeError("This copy was not installed by install.sh, so it does not update itself. " +
      "Update CloudChromium the way you installed it.");
    return 1;
  }
  let person: Person | undefined;
  if (installation.system) {
    person = sudoPerson(context);
    if (context.uid !== 0 || person === undefined) {
      writeError("This copy is installed for the whole computer, so an update needs sudo. " +
        "As the user whose computer this is, run:\n  sudo " +
        shellWord(join(installation.current, "cloudchromium")) + " update" +
        (requested === undefined ? "" : " --tag " + shellWord(requested)));
      return 1;
    }
  }
  if (readReleaseFile(installation.current) === undefined) {
    writeError("This copy does not say which release it is. Install it again with install.sh.");
    return 1;
  }

  const unlock = await lock(installation);
  try {
    const planned: Update = { context, person, installation };
    return await recover(planned) ?? await change(planned, requested);
  } finally {
    await unlock();
  }
}

interface Update {
  context: ProgramContext;
  /** Set for the copy in `/opt`: who ran `sudo`. */
  person: Person | undefined;
  installation: Installation;
}

/** Gets the release, tries it, switches to it and sees that the service runs with it. */
async function change(planned: Update, requested: string | undefined): Promise<number> {
  const { context, person, installation } = planned;
  const { write, writeError } = context;
  const current = readReleaseFile(installation.current)!.tag;
  const release = await fetchRelease(context.releases, requested);
  // What the service saw counts too. Root's copy in /opt has no state folder.
  const floor = laterTag(release.minimumTag, context.stateDirectory === ""
    ? undefined : (await readKnownReleases(join(context.stateDirectory, "update-check.json"))).minimumTag);
  const unsafe = (tag: string) => floor !== undefined && compareTags(tag, floor) < 0;
  if (unsafe(current)) {
    writeError("Release " + current + " is no longer safe to use: the oldest safe one is " + floor + ".");
  }
  const older = requested === undefined && compareTags(release.tag, current) < 0;
  if (release.tag === current || older) {
    write(older
      ? "Nothing was changed: this is " + current + ", newer than " + release.tag +
        ", the newest release on the releases page."
      : "Up to date: this is " + current + ".");
    const stale = staleSentence(release.tag, Date.now());
    if (stale !== undefined) write(stale);
    return 0;
  }
  needsProgram(release);
  if (unsafe(release.tag)) {
    writeError("Release " + release.tag + " is older than " + floor + " too, so it is not safe to use either.");
  }
  if (compareTags(release.tag, current) < 0) {
    write(release.tag + " is older than " + current + ". Going back to it because you named it.");
  }
  const service = await serviceFor(planned);
  if (service === undefined) return 1;

  const staged = await stageRelease(context.releases, release, installation.root, write);
  try {
    if (person !== undefined) await chmodTree(staged);
    const problem = await tryRelease(context, person, staged, release.tag);
    if (problem !== undefined) {
      writeError("Release " + release.tag + " does not start here, so " + current + " stays.\n" + problem);
      return 1;
    }
    await placeRelease(staged, installation.root, release.tag);
  } finally {
    await rm(staged, { recursive: true, force: true });
  }

  const failed = await uninterrupted(async () => {
    // Until the service has run with it, the next `update` knows to look.
    if (service === "unit") await writePending(installation, { from: current, to: release.tag });
    await switchCurrent(installation, release.tag);
    if (service !== "unit") return false;
    write("Restarting and checking the service. This takes up to a minute; let it finish.");
    if (await restart(planned, release.tag)) {
      await clearPending(installation);
      return false;
    }
    await goBack(planned, current, release.tag);
    return true;
  });
  if (failed) return 1;

  await prune(installation, [release.tag, current]);
  write("Updated from " + current + " to " + release.tag + ".");
  if (service === "manual") {
    write("A service you started with `cloudchromium serve` still runs the old release. " +
      "Run `cloudchromium stop`, then start it again.");
  }
  if (person !== undefined) {
    write("Other users of this computer who use this copy restart theirs: " +
      "`systemctl --user restart cloudchromium`.");
  }
  return 0;
}

// ---- an update that did not finish -------------------------------------------

/** Written before the switch and removed once the service has proved the new release. */
const PENDING = "update.pending";

interface Pending {
  from: string;
  to: string;
}

async function writePending(installation: Installation, pending: Pending): Promise<void> {
  const path = join(installation.root, PENDING);
  await writeFile(path + ".new", JSON.stringify(pending) + "\n", { mode: 0o644 });
  await rename(path + ".new", path);
}

async function readPending(installation: Installation): Promise<Pending | undefined> {
  try {
    const { from, to } = JSON.parse(await readFile(join(installation.root, PENDING), "utf8")) as Partial<Pending>;
    return typeof from === "string" && parseTag(from) && typeof to === "string" && parseTag(to)
      ? { from, to } : undefined;
  } catch {
    return undefined;
  }
}

function clearPending(installation: Installation): Promise<void> {
  return rm(join(installation.root, PENDING), { force: true });
}

/**
 * Finishes or undoes an update that was killed, or lost its computer, before it
 * had seen the service run. Undefined when an update can go on from here.
 */
async function recover(planned: Update): Promise<number | undefined> {
  const { context, installation } = planned;
  const { write, writeError } = context;
  const pending = await readPending(installation);
  if (pending === undefined) return undefined;
  const { from, to } = pending;
  const current = readReleaseFile(installation.current)?.tag;
  if (current !== from && current !== to) {
    await clearPending(installation);
    return undefined;
  }
  const service = await serviceFor(planned);
  if (service === undefined) return 1;
  write("The update from " + from + " to " + to + " did not finish.");

  return uninterrupted(async () => {
    // One started by hand is not ours to restart.
    const restarts = service !== "manual";
    if (restarts) write("Restarting and checking the service. This takes up to a minute; let it finish.");
    if (current === to) {
      if (!restarts || await restart(planned, to)) {
        await clearPending(installation);
        write(to + " is in use. That update is finished.");
        return undefined;
      }
      await goBack(planned, from, to);
      return 1;
    }
    // It stopped before the switch, or while going back.
    const back = !restarts || await restart(planned, from);
    await removeRelease(installation, to);
    await clearPending(installation);
    (back ? write : writeError)(from + " stays in use" + (back ? "" : ", but its service does not answer yet; " +
      "see `cloudchromium status`") + ". Run `update` again to try once more.");
    return 1;
  });
}

async function goBack(planned: Update, from: string, to: string): Promise<void> {
  const { context, installation } = planned;
  await switchCurrent(installation, from);
  const back = await restart(planned, from);
  await removeRelease(installation, to);
  await clearPending(installation);
  context.writeError("The service did not run with " + to + ", so " + from + " is in place again" +
    (back ? " and running." : ". It does not answer yet; see `cloudchromium status` and " +
      "`journalctl --user -u cloudchromium`."));
}

/** A Ctrl+C or a dropped connection must not leave a release in use that nothing has proved. */
async function uninterrupted<T>(work: () => Promise<T>): Promise<T> {
  const signals = ["SIGINT", "SIGTERM", "SIGHUP"] as const;
  const wait = () => undefined;
  for (const signal of signals) process.on(signal, wait);
  try {
    return await work();
  } finally {
    for (const signal of signals) process.off(signal, wait);
  }
}

// ---- the service ------------------------------------------------------------

/** `serviceState` as the person sees it; undefined, after saying why, when it cannot be restarted. */
async function serviceFor({ context, person, installation }: Update): Promise<string | undefined> {
  let service: string;
  if (person === undefined) {
    service = await serviceState(context);
  } else {
    const ran = await asPerson(context, person, [join(installation.current, "cloudchromium"), "__service-state"]);
    service = ran?.code === 0 ? ran.out.trim() : "";
  }
  if (service === "unit" || service === "manual" || service === "stopped") return service;
  context.writeError(service === "unreachable"
    ? "The service is set up, but this login cannot reach your systemd to restart it, as after `su`. " +
      "Sign in as this user directly, such as over SSH. Nothing was changed."
    : "The service of " + (person?.name ?? "this user") + " could not be checked, so nothing was changed. " +
      "As that user, see `cloudchromium status`.");
  return undefined;
}

/**
 * "unit": systemd runs it, or tried to. "manual": somebody runs `serve`.
 * "stopped": nothing to restart. "unreachable": there is a unit, but this login
 * cannot talk to systemd.
 */
export async function serviceState(context: ProgramContext): Promise<string> {
  const systemd = await userSystemd(context.environment, context.uid);
  if (systemd === undefined) {
    return await textOf(usualUnitPath(context.environment)) !== undefined ? "unreachable"
      : await stateFileHolder(join(context.stateDirectory, "state.json")) !== undefined ? "manual" : "stopped";
  }
  if (await textOf(unitPath(systemd.configHome)) !== undefined) {
    const state = (await systemctl(systemd, "is-active", "cloudchromium.service"))?.out.trim();
    // "failed" and "activating": it was meant to run.
    if (state === "active" || state === "activating" || state === "reloading" || state === "failed") return "unit";
  }
  return await stateFileHolder(join(context.stateDirectory, "state.json")) !== undefined ? "manual" : "stopped";
}

/** Restarts the unit and says whether the service of release `tag` then answers, and goes on answering. */
export async function restartService(context: ProgramContext, tag: string): Promise<boolean> {
  const systemd = await userSystemd(context.environment, context.uid);
  if (systemd === undefined) return false;
  // The unit says where the state is; this shell, under sudo, may not.
  const settings = unitSettings(unitPath(systemd.configHome));
  const stateDirectory = settings.XDG_STATE_HOME === undefined
    ? context.stateDirectory : join(settings.XDG_STATE_HOME, "cloudchromium-machine");
  await systemctl(systemd, "reset-failed", "cloudchromium.service");
  if ((await systemctl(systemd, "restart", "cloudchromium.service"))?.code !== 0) return false;

  const until = Date.now() + (context.healthTimeoutMs ?? HEALTH_TIMEOUT_MS);
  const steady = Math.min(STEADY_MS, (context.healthTimeoutMs ?? HEALTH_TIMEOUT_MS) / 4);
  let since: { pid: number; at: number } | undefined;
  while (Date.now() < until) {
    // A probe that fails is only a "not yet".
    const pid = await healthyPid({ ...context, stateDirectory }, systemd, tag).catch(() => undefined);
    if (pid === undefined) since = undefined;
    else if (since?.pid !== pid) since = { pid, at: Date.now() };
    else if (Date.now() - since.at >= steady) return true;
    await Bun.sleep(250);
  }
  return false;
}

async function healthyPid(context: ProgramContext, systemd: UserSystemd, tag: string): Promise<number | undefined> {
  const shown = await systemctl(systemd, "show", "--property=MainPID", "--value", "cloudchromium.service");
  const pid = Number(shown?.out.trim());
  if (!(shown?.code === 0 && pid > 0)) return undefined;
  let status: ServiceStatus | undefined;
  try {
    status = (await ask(context, { op: "status" }))?.status;
  } catch (error) {
    // A newer service with another control protocol answered: it runs.
    return error instanceof Error && error.message.includes("another version") ? pid : undefined;
  }
  if (status === undefined || status.pid !== pid || status.version !== tag) return undefined;
  if (status.address !== undefined) {
    return await answersAs(status.address.host, status.address.port, status.machineId) ? pid : undefined;
  }
  // Without an address it can only wait for Tailscale. With one it has to listen.
  // A Tailscale that does not answer gives no address, as for the service itself.
  const address = await Promise.resolve()
    .then(context.machine?.listenAddress ?? (() => tailscaleAddress(context.runTailscale))).catch(() => undefined);
  const known = readMachineIdentity(join(context.stateDirectory, "machine.json"));
  return address === undefined || known?.port === undefined ? pid : undefined;
}

async function restart({ context, person, installation }: Update, tag: string): Promise<boolean> {
  if (person === undefined) return restartService(context, tag).catch(() => false);
  const ran = await asPerson(context, person,
    [join(installation.current, "cloudchromium"), "__restart", tag], 180_000);
  return ran?.code === 0;
}

// ---- the new release --------------------------------------------------------

/** Runs the new program and browser before anything changes. */
async function tryRelease(
  context: ProgramContext, person: Person | undefined, staged: string, tag: string
): Promise<string | undefined> {
  const program = join(staged, "cloudchromium");
  const said = person === undefined
    ? await run([program, "version"], context.environment) : await asPerson(context, person, [program, "version"]);
  if (said?.code !== 0 || said.out.trim() !== tag) return "Its `cloudchromium` program does not run.";
  if (person !== undefined) {
    const tried = await asPerson(context, person, [program, "__browser-check"], 90_000);
    return tried?.code === 0 ? undefined : tried?.out.trim() || "Its browser does not start.";
  }
  const browser = join(staged, "CloudChromium");
  const problem = await browserStartProblem(browser, context.machine?.noSandbox);
  // The fuller words, which name libraries and the command to run.
  return problem === undefined ? undefined : await browserProblem(context, browser) ?? problem;
}

// ---- root and the person ----------------------------------------------------

export interface Person {
  uid: number;
  name: string;
}

/** Who ran `sudo`. */
export function sudoPerson(context: ProgramContext): Person | undefined {
  const uid = Number(context.environment.SUDO_UID);
  const name = context.environment.SUDO_USER;
  return Number.isInteger(uid) && uid > 0 && name !== undefined && /^[a-z_][\w.-]*\$?$/i.test(name)
    ? { uid, name } : undefined;
}

/** Runs a program as that person, with their folders and not root's. */
function asPerson(context: ProgramContext, person: Person, argv: string[], timeoutMs?: number) {
  return run([
    "runuser", "-u", person.name, "--", "env",
    "-u", "XDG_STATE_HOME", "-u", "XDG_DATA_HOME", "-u", "XDG_CONFIG_HOME",
    "XDG_RUNTIME_DIR=/run/user/" + person.uid, ...argv
  ], context.environment, timeoutMs, true);
}

/** Readable by everyone and writable by root alone, whatever the archive said. */
export async function chmodTree(folder: string): Promise<void> {
  await chmod(folder, 0o755);
  for (const entry of await readdir(folder, { withFileTypes: true })) {
    const path = join(folder, entry.name);
    if (entry.isDirectory()) await chmodTree(path);
    else if (entry.isFile()) await chmod(path, (await Bun.file(path).stat()).mode & 0o111 ? 0o755 : 0o644);
  }
}

// ---- the folder -------------------------------------------------------------

/** When a process started, which tells it from a later one with its number; undefined when it is gone. */
export async function startedAt(pid: number): Promise<string | undefined> {
  const stat = await textOf("/proc/" + pid + "/stat");
  // Field 22, counted after the name, which may hold spaces.
  return stat?.slice(stat.lastIndexOf(")") + 2).split(" ")[19];
}

/** One update at a time. */
export async function lock(installation: Installation): Promise<() => Promise<void>> {
  const path = join(installation.root, "update.lock");
  for (let attempt = 0; attempt < 2; attempt += 1) {
    try {
      const file = await open(path, "wx", 0o644);
      await file.write(process.pid + " " + await startedAt(process.pid));
      await file.close();
      return () => rm(path, { force: true });
    } catch (error) {
      if ((error as NodeJS.ErrnoException).code !== "EEXIST") throw error;
      const [pid, started] = (await textOf(path) ?? "").split(" ");
      if (started !== undefined && started === await startedAt(Number(pid))) break;
      await rm(path, { force: true });
    }
  }
  throw new Error("Another update or install of " + userInfo().username + " is running. " +
    "If none is, delete " + path + ".");
}

/** Whether another process still runs a program of that folder. Root sees every user's. */
async function inUse(folder: string): Promise<boolean> {
  const inside = await realpath(folder).catch(() => folder) + "/";
  for (const pid of await readdir("/proc")) {
    if (!/^\d+$/.test(pid) || Number(pid) === process.pid) continue;
    if ((await readlink("/proc/" + pid + "/exe").catch(() => "")).startsWith(inside)) return true;
  }
  return false;
}

/** A release that something still runs stays: its new browsers and guardians start from it. */
async function removeRelease(installation: Installation, name: string): Promise<void> {
  const folder = join(installation.root, "releases", name);
  if (!await inUse(folder)) await rm(folder, { recursive: true, force: true });
}

/** Keeps the release in use, the one before it and any that still runs. */
async function prune(installation: Installation, keep: string[]): Promise<void> {
  const releases = join(installation.root, "releases");
  for (const name of await readdir(releases).catch(() => [] as string[])) {
    if (!keep.includes(name)) await removeRelease(installation, name);
  }
  await rm(join(installation.root, "download"), { recursive: true, force: true });
}
