/**
 * Why CloudChromium does not start on this computer, in words that say what to
 * do: missing system libraries by name, a too old system, or a sandbox the
 * system does not allow. The browser is never started without its sandbox.
 */
import { readFile } from "node:fs/promises";
import { dirname, join } from "node:path";
import { browserStartProblem, canRun } from "./browser";
import { installationOf, run, shellWord } from "./host";
import type { ProgramContext } from "./program";

interface Packages {
  apt: string;
  /** The name since Ubuntu 24.04 and Debian 13. */
  apt64?: string;
  dnf: string;
  pacman: string;
  zypper: string;
}

function packages(apt: string, dnf: string, pacman: string, zypper: string, apt64?: string): Packages {
  return { apt, dnf, pacman, zypper, ...(apt64 === undefined ? {} : { apt64 }) };
}

const glib = packages("libglib2.0-0", "glib2", "glib2", "libglib-2_0-0", "libglib2.0-0t64");
const nss = packages("libnss3", "nss", "nss", "mozilla-nss");

/** The libraries CloudChromium links, by the file the loader asks for. */
const LIBRARIES: Record<string, Packages> = {
  "libglib-2.0.so.0": glib,
  "libgobject-2.0.so.0": glib,
  "libgio-2.0.so.0": glib,
  "libnss3.so": nss,
  "libnssutil3.so": nss,
  "libsmime3.so": nss,
  "libnspr4.so": packages("libnspr4", "nspr", "nspr", "mozilla-nspr"),
  "libgtk-3.so.0": packages("libgtk-3-0", "gtk3", "gtk3", "libgtk-3-0", "libgtk-3-0t64"),
  "libatk-1.0.so.0": packages("libatk1.0-0", "atk", "at-spi2-core", "libatk-1_0-0", "libatk1.0-0t64"),
  "libatk-bridge-2.0.so.0":
    packages("libatk-bridge2.0-0", "at-spi2-atk", "at-spi2-core", "libatk-bridge-2_0-0", "libatk-bridge2.0-0t64"),
  "libatspi.so.0": packages("libatspi2.0-0", "at-spi2-core", "at-spi2-core", "libatspi0", "libatspi2.0-0t64"),
  "libcups.so.2": packages("libcups2", "cups-libs", "libcups", "libcups2", "libcups2t64"),
  "libasound.so.2": packages("libasound2", "alsa-lib", "alsa-lib", "libasound2", "libasound2t64"),
  "libdbus-1.so.3": packages("libdbus-1-3", "dbus-libs", "dbus", "libdbus-1-3"),
  "libdrm.so.2": packages("libdrm2", "libdrm", "libdrm", "libdrm2"),
  "libgbm.so.1": packages("libgbm1", "mesa-libgbm", "mesa", "libgbm1"),
  "libexpat.so.1": packages("libexpat1", "expat", "expat", "libexpat1"),
  "libudev.so.1": packages("libudev1", "systemd-libs", "systemd-libs", "libudev1"),
  "libxkbcommon.so.0": packages("libxkbcommon0", "libxkbcommon", "libxkbcommon", "libxkbcommon0"),
  "libcairo.so.2": packages("libcairo2", "cairo", "cairo", "libcairo2"),
  "libpango-1.0.so.0": packages("libpango-1.0-0", "pango", "pango", "libpango-1_0-0"),
  "libX11.so.6": packages("libx11-6", "libX11", "libx11", "libX11-6"),
  "libXcomposite.so.1": packages("libxcomposite1", "libXcomposite", "libxcomposite", "libXcomposite1"),
  "libXdamage.so.1": packages("libxdamage1", "libXdamage", "libxdamage", "libXdamage1"),
  "libXext.so.6": packages("libxext6", "libXext", "libxext", "libXext6"),
  "libXfixes.so.3": packages("libxfixes3", "libXfixes", "libxfixes", "libXfixes3"),
  "libXrandr.so.2": packages("libxrandr2", "libXrandr", "libxrandr", "libXrandr2"),
  "libxcb.so.1": packages("libxcb1", "libxcb", "libxcb", "libxcb1")
};

/** One sentence or more; undefined when the browser starts with its sandbox on. */
export async function browserProblem(context: ProgramContext, browser: string): Promise<string | undefined> {
  if (!await canRun(browser)) return "There is no CloudChromium at " + browser;
  const libraries = await missingLibraries(context, browser);
  if (libraries !== undefined) return libraries;
  const problem = await browserStartProblem(browser, context.machine?.noSandbox);
  if (problem === undefined) return undefined;
  if (/sandbox|user namespace/i.test(problem)) return sandboxProblem(context);
  return "CloudChromium does not start without a window: " + problem;
}

