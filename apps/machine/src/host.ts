/**
 * The computer around the program: where it is installed, the systemd user
 * service that keeps it running, and the other programs that are asked.
 */
import { spawn } from "node:child_process";
import { readFileSync, realpathSync } from "node:fs";
import { lstat, mkdir, readlink, rename, rm, symlink, writeFile } from "node:fs/promises";
import { basename, dirname, join } from "node:path";
import { ownFolder } from "./locations";

/** The system's own places. Tests pass their own. */
export interface Places {
  /** Where `system-install` puts CloudChromium, owned by root. */
  systemDirectory: string;
  appArmorProfile: string;
  /** Exists while systemd runs this computer. */
  systemdDirectory: string;
  /** "1" where Ubuntu refuses the sandbox of programs it does not know. */
  userNamespaceRestriction: string;
  osRelease: string;
  /** Debian's older switch for user namespaces; "0" when they are off. */
  userNamespaceSwitch: string;
}

export const PLACES: Places = {
  systemDirectory: "/opt/cloudchromium",
  appArmorProfile: "/etc/apparmor.d/cloudchromium-machine",
  systemdDirectory: "/run/systemd/system",
  userNamespaceRestriction: "/proc/sys/kernel/apparmor_restrict_unprivileged_userns",
  osRelease: "/etc/os-release",
  userNamespaceSwitch: "/proc/sys/kernel/unprivileged_userns_clone"
};

export const UNIT_NAME = "cloudchromium.service";

type Environment = Record<string, string | undefined>;

// ---- other programs ---------------------------------------------------------

export interface Ran {
  code: number;
  out: string;
  err: string;
}

/**
 * Undefined when there is no such program on the path. A `detached` one gets no
 * Ctrl+C or hangup of this terminal, so that a restart is not cut off halfway.
 */
export async function run(
  argv: readonly string[], environment: Environment, timeoutMs = 30_000, detached = false
): Promise<Ran | undefined> {
  const env = Object.fromEntries(Object.entries(environment).filter((entry) => entry[1] !== undefined)) as
    Record<string, string>;
  const program = argv[0]!.includes("/") ? argv[0]! : Bun.which(argv[0]!, { PATH: env.PATH ?? "" });
  if (program === null) return undefined;
  return new Promise((resolve) => {
    const child = spawn(program, argv.slice(1), { env, detached, stdio: ["ignore", "pipe", "pipe"] });
    let out = "";
    let err = "";
    child.stdout.on("data", (chunk) => { if (out.length < 262_144) out += String(chunk); });
    child.stderr.on("data", (chunk) => { if (err.length < 65_536) err += String(chunk); });
    const timer = setTimeout(() => child.kill("SIGKILL"), timeoutMs);
    const done = (code: number) => {
      clearTimeout(timer);
      resolve({ code, out, err });
    };
    child.once("error", () => done(127));
    child.once("close", (code) => done(code ?? 124));
  });
}

/** A path as it can be pasted into a shell. */
export function shellWord(value: string): string {
  return /^[\w/.@%+=:,-]+$/.test(value) ? value : "'" + value.replaceAll("'", "'\\''") + "'";
}

// ---- the installation -------------------------------------------------------

/** `~/.local/share/cloudchromium`, or under `XDG_DATA_HOME`. */
export function userRoot(environment: Environment): string | undefined {
  const data = environment.XDG_DATA_HOME?.startsWith("/") ? environment.XDG_DATA_HOME
    : environment.HOME ? join(environment.HOME, ".local", "share") : undefined;
  return data === undefined ? undefined : join(data, "cloudchromium");
}

/**
 * A copy put there by `install.sh`, `update` or `system-install`:
 * `<root>/releases/<tag>/` with `<root>/current` pointing at the one in use.
 */
export interface Installation {
  /** For all of the computer in `/opt`, else for this user. */
  system: boolean;
  root: string;
  /** The link that always names the release in use. */
  current: string;
}

export function installationAt(root: string, system: boolean): Installation {
  return { system, root, current: join(root, "current") };
}

/** The installation the program at `program` belongs to, if it belongs to one. */
export function installationOf(
  program: string, environment: Environment, places: Places
): Installation | undefined {
  const releases = dirname(dirname(real(program)));
  if (basename(releases) !== "releases") return undefined;
  const root = dirname(releases);
  if (root === real(places.systemDirectory)) return installationAt(places.systemDirectory, true);
  const own = userRoot(environment);
  return own !== undefined && root === real(own) ? installationAt(own, false) : undefined;
}

function real(path: string): string {
  try {
    return realpathSync(path);
  } catch {
    return path;
  }
}

/** Points a link somewhere else in one step, so that there is always a whole one. */
export async function replaceLink(link: string, target: string): Promise<void> {
  const temporary = link + ".new";
  await rm(temporary, { force: true });
  await symlink(target, temporary);
  await rename(temporary, link);
}

export function switchCurrent(installation: Installation, tag: string): Promise<void> {
  return replaceLink(installation.current, join("releases", tag));
}

export function commandLink(environment: Environment): string | undefined {
  return environment.HOME ? join(environment.HOME, ".local", "bin", "cloudchromium") : undefined;
}

/** Whether a link's target belongs to an installation of CloudChromium: the person's own, or in `/opt`. */
export function installedTarget(target: string, environment: Environment, places: Places): boolean {
  return [userRoot(environment), places.systemDirectory]
    .some((root) => root !== undefined && target.startsWith(root + "/"));
}

