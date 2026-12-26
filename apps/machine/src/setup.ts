/**
 * `cloudchromium setup` (design section 3.6): six checks in order, then a
 * pairing link. It stops at the first thing that is not right and says what to
 * run; what it changes itself, it says. Running it again is safe.
 */
import { createServer } from "node:net";
import { userInfo } from "node:os";
import { dirname, join, resolve } from "node:path";
import process from "node:process";
import { MACHINE_DEFAULT_PORT } from "@cloud-chrome/contracts";
import { readMachineIdentity, tailscaleAddress } from "@cloud-chrome/control-plane";
import type { ServiceStatus } from "./admin";
import { browserPath, flockPath, programVersion } from "./browser";
import { ask, pair } from "./commands";
import { browserProblem } from "./computer";
import {
  commandLink, installationOf, linkCommand, lingering, run, shellWord, systemctl, unitPath, unitText,
  userSystemd, writeUnit, writtenBySetup, type Installation, type UserSystemd
} from "./host";
import { socketPath } from "./locations";
import type { ProgramContext } from "./program";
import { textOf } from "./release";
import { listeningCheck, tailscaleChecks } from "./status";

/** How long the service gets to start and to listen. */
const START_TIMEOUT_MS = 30_000;
const PORTS_TRIED = 20;

/** A check that did not pass: what setup says before it stops. */
class Fix extends Error {}

export async function setup(context: ProgramContext): Promise<number> {
  const { write, writeError, programPath } = context;
  if (programPath === undefined) {
    writeError("`setup` needs the compiled program. From source, run `cloudchromium serve`.");
    return 1;
  }
  const ok = (text: string) => write("  ok    " + text);
  const installation = installationOf(programPath, context.environment, context.places);
  // The link that always names the release in use, so that updates need no new unit.
  const program = installation === undefined ? programPath : join(installation.current, "cloudchromium");
  write("Setting up this computer for your paired browsers.");
  write("");
  try {
    const browser = context.machine?.chromeBinary ??
      (installation === undefined ? browserPath(context.environment, programPath)
        : join(installation.current, "CloudChromium"));

    const systemd = await checkSystem(context);
    ok("Linux x64 with systemd and flock");

    const problem = await browserProblem(context, browser);
    if (problem !== undefined) throw new Fix(problem);
    const version = await programVersion(browser);
    ok("CloudChromium " + version + " starts without a window, with its sandbox on");

    const tailscale = await tailscaleChecks(context.runTailscale, context.machine?.listenAddress);
    // Without firewall handling a computer with no firewall of its own still works, so that one only warns.
    for (const check of tailscale.checks) {
      if (check.ok) ok(check.text);
      else if (tailscale.address === undefined || check.text.includes("shields-up")) throw new Fix(check.text);
      else write("  note  " + check.text);
    }

    let running = (await ask(context, { op: "status" }))?.status;
    ok(await checkPort(context, running));

    running = await installService(context, systemd, { program, browser, version, running });
    ok("The service is installed and running");
    const linger = await ensureLinger(context);
    noteLongSocketPath(context);

    const address = running.address ?? (await waitFor(context, (status) => status.address !== undefined))?.address;
    if (address === undefined) {
      throw new Fix("The service is not listening yet. Run `cloudchromium status`, which says why.");
    }
    const listening = await listeningCheck({ ...running, address }, tailscale.address);
    if (!listening.ok) throw new Fix(listening.text);
    ok(listening.text);

    write("");
    await linkAndSay(context, installation);
    if (!linger.ok) write(linger.text);
  } catch (error) {
    if (!(error instanceof Fix)) throw error;
    write("  FIX   " + error.message);
    write("");
    write("Then run `" + shellWord(program) + " setup` again.");
    return 1;
  }
  return pair(context);
}

