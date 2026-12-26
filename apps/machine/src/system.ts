/**
 * `sudo cloudchromium system-install`, the one command `setup` shows where
 * Ubuntu refuses the browser's sandbox: CloudChromium in `/opt/cloudchromium`,
 * owned by root, with an AppArmor profile for that folder. `system-uninstall`
 * takes both away again.
 *
 * Root copies nothing from the person's folders: it downloads the release they
 * have and checks it itself. The command that does this is still their copy of
 * the program, run with sudo: whoever could replace that file before is not
 * held off by the check.
 */
import { mkdir, readdir, rm, rmdir, writeFile } from "node:fs/promises";
import { dirname, join } from "node:path";
import { installationAt, run, shellWord, switchCurrent } from "./host";
import type { ProgramContext } from "./program";
import { compareTags, fetchRelease, placeRelease, readReleaseFile, stageRelease, textOf } from "./release";
import { chmodTree, lock } from "./update";

export function appArmorProfile(systemDirectory: string): string {
  return `# Written by \`cloudchromium system-install\`. Ubuntu lets only programs with a profile use
# user namespaces, which the browser's sandbox needs.
abi <abi/4.0>,
include <tunables/global>

profile cloudchromium-machine ${systemDirectory}/releases/*/CloudChromium flags=(unconfined) {
  userns,
}
`;
}

export async function systemInstall(context: ProgramContext): Promise<number> {
  const { write, writeError, programPath, places } = context;
  if (context.uid !== 0) {
    writeError("`system-install` changes the computer for everyone, so it needs sudo:\n  sudo " +
      shellWord(programPath ?? "cloudchromium") + " system-install");
    return 1;
  }
  const tag = programPath === undefined ? undefined : readReleaseFile(dirname(programPath))?.tag;
  if (tag === undefined) {
    writeError("This copy is not from a release, so it cannot be installed for the whole computer.");
    return 1;
  }
  const installation = installationAt(places.systemDirectory, true);
  await mkdir(installation.root, { recursive: true });
  const unlock = await lock(installation);
  try {
    const installed = readReleaseFile(installation.current)?.tag;
    if (installed !== undefined) {
      // Only `update` changes a release: it tries the new one, restarts and can go back.
      write(installation.root + " already has " + installed + ".");
      if (installed !== tag) {
        write("It stays. To change it: sudo " + shellWord(join(installation.current, "cloudchromium")) +
          " update" + (compareTags(tag, installed) < 0 ? " --tag " + tag : ""));
      }
    } else {
      const release = await fetchRelease(context.releases, tag);
      const staged = await stageRelease(context.releases, release, installation.root, write);
      try {
        await chmodTree(staged);
        await placeRelease(staged, installation.root, tag);
      } finally {
        await rm(staged, { recursive: true, force: true });
      }
      await switchCurrent(installation, tag);
      await rm(join(installation.root, "download"), { recursive: true, force: true });
      write("Installed " + tag + " in " + installation.root + ".");
    }
  } finally {
    await unlock();
  }

  await mkdir(dirname(places.appArmorProfile), { recursive: true });
  await writeFile(places.appArmorProfile, appArmorProfile(installation.root), { mode: 0o644 });
  const loaded = await run(["apparmor_parser", "-r", places.appArmorProfile], context.environment);
  if (loaded?.code === 0) {
    write("Added the AppArmor profile " + places.appArmorProfile + ".");
  } else if (((await textOf(places.userNamespaceRestriction)) ?? "").trim() === "1") {
    writeError("The AppArmor profile " + places.appArmorProfile + " could not be loaded" +
      (loaded === undefined ? ": `apparmor_parser` is missing." : ": " + loaded.err.trim().split("\n")[0]));
    return 1;
  }
  write("");
  write("Now set it up as your own user, without sudo:");
  write("  " + shellWord(join(installation.current, "cloudchromium")) + " setup");
  write("From now on updates need: sudo " + shellWord(join(installation.current, "cloudchromium")) + " update");
  return 0;
}

export async function systemUninstall(context: ProgramContext): Promise<number> {
  const { write, writeError, places } = context;
  const installation = installationAt(places.systemDirectory, true);
  if (context.uid !== 0) {
    writeError("`system-uninstall` needs sudo:\n  sudo " +
      shellWord(context.programPath ?? "cloudchromium") + " system-uninstall");
    return 1;
  }
  if (await textOf(places.appArmorProfile) !== undefined) {
    await run(["apparmor_parser", "-R", places.appArmorProfile], context.environment);
    await rm(places.appArmorProfile, { force: true });
  }
  await removeInstallation(installation.root);
  write("Removed " + installation.root + " and its AppArmor profile.");
  write("Each user's service and data stay. As that user, `uninstall` removes the service.");
  return 0;
}

/** Only what an installation is made of; anything else in the folder stays, and so does the folder then. */
export async function removeInstallation(root: string): Promise<void> {
  // `.install.*` is what a killed install.sh left.
  const leftovers = (await readdir(root).catch(() => [] as string[])).filter((name) => name.startsWith(".install."));
  for (const name of ["current", "current.new", "releases", "download", "update.lock", "update.pending",
    "update.pending.new", ...leftovers]) {
    await rm(join(root, name), { recursive: true, force: true });
  }
  await rmdir(root).catch(() => undefined);
}
