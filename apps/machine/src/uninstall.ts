/**
 * `cloudchromium uninstall`: the service, the command and the files `install.sh`
 * put there. Profiles, paired browsers and the machine's key stay, unless
 * `--delete-data` is given and the person confirms it.
 */
import { lstat, readlink, rm } from "node:fs/promises";
import { join } from "node:path";
import { stateFileHolder } from "@cloud-chrome/control-plane";
import { ask, stop } from "./commands";
import {
  commandLink, installationAt, installedTarget, shellWord, systemctl, unitPath, unitSettings, userRoot,
  userSystemd, usualUnitPath, writtenBySetup
} from "./host";
import { socketDirectories } from "./locations";
import type { ProgramContext } from "./program";
import { textOf } from "./release";
import { removeInstallation } from "./system";

export async function uninstall(context: ProgramContext, argument?: string): Promise<number> {
  const { write, writeError, environment, uid, places } = context;
  const deleteData = argument === "--delete-data";
  const systemd = await userSystemd(environment, uid);
  const unit = systemd === undefined ? usualUnitPath(environment) : unitPath(systemd.configHome);
  const written = await textOf(unit);
  const installed = written !== undefined && writtenBySetup(written);
  if (installed && systemd === undefined) {
    writeError("The service is set up, but this login cannot reach your systemd, as after `su`. " +
      "Sign in as this user directly, such as over SSH. Nothing was removed.");
    return 1;
  }
  const settings = unitSettings(unit);
  const stateDirectory = settings.XDG_STATE_HOME === undefined
    ? context.stateDirectory : join(settings.XDG_STATE_HOME, "cloudchromium-machine");

  if (deleteData) {
    const answer = await context.confirm("This deletes " + stateDirectory + " for good: the profiles on this " +
      "computer with their sign-ins, the paired browsers and this computer's key.\nType delete to go on: ");
    if (answer === undefined) {
      writeError("Deleting data needs an answer typed in a terminal. Nothing was removed.");
      return 1;
    }
    if (answer.trim() !== "delete") {
      write("Nothing was removed.");
      return 1;
    }
  }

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
    writeError("The service is still running, so its files stay. Stop it, then run `uninstall` again.");
    return 1;
  }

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