async function checkSystem(context: ProgramContext): Promise<UserSystemd> {
  if (process.platform !== "linux" || process.arch !== "x64") {
    throw new Fix("This computer is not Linux x64, the only kind CloudChromium can be paired on.");
  }
  if (await flockPath() === undefined) throw new Fix("`flock` is missing. Install the util-linux package.");
  const marker = context.places.systemdDirectory;
  if (!await Bun.file(marker).stat().then((info) => info.isDirectory(), () => false)) {
    throw new Fix("This computer does not run systemd. Run `cloudchromium serve` instead, " +
      "and keep it running your own way.");
  }
  const systemd = await userSystemd(context.environment, context.uid);
  if (systemd === undefined) {
    throw new Fix("This login cannot reach your systemd, as after `su`. Sign in as this user directly, " +
      "such as over SSH, or run:\n          sudo loginctl enable-linger " + userName(context));
  }
  return systemd;
}

/** The service keeps the port it once used; a new one takes the first free port from 7843 up. */
async function checkPort(context: ProgramContext, running: ServiceStatus | undefined): Promise<string> {
  if (running !== undefined) {
    return running.address === undefined ? "The service already runs" :
      "The service already runs at " + running.address.host + ":" + running.address.port;
  }
  const host = await (context.machine?.listenAddress ?? (() => tailscaleAddress(context.runTailscale)))();
  if (host === undefined) throw new Fix("Tailscale has no IPv4 address for this computer yet.");
  const kept = readMachineIdentity(join(context.stateDirectory, "machine.json"))?.port;
  const first = context.machine?.port ?? MACHINE_DEFAULT_PORT;
  if (kept !== undefined) {
    if (await isFree(host, kept)) return "Port " + kept + " is free";
    throw new Fix("Port " + kept + ", which your paired browsers use, is taken by another program. " +
      "Stop that program. To see it:\n          sudo ss -ltnp 'sport = :" + kept + "'");
  }
  for (let port = first; port < first + PORTS_TRIED; port += 1) {
    if (await isFree(host, port)) return port === 0 ? "A port is free" : "Port " + port + " is free";
  }
  throw new Fix("Ports " + first + " to " + (first + PORTS_TRIED - 1) + " are all taken. Stop a program that uses one.");
}

function isFree(host: string, port: number): Promise<boolean> {
  return new Promise((done) => {
    const server = createServer();
    server.once("error", () => done(false));
    server.listen({ host, port, exclusive: true }, () => server.close(() => done(true)));
  });
}

interface Service {
  program: string;
  browser: string;
  version: string;
  running: ServiceStatus | undefined;
}

async function installService(
  context: ProgramContext, systemd: UserSystemd, service: Service
): Promise<ServiceStatus> {
  const { running } = service;
  if (running !== undefined && running.pid !== await mainPid(systemd)) {
    throw new Fix("A service you started with `cloudchromium serve` is running. Stop it with:\n" +
      "          cloudchromium stop");
  }
  const path = unitPath(systemd.configHome);
  const text = unitText(service.program, await unitEnvironment(context));
  const before = await textOf(path);
  if (before !== undefined && !writtenBySetup(before)) {
    throw new Fix("There is a " + path + " that `setup` did not write, so it stays as it is. " +
      "Move it away, or keep running the service your own way.");
  }
  const changed = before !== text;
  if (changed) {
    await writeUnit(path, text);
    context.write("  ->    Wrote " + path);
  }
  await required(context, systemd, "daemon-reload");
  await required(context, systemd, "enable", "cloudchromium.service");
  const active = (await systemctl(systemd, "is-active", "cloudchromium.service"))?.code === 0;
  if (!active || changed || running === undefined || running.version !== service.version) {
    await systemctl(systemd, "reset-failed", "cloudchromium.service");
    await required(context, systemd, "restart", "cloudchromium.service");
  }
  const started = await waitFor(context, async (status) =>
    status.version === service.version && status.pid === await mainPid(systemd));
  if (started === undefined) {
    throw new Fix("The service did not start. Its log says why:\n          journalctl --user -u cloudchromium\n" +
      "          " + join(context.stateDirectory, "log"));
  }
  return started;
}