/**
 * Makes `~/.local/bin/cloudchromium` name the installed program. False when a
 * file or a link of the person's own is in the way, which is left alone.
 */
export async function linkCommand(environment: Environment, program: string, places: Places): Promise<boolean> {
  const link = commandLink(environment);
  if (link === undefined) return false;
  const there = await lstat(link).catch(() => undefined);
  if (there !== undefined &&
      !(there.isSymbolicLink() && installedTarget(await readlink(link), environment, places))) {
    return false;
  }
  await mkdir(dirname(link), { recursive: true });
  await replaceLink(link, program);
  return true;
}

// ---- the systemd user service -----------------------------------------------

export interface UserSystemd {
  /** What `systemctl --user` needs; after `su` the shell lacks the variable. */
  environment: Environment;
  /** The service manager's configuration folder. */
  configHome: string;
}

/** `su` can keep the other user's variables, which lead to a systemd that refuses this one. */
export function withRuntimeDirectory(environment: Environment, uid: number, runUserRoot = "/run/user"): Environment {
  const given = environment.XDG_RUNTIME_DIR;
  if (given && ownFolder(given, uid)) return environment;
  const env = { ...environment };
  if (given) {
    delete env.XDG_RUNTIME_DIR;
    delete env.DBUS_SESSION_BUS_ADDRESS;
  }
  const usual = join(runUserRoot, String(uid));
  if (ownFolder(usual, uid)) env.XDG_RUNTIME_DIR = usual;
  return env;
}

/** Undefined when this login cannot reach a systemd of its own. */
export async function userSystemd(environment: Environment, uid: number): Promise<UserSystemd | undefined> {
  const env = withRuntimeDirectory(environment, uid);
  const shown = await run(["systemctl", "--user", "show-environment"], env);
  if (shown?.code !== 0) return undefined;
  const configured = /^XDG_CONFIG_HOME=(\/.*)$/m.exec(shown.out)?.[1];
  return { environment: env, configHome: configured ?? join(environment.HOME ?? "/", ".config") };
}

export function unitPath(configHome: string): string {
  return join(configHome, "systemd", "user", UNIT_NAME);
}

/** Where the unit is without asking systemd, which `status` and `update` may not reach. */
export function usualUnitPath(environment: Environment): string {
  return unitPath(environment.XDG_CONFIG_HOME?.startsWith("/")
    ? environment.XDG_CONFIG_HOME : join(environment.HOME ?? "/", ".config"));
}

export function systemctl(systemd: UserSystemd, ...args: string[]): Promise<Ran | undefined> {
  return run(["systemctl", "--user", ...args], systemd.environment, 90_000, true);
}

/** A word of a unit file, quoted as systemd reads it. */
function quoted(value: string): string {
  if (/[\n\r]/.test(value)) throw new Error("A path with a line break cannot be given to systemd: " + value);
  return "\"" + value.replaceAll("\\", "\\\\").replaceAll("\"", "\\\"").replaceAll("%", "%%") + "\"";
}

const UNIT_FIRST_LINE = "# Written by `cloudchromium setup`";

/** A unit without this line is the person's own, which is neither replaced nor removed. */
export function writtenBySetup(unit: string): boolean {
  return unit.startsWith(UNIT_FIRST_LINE);
}

export function unitText(program: string, settings: Record<string, string>): string {
  return [
    UNIT_FIRST_LINE + ", which writes it again each time it runs.",
    "[Unit]",
    "Description=CloudChromium for your paired browsers",
    "StartLimitIntervalSec=300",
    "StartLimitBurst=10",
    "",
    "[Service]",
    // systemd reads `$` as a variable in the arguments only, never in the program's path.
    "ExecStart=" + quoted(program) + " serve",
    "Restart=on-failure",
    "RestartSec=5",
    // A stop signals only the service, so that it can save the tabs before its browsers go.
    "KillMode=mixed",
    "TimeoutStopSec=30",
    "UMask=0077",
    ...Object.entries(settings).map(([name, value]) => "Environment=" + quoted(name + "=" + value)),
    "",
    "[Install]",
    "WantedBy=default.target",
    ""
  ].join("\n");
}

/** The settings the unit gives the service, so that other callers look in the same places. */
export function unitSettings(path: string): Record<string, string> {
  let text: string;
  try {
    text = readFileSync(path, "utf8");
  } catch {
    return {};
  }
  const settings: Record<string, string> = {};
  for (const [, inside] of text.matchAll(/^Environment="((?:[^"\\]|\\.)*)"$/gm)) {
    const plain = inside!.replaceAll("%%", "%").replace(/\\(.)/g, "$1");
    const equals = plain.indexOf("=");
    if (equals > 0) settings[plain.slice(0, equals)] = plain.slice(equals + 1);
  }
  return settings;
}

export async function writeUnit(path: string, text: string): Promise<void> {
  await mkdir(dirname(path), { recursive: true });
  await writeFile(path, text, { mode: 0o644 });
}

// ---- lingering --------------------------------------------------------------

/** Whether this user's services run before anyone signs in. Undefined when systemd does not say. */
export async function lingering(environment: Environment, uid: number): Promise<boolean | undefined> {
  const shown = await run(["loginctl", "show-user", String(uid), "--property=Linger", "--value"], environment);
  const value = shown?.out.trim();
  return shown?.code === 0 && (value === "yes" || value === "no") ? value === "yes" : undefined;
}
