/**
 * `cloudchromium uninstall`: the service, the command and the files `install.sh`
 * put there. Profiles, paired browsers and the machine's key stay, unless
 * `--delete-data` is given and the person confirms it.
 *
 * `cloudchromium disable` takes only the service away, for Turn off in Settings >
 * Machines: the browser that asks may be one of those files.
 */
import { lstat, readlink, rm } from "node:fs/promises";
import { join } from "node:path";
import { stateFileHolder } from "@cloud-chrome/control-plane";
import { ask, stop } from "./commands";
import {
  commandLink, installationAt, installedTarget, shellWord, systemctl, unitPath, unitSettings, userRoot,
  userSystemd, usualUnitPath, writtenBySetup, type UserSystemd
} from "./host";
import { socketDirectories } from "./locations";
import type { ProgramContext } from "./program";
import { textOf } from "./release";
import { removeInstallation } from "./system";

/** `disable`: the service stops and no longer starts by itself. No file of CloudChromium is removed. */
export async function disable(context: ProgramContext): Promise<number> {
  const service = await findService(context);
  return service !== undefined && await removeService(context, service) ? 0 : 1;
}

interface FoundService {
  unit: string;
  /** What the unit says, when there is one. */
  written: string | undefined;
  /** `setup` wrote the unit, so it may be removed. */
  installed: boolean;
  systemd: UserSystemd | undefined;
  stateDirectory: string;
}

/** The service and where its state is. Undefined, and said, when it is set up and cannot be reached. */
async function findService(context: ProgramContext): Promise<FoundService | undefined> {
  const { environment, uid } = context;
  const systemd = await userSystemd(environment, uid);
  const unit = systemd === undefined ? usualUnitPath(environment) : unitPath(systemd.configHome);
  const written = await textOf(unit);
  const installed = written !== undefined && writtenBySetup(written);
  if (installed && systemd === undefined) {
    context.writeError("The service is set up, but this login cannot reach your systemd, as after `su`. " +
      "Sign in as this user directly, such as over SSH. Nothing was removed.");
    return undefined;
  }
  const settings = unitSettings(unit);
  const stateDirectory = settings.XDG_STATE_HOME === undefined
    ? context.stateDirectory : join(settings.XDG_STATE_HOME, "cloudchromium-machine");
  return { unit, written, installed, systemd, stateDirectory };
}

/** Stops the service and removes its unit. False, and said, when it still runs. */
async function removeService(context: ProgramContext, service: FoundService): Promise<boolean> {
  const { write, writeError } = context;
  const { unit, written, installed, systemd, stateDirectory } = service;
  if (installed && systemd !== undefined) {
    await systemctl(systemd, "disable", "--now", "cloudchromium.service");
    await rm(unit, { force: true });
    await systemctl(systemd, "daemon-reload");
    await systemctl(systemd, "reset-failed", "cloudchromium.service");
    write("Stopped and removed the service.");
  }
  if (written !== undefined && !installed) write("Left " + unit + ": `setup` did not write it.");
  // One that somebody started with `serve`, or that systemd could not stop.
  const found = { ...context, stateDirectory };
  if ((await ask(found, { op: "status" })) !== undefined) await stop(found);
  if (await stateFileHolder(join(stateDirectory, "state.json")) !== undefined) {
    writeError("The service is still running. Stop it, then try again.");
    return false;
  }
  return true;
}

export async function uninstall(context: ProgramContext, argument?: string): Promise<number> {
  const { write, environment, uid, places } = context;
  const deleteData = argument === "--delete-data";
  const service = await findService(context);
  if (service === undefined) return 1;
  const { stateDirectory } = service;

  if (deleteData) {
    const answer = await context.confirm("This deletes " + stateDirectory + " for good: the profiles on this " +
      "computer with their sign-ins, the paired browsers and this computer's key.\nType delete to go on: ");
    if (answer === undefined) {
      context.writeError("Deleting data needs an answer typed in a terminal. Nothing was removed.");
      return 1;
    }
    if (answer.trim() !== "delete") {
      write("Nothing was removed.");
      return 1;
    }
  }

  if (!await removeService(context, service)) return 1;

  const own = userRoot(environment);
  const link = commandLink(environment);
  if (link !== undefined && (await lstat(link).catch(() => undefined))?.isSymbolicLink()) {
    if (installedTarget(await readlink(link), environment, places)) {
      await rm(link, { force: true });
      write("Removed the command " + link + ".");
    }
  }

  if (deleteData) {
    const sockets = socketDirectories({ environment, uid, stateDirectory, runUserRoot: context.runUserRoot });
    for (const directory of sockets) await rm(directory, { recursive: true, force: true });
    await rm(stateDirectory, { recursive: true, force: true, maxRetries: 5, retryDelay: 100 });
    write("Deleted " + stateDirectory + ".");
  }

  // Also what an install that did not finish left.
  if (own !== undefined && await lstat(own).then(() => true, () => false)) {
    await removeInstallation(own);
    write("Removed CloudChromium from " + own + ".");
  }
  const system = installationAt(places.systemDirectory, true);
  if (await lstat(system.current).then(() => true, () => false)) {
    write("CloudChromium is also installed for the whole computer. To remove that:\n  sudo " +
      shellWord(join(system.current, "cloudchromium")) + " system-uninstall");
  }
  if (!deleteData && await lstat(stateDirectory).then(() => true, () => false)) {
    write("Kept your profiles, paired browsers and this computer's key in " + stateDirectory + ".");
    write("Installing again brings them back. To delete them now, delete that folder.");
  }
  write("Lingering stays on. If nothing else needs it: loginctl disable-linger");
  return 0;
}