/** What the service needs to find the same things this shell finds. */
async function unitEnvironment(context: ProgramContext): Promise<Record<string, string>> {
  const { environment } = context;
  const tailscale = Bun.which("tailscale", { PATH: environment.PATH ?? "" });
  const path = [...new Set([
    ...(tailscale === null ? [] : [dirname(tailscale)]), "/usr/local/bin", "/usr/bin", "/bin"
  ])].join(":");
  return {
    PATH: path,
    ...(environment.XDG_STATE_HOME?.startsWith("/") ? { XDG_STATE_HOME: environment.XDG_STATE_HOME } : {}),
    ...(environment.CLOUD_CHROME_CHROME_BINARY
      ? { CLOUD_CHROME_CHROME_BINARY: resolve(environment.CLOUD_CHROME_CHROME_BINARY) } : {})
  };
}

async function mainPid(systemd: UserSystemd): Promise<number | undefined> {
  const shown = await systemctl(systemd, "show", "--property=MainPID", "--value", "cloudchromium.service");
  const pid = Number(shown?.out.trim());
  return shown?.code === 0 && pid > 0 ? pid : undefined;
}

async function required(context: ProgramContext, systemd: UserSystemd, ...args: string[]): Promise<void> {
  const done = await systemctl(systemd, ...args);
  if (done?.code === 0) return;
  throw new Fix("`systemctl --user " + args.join(" ") + "` failed: " + (done?.err.trim().split("\n")[0] ?? "") +
    "\n          journalctl --user -u cloudchromium");
}

/** The running service once it answers as wanted; undefined after the time limit. */
async function waitFor(
  context: ProgramContext, wanted: (status: ServiceStatus) => boolean | Promise<boolean>
): Promise<ServiceStatus | undefined> {
  const until = Date.now() + (context.healthTimeoutMs ?? START_TIMEOUT_MS);
  for (;;) {
    // A service that is just starting holds the state before it opens its socket.
    const status = await ask(context, { op: "status" }).then((reply) => reply?.status, () => undefined);
    if (status !== undefined && await wanted(status)) return status;
    if (Date.now() >= until) return undefined;
    await Bun.sleep(250);
  }
}

function userName(context: ProgramContext): string {
  return context.environment.USER || userInfo().username;
}

async function ensureLinger(context: ProgramContext): Promise<{ ok: boolean; text: string }> {
  const { environment, uid, write } = context;
  if (await lingering(environment, uid)) {
    write("  ok    It starts after a restart, before you sign in");
    return { ok: true, text: "" };
  }
  write("  ->    Turning on lingering, so that it runs before you sign in: loginctl enable-linger");
  const enabled = await run(["loginctl", "enable-linger"], environment);
  if (enabled?.code === 0 && await lingering(environment, uid) !== false) {
    write("  ok    It starts after a restart, before you sign in");
    return { ok: true, text: "" };
  }
  const text = "  FIX   This system did not allow lingering, so the service stops when you sign out. Run:\n" +
    "          sudo loginctl enable-linger " + shellWord(userName(context));
  write(text);
  return { ok: false, text };
}

function noteLongSocketPath(context: ProgramContext): void {
  try {
    socketPath(context.stateDirectory);
  } catch {
    context.write("  note  The path of your home folder is too long for a control socket in " +
      context.stateDirectory + ". Keep lingering on: without it, commands cannot reach the service " +
      "after you sign out.");
  }
}

/** Makes `cloudchromium` a command when the program is installed, and says when the shell will not find it. */
async function linkAndSay(context: ProgramContext, installation: Installation | undefined): Promise<void> {
  const { environment, write } = context;
  if (installation === undefined) return;
  const link = commandLink(environment);
  if (!await linkCommand(environment, join(installation.current, "cloudchromium"), context.places)) {
    write("Not making the command " + (link ?? "cloudchromium") + ": a file or link of yours is there.");
    write("");
  } else if (link !== undefined && !(environment.PATH ?? "").split(":").includes(dirname(link))) {
    write("To type `cloudchromium`, add " + dirname(link) + " to your PATH, or sign in again.");
    write("");
  }
}
