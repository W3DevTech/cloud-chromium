/** `cloudchromium serve`: the worker in paired mode, with its control socket. */
import { appendFileSync, renameSync, statSync } from "node:fs";
import { dirname, join } from "node:path";
import process from "node:process";
import {
  createPairedControlPlane, ensurePrivateDirectory, pairedConfigFromEnvironment, type MachineAddressState,
  type PairedControlPlane
} from "@cloud-chrome/control-plane";
import { startAdminServer, type AdminServer, type AdminService } from "./admin";
import { browserPath, browserStartProblem, canRun, compiled, flockPath, programVersion } from "./browser";
import { ask } from "./commands";
import { socketDirectory, socketPath } from "./locations";
import { ALREADY_RUNNING, type ProgramContext } from "./program";
import { readReleaseFile } from "./release";
import { addressSentence } from "./status";
import { startUpdateChecks, updateNotice, type UpdateChecks } from "./update-check";

const LOG_LIMIT_BYTES = 1_048_576;

export async function serve(context: ProgramContext): Promise<number> {
  const { environment, stateDirectory, uid } = context;
  const browser = context.machine?.chromeBinary ?? browserPath(environment, context.programPath);
  // Refuses the settings of every other kind of worker.
  pairedConfigFromEnvironment({
    ...environment, CLOUD_CHROME_CHROME_BINARY: browser
  });
  if (!await canRun(browser)) throw new Error("There is no CloudChromium at " + browser + ".");
  if (await flockPath() === undefined) throw new Error("`flock` is missing. Install the util-linux package.");
  if (await ask(context, { op: "status" }) !== undefined) {
    context.writeError(ALREADY_RUNNING);
    return 1;
  }

  const directory = socketDirectory({ environment, uid, stateDirectory, runUserRoot: context.runUserRoot });
  const log = logTo(join(stateDirectory, "log"), context.write);
  const version = await programVersion(browser);
  const startedAtMs = Date.now();

  let requestStop!: () => void;
  const stopRequested = new Promise<void>((resolve) => { requestStop = resolve; });
  // SIGHUP is left alone, so that `nohup` keeps the service up without systemd.
  process.once("SIGINT", requestStop);
  process.once("SIGTERM", requestStop);

  // One plain sentence for the person whenever what they can do changes.
  let address: MachineAddressState | undefined;
  let announce = false;
  let said = "";
  let listeningTold = "";
  let telling = Promise.resolve();
  const tell = () => {
    telling = telling.then(async () => {
      if (!announce || address === undefined) return;
      // While it listens, Tailscale is asked once, not at every check.
      const state = JSON.stringify(address);
      if (state === listeningTold) return;
      listeningTold = address.status === "listening" ? state : "";
      const sentence = await addressSentence(context, address);
      if (sentence !== said) context.write(said = sentence);
    }).catch(() => undefined);
  };

  const browserCheck = new AbortController();
  let checked = Promise.resolve();
  let admin: AdminServer | undefined;
  let instance: PairedControlPlane | undefined;
  // Only a copy from a release can be an old one.
  const installed = context.programPath === undefined
    ? undefined : readReleaseFile(dirname(context.programPath))?.tag;
  let updates: UpdateChecks | undefined;
  const notice = () => installed === undefined || updates === undefined
    ? undefined : updateNotice(installed, updates.known());
  try {
    instance = await createPairedControlPlane({
      stateDirectory,
      chromeBinary: browser,
      version,
      updateRequired: () => notice()?.unsafe === true,
      // The guardian of a compiled program is the program itself; from source it
      // is the entry script, without the `.env` of whatever folder it runs in.
      guardianCommand: compiled
        ? [process.execPath, "__guardian"]
        : [process.execPath, "--no-env-file", join(import.meta.dir, "entry.ts"), "__guardian"],
      log,
      onPaired: (device, codeId) => {
        log({ service: "cloudchromium-machine", status: "paired", browser: device.name, login: device.login });
        admin?.paired(device, codeId);
      },
      onRemoved: (deviceId) => {
        log({ service: "cloudchromium-machine", status: "removed", deviceId });
      },
      onAddressChecked: (state) => {
        address = state;
        tell();
      },
      ...context.machine
    });
    const machine = instance;
    const service: AdminService = {
      status: () => ({
        pid: process.pid, machineId: machine.machineId, name: machine.name, version, browser, startedAtMs,
        address: machine.address(), keptPort: machine.keptPort(), browsers: machine.devices().length,
        update: notice()
      }),
      devices: () => machine.devices(),
      remove: (deviceId) => machine.removeDevice(deviceId),
      createPairingCode: () => machine.createPairingCode(),
      cancelPairingCode: (code) => machine.cancelPairingCode(code),
      stop: requestStop
    };
    admin = await openSockets(directory, stateDirectory, service, log);
    log({ service: "cloudchromium-machine", status: "started", version, name: machine.name });
    announce = true;
    tell();
    if (installed !== undefined) {
      updates = startUpdateChecks({ releases: context.releases, file: join(stateDirectory, "update-check.json"), log });
    }
    // A browser that cannot start would otherwise only show in the paired browser, as a tab that never opens.
    checked = browserStartProblem(browser, context.machine?.noSandbox, browserCheck.signal).then((problem) => {
      if (problem === undefined || browserCheck.signal.aborted) return;
      log({ service: "cloudchromium-machine", status: "browser_check_failed", problem });
      context.write("CloudChromium does not start here: " + problem + ". Run `cloudchromium status`.");
    }).catch(() => undefined);
    await stopRequested;
    announce = false;
    log({ service: "cloudchromium-machine", status: "stopping" });
    await machine.stop();
    instance = undefined;
    log({ service: "cloudchromium-machine", status: "stopped" });
    return 0;
  } finally {
    process.off("SIGINT", requestStop);
    process.off("SIGTERM", requestStop);
    await instance?.stop().catch(() => undefined);
    browserCheck.abort();
    await updates?.stop();
    await checked;
    await telling;
    // Last, so that `stop` hears of it only once the browsers are gone.
    await admin?.close();
  }
}

/**
 * The control socket in the runtime folder, and a second one in the state folder.
 * The first goes when its login ends, without lingering, and the service stays
 * up; removing a lost laptop must still work then.
 */
async function openSockets(
  directory: string, stateDirectory: string, service: AdminService, log: (entry: Record<string, unknown>) => void
): Promise<AdminServer> {
  ensurePrivateDirectory(directory);
  const servers = [await startAdminServer(socketPath(directory), service)];
  if (directory !== stateDirectory) {
    try {
      servers.push(await startAdminServer(socketPath(stateDirectory), service));
    } catch {
      // A home folder with a path too long for a socket, or a file system without them.
      log({ service: "cloudchromium-machine", status: "no_control_socket_in_state_folder" });
    }
  }
  return {
    paired: (device, codeId) => servers.forEach((server) => server.paired(device, codeId)),
    close: async () => { await Promise.all(servers.map((server) => server.close())); }
  };
}

/** One JSON line each, to the journal or terminal and to `log` in the state folder. */
function logTo(path: string, write: (line: string) => void): (entry: Record<string, unknown>) => void {
  return (entry) => {
    const line = JSON.stringify({ at: new Date().toISOString(), ...entry });
    write(line);
    try {
      if ((statSync(path, { throwIfNoEntry: false })?.size ?? 0) > LOG_LIMIT_BYTES) renameSync(path, path + ".1");
      appendFileSync(path, line + "\n", { mode: 0o600 });
    } catch {
      // The line was written above; a full disk must not stop the service.
    }
  };
}