async function missingLibraries(context: ProgramContext, browser: string): Promise<string | undefined> {
  const missing = new Set<string>();
  let newer: string | undefined;
  for (const name of [browser, join(dirname(browser), "chrome_crashpad_handler")]) {
    if (!await canRun(name)) continue;
    // Without `ldd`, the start below says what it can.
    const listed = await run(["ldd", name], { ...context.environment, LC_ALL: "C" });
    if (listed === undefined) return undefined;
    const output = listed.out + "\n" + listed.err;
    for (const [, library] of output.matchAll(/^\s*(\S+) => not found\s*$/gm)) missing.add(library!);
    newer ??= /version `(GLIBC[A-Z]*_[\d.]+)' not found/.exec(output)?.[1];
  }
  if (newer !== undefined) {
    return "This system is too old for CloudChromium: it has no " + newer + ". Use a newer release of your Linux.";
  }
  if (missing.size === 0) return undefined;
  const command = await installCommand(context, [...missing]);
  return "CloudChromium needs system libraries that are not installed: " + [...missing].join(", ") + ". " +
    (command === undefined ? "Install the packages that have them." : "Install them with:\n          " + command);
}

/** The command of this system's package manager, when it is one that is known here. */
async function installCommand(context: ProgramContext, libraries: string[]): Promise<string | undefined> {
  const release = await readFile(context.places.osRelease, "utf8").catch(() => "");
  const field = (name: string) => new RegExp("^" + name + "=\"?([^\"\\n]*)", "m").exec(release)?.[1] ?? "";
  const family = [field("ID"), ...field("ID_LIKE").split(" ")];
  const manager = family.some((id) => id === "debian" || id === "ubuntu") ? "apt"
    : family.some((id) => id === "fedora" || id === "rhel") ? "dnf"
      : family.includes("arch") ? "pacman"
        : family.some((id) => id === "suse" || id.startsWith("opensuse")) ? "zypper" : undefined;
  if (manager === undefined) return undefined;
  const version = Number.parseFloat(field("VERSION_ID"));
  const renamed = (field("ID") === "ubuntu" && version >= 24.04) || (field("ID") === "debian" && version >= 13);
  const names = new Set<string>();
  for (const library of libraries) {
    const found = LIBRARIES[library];
    if (found === undefined) return undefined;
    let name = found[manager];
    // Systems built on those two have the new names too; their package lists say so.
    if (manager === "apt" && found.apt64 !== undefined &&
        (renamed || (await run(["apt-cache", "show", found.apt64], context.environment))?.code === 0)) {
      name = found.apt64;
    }
    names.add(name);
  }
  // A new server may never have fetched apt's package lists.
  const install = {
    apt: "apt-get update && sudo apt-get install", dnf: "dnf install", pacman: "pacman -S", zypper: "zypper install"
  };
  return "sudo " + install[manager] + " " + [...names].join(" ");
}

async function sandboxProblem(context: ProgramContext): Promise<string> {
  const read = async (path: string) => (await readFile(path, "utf8").catch(() => "")).trim();
  const lead = "This system does not let CloudChromium use its sandbox, and it is never run without it.";
  if (await read(context.places.userNamespaceRestriction) !== "1") {
    return await read(context.places.userNamespaceSwitch) === "0"
      ? lead + " User namespaces are off. Run:\n          sudo sysctl -w kernel.unprivileged_userns_clone=1"
      : lead + " It needs unprivileged user namespaces. A container or a hardened system can switch them off.";
  }
  const { programPath, places, environment } = context;
  const installation = programPath === undefined ? undefined : installationOf(programPath, environment, places);
  if (installation?.system === true) {
    return "The AppArmor profile that lets CloudChromium use its sandbox is not loaded. Run:\n" +
      "          sudo apparmor_parser -r " + places.appArmorProfile;
  }
  const system = join(places.systemDirectory, "current", "cloudchromium");
  if (await canRun(system)) {
    return "Ubuntu blocks the sandbox of this copy. CloudChromium is also installed for the whole computer; " +
      "set that one up:\n          " + shellWord(system) + " setup";
  }
  if (programPath === undefined || installation === undefined) {
    return lead + " Ubuntu blocks it for programs it does not know. Install CloudChromium with install.sh, " +
      "then run setup again.";
  }
  return "Ubuntu blocks the sandbox of browsers it does not know. CloudChromium is never run without it.\n" +
    "          This command puts CloudChromium in " + places.systemDirectory + ", owned by root, with an\n" +
    "          AppArmor profile for that folder. Updates then need sudo too.\n" +
    "          sudo " + shellWord(join(installation.current, "cloudchromium")) + " system-install";
}
