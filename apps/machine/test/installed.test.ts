// `setup`, `update`, `disable`, `uninstall` and `system-install` on an installed copy, with
// a stand-in for systemd that really starts and stops the service (from source,
// on 127.0.0.1), a releases page on 127.0.0.1 and small stand-in packages.
import { afterEach, beforeEach, describe, expect, spyOn, test } from "bun:test";
import { spawn } from "node:child_process";
import { existsSync, readFileSync, realpathSync } from "node:fs";
import {
  chmod, chown, copyFile, mkdir, readdir, readFile, readlink, rm, stat, symlink, writeFile
} from "node:fs/promises";
import { createServer } from "node:net";
import { join } from "node:path";
import process from "node:process";
import { until } from "../../../services/control-plane/test/fixtures/paired";
import { ask } from "../src/commands";
import { unitText, withRuntimeDirectory } from "../src/host";
import { main, type ProgramContext, type ProgramOptions } from "../src/program";
import { startedAt } from "../src/update";
import { releasePage, writePackage, type PackageOptions, type ReleasePage } from "./fixtures/releases";
import { browserFor, places, printedLink, type Places } from "./fixtures/support";

const FAKE_SYSTEMCTL = `#!/bin/sh
s="$FAKE_SYSTEMD"
[ "$1" != --user ] || shift
unit="$HOME/.config/systemd/user/cloudchromium.service"
running() { [ -f "$s/pid" ] && kill -0 "$(cat "$s/pid")" 2>/dev/null && ! grep -q '^State:.*Z' "/proc/$(cat "$s/pid")/status"; }
stop() {
  running || return 0
  kill "$(cat "$s/pid")"
  n=0; while running; do sleep 0.05; n=$((n+1)); [ $n -lt 200 ] || kill -9 "$(cat "$s/pid")"; done
}
start() {
  program="$(sed -n 's/^ExecStart="\\(.*\\)" serve$/\\1/p' "$unit")"
  "$program" serve >"$s/service.log" 2>&1 </dev/null &
  echo $! >"$s/pid"
}
echo "$*" >>"$s/calls"
[ ! -f "$s/no-bus" ] || { echo "Failed to connect to bus" >&2; exit 1; }
case "$1" in
  show-environment) echo "HOME=$HOME" ;;
  daemon-reload | reset-failed) ;;
  enable) touch "$s/enabled" ;;
  disable) stop; rm -f "$s/enabled" ;;
  is-enabled) if [ -f "$s/enabled" ]; then echo enabled; else echo disabled; exit 1; fi ;;
  is-active) if running; then echo active; else echo inactive; exit 3; fi ;;
  restart) stop; start ;;
  show) if running; then cat "$s/pid"; else echo 0; fi ;;
  *) exit 1 ;;
esac
`;

const FAKE_LOGINCTL = `#!/bin/sh
s="$FAKE_SYSTEMD"
case "$1" in
  show-user) cat "$s/linger" 2>/dev/null || echo no ;;
  enable-linger) [ ! -f "$s/linger-refused" ] || { echo "Access denied" >&2; exit 1; }; echo yes >"$s/linger" ;;
esac
`;

/** Before any test makes `getuid` say otherwise. */
const uid = process.getuid!();
let at: Places;
let page: ReleasePage;
let bin: string;
let systemd: string;
let root: string;
let environment: Record<string, string>;
let options: ProgramOptions;

beforeEach(async () => {
  at = await places();
  page = await releasePage(at.root);
  bin = join(at.root, "bin");
  systemd = join(at.root, "systemd");
  root = join(at.root, "data/cloudchromium");
  for (const folder of [bin, systemd, join(at.root, "booted")]) await mkdir(folder);
  await fake("systemctl", FAKE_SYSTEMCTL);
  await fake("loginctl", FAKE_LOGINCTL);
  await fake("tailscale", "#!/bin/sh\nexit 0\n");
  const system = {
    systemDirectory: join(at.root, "opt"),
    appArmorProfile: join(at.root, "apparmor.d/cloudchromium-machine"),
    systemdDirectory: join(at.root, "booted"),
    userNamespaceRestriction: join(at.root, "restriction"),
    userNamespaceSwitch: join(at.root, "switch"),
    osRelease: join(at.root, "os-release")
  };
  const { CLOUD_CHROME_CHROME_BINARY: _, ...base } = at.environment;
  environment = {
    ...base, PATH: bin + ":/usr/bin:/bin", XDG_DATA_HOME: join(at.root, "data"),
    FAKE_SYSTEMD: systemd, CC_TEST_OPTIONS: JSON.stringify({ releases: page.source, places: system })
  };
  options = {
    environment, allowRoot: true, releases: page.source, places: system, healthTimeoutMs: 8_000,
    runUserRoot: join(at.root, "none"),
    machine: { listenAddress: () => "127.0.0.1", port: 0, noSandbox: process.getuid!() === 0 },
    runTailscale: tailscale()
  };
});

afterEach(async () => {
  const pid = Number(await readFile(join(systemd, "pid"), "utf8").catch(() => ""));
  if (pid > 0) {
    try {
      process.kill(pid, "SIGTERM");
      await until(() => !alive(pid), 10_000);
    } catch {
      // Gone already.
    }
  }
  page.close();
  await at.remove();
});

function alive(pid: number): boolean {
  try {
    return !/^State:\s*Z/m.test(readFileSync("/proc/" + pid + "/status", "utf8"));
  } catch {
    return false;
  }
}

function tailscale(state: object = { BackendState: "Running", TUN: true },
  preferences: object = { ShieldsUp: false, NetfilterMode: 2 }) {
  return async (args: readonly string[]) => JSON.stringify(args[0] === "status" ? state : preferences);
}

async function fake(name: string, script: string) {
  await writeFile(join(bin, name), script);
  await chmod(join(bin, name), 0o755);
}

const current = () => join(root, "current");
const unit = () => join(at.home, ".config/systemd/user/cloudchromium.service");
const servicePid = async () => Number(await readFile(join(systemd, "pid"), "utf8"));
const calls = () => readFile(join(systemd, "calls"), "utf8").catch(() => "");

/** As install.sh leaves it. */
async function installed(tag: string, packageOptions: PackageOptions = {}, at_ = root) {
  const folder = join(at_, "releases", tag);
  await mkdir(folder, { recursive: true });
  await writePackage(folder, tag, packageOptions);
  await rm(join(at_, "current"), { force: true });
  await symlink(join("releases", tag), join(at_, "current"));
}

/** One command, as the copy in use would run it. */
function command(args: string[], extra: ProgramOptions = {}, folder = current()) {
  const out: string[] = [];
  let link: string;
  try {
    link = realpathSync(join(folder, "cloudchromium"));
  } catch {
    link = join(folder, "cloudchromium");
  }
  const code = main(args, {
    ...options, programPath: link,
    write: (line) => out.push(line), writeError: (line) => out.push("error: " + line), ...extra
  });
  return { out, code, done: async () => ({ code: await code, text: out.join("\n") }) };
}

/** `setup` up to the link, then a browser uses it. */
async function setupAndPair(extra: ProgramOptions = {}) {
  const running = command(["setup"], extra);
  await until(() => running.out.some((line) => line.startsWith("Waiting") || line.startsWith("Then run")), 20_000);
  const link = running.out.join("\n");
  if (!link.includes("cloudchromium-pair:")) throw new Error(link);
  const paired = browserFor(printedLink(link));
  expect((await paired.browser.redeem(paired.code)).status).toBe(200);
  expect(await running.code).toBe(0);
  return { text: running.out.join("\n"), browser: paired.browser };
}

const serviceStatus = async () => (await ask({
  environment, uid, stateDirectory: at.stateDirectory, runUserRoot: join(at.root, "none")
} as ProgramContext, { op: "status" }))?.status;

describe.skipIf(process.platform !== "linux" || process.arch !== "x64")("setup", () => {
  beforeEach(async () => { await installed("v2027-01-31"); });

  test("checks, installs the service, turns on lingering, tests it and pairs", async () => {
    const { text } = await setupAndPair();
    for (const line of [
      "ok    Linux x64 with systemd and flock",
      "ok    CloudChromium v2027-01-31 starts without a window, with its sandbox on",
      "ok    Tailscale is on at 127.0.0.1",
      "ok    A port is free",
      "->    Wrote " + unit(),
      "ok    The service is installed and running",
      "->    Turning on lingering",
      "ok    It starts after a restart, before you sign in",
      "ok    Answers on 127.0.0.1:",
      "Paired: Laptop (owner@example.test)"
    ]) expect(text).toContain(line);

    const written = await readFile(unit(), "utf8");
    expect(written).toContain("ExecStart=\"" + join(current(), "cloudchromium") + "\" serve");
    expect(written).toContain("Restart=on-failure");
    expect(written).toContain("KillMode=mixed");
    expect(written).toContain("WantedBy=default.target");
    expect(written).toContain("Environment=\"PATH=" + bin + ":/usr/local/bin:/usr/bin:/bin\"");
    expect(written).toContain("Environment=\"XDG_STATE_HOME=" + at.state + "\"");
    expect(await readFile(join(systemd, "linger"), "utf8")).toBe("yes\n");
    expect(await readlink(join(at.home, ".local/bin/cloudchromium"))).toBe(join(current(), "cloudchromium"));
    expect((await serviceStatus())?.browser).toBe(join(root, "releases/v2027-01-31/CloudChromium"));

    // Again: the same service goes on, and one more browser can pair.
    const pid = await servicePid();
    const again = await setupAndPair();
    expect(again.text).toContain("The service already runs at 127.0.0.1:");
    expect(again.text).not.toContain("Wrote");
    expect(again.text).not.toContain("Turning on lingering");
    expect(await servicePid()).toBe(pid);
    expect((await serviceStatus())?.browsers).toBe(2);

    const status = await command(["status"]).done();
    expect(status.text).toContain("ok    The service starts after a restart");
    expect(status.code).toBe(0);
    await command(["stop"]).done();
    const stopped = await command(["status"]).done();
    expect(stopped.text).toContain("Start the service: `systemctl --user start cloudchromium`");
    expect((await command(["pair"]).done()).text).toContain("systemctl --user start cloudchromium");
  }, 60_000);

  test("prints the command when lingering is refused, and still pairs", async () => {
    await writeFile(join(systemd, "linger-refused"), "");
    const { text } = await setupAndPair();
    expect(text).toContain("sudo loginctl enable-linger ");
    expect(text).toContain("the service stops when you sign out");
    const status = await command(["status"]).done();
    expect(status.text).toContain("Lingering is off");
    expect(status.code).toBe(1);
  }, 60_000);

  test("stops at the first check that fails, says what to run and changes nothing", async () => {
    const fails = async (extra: ProgramOptions, ...expected: string[]) => {
      const result = await command(["setup"], extra).done();
      expect([expected[0], result.code]).toEqual([expected[0], 1]);
      for (const text of expected) expect(result.text).toContain(text);
      expect(result.text).toContain("Then run `");
      expect(result.text).not.toContain("cloudchromium-pair:");
      expect(existsSync(unit())).toBe(false);
      expect(await calls()).not.toContain("restart");
      expect(existsSync(join(systemd, "linger"))).toBe(false);
    };
    const places_ = (change: object) => ({ places: { ...options.places, ...change } });

    await fails(places_({ systemdDirectory: join(at.root, "nothing") }), "does not run systemd", "cloudchromium serve");
    await writeFile(join(systemd, "no-bus"), "");
    await fails({}, "cannot reach your systemd", "sudo loginctl enable-linger");
    await rm(join(systemd, "no-bus"));

    // Without the address a test otherwise gives, Tailscale's own answer counts.
    const asked = { port: 0, noSandbox: process.getuid!() === 0 };
    await fails({ machine: asked, runTailscale: tailscale({ BackendState: "Stopped" }) }, "sudo tailscale up");
    await fails({ machine: asked, runTailscale: async () => { throw new Error("tailscale_unavailable"); } },
      "Tailscale is not installed", "sudo tailscale up");
    await fails({ machine: asked, runTailscale: tailscale({ BackendState: "Running", TUN: false }) },
      "userspace mode");
    await fails({ runTailscale: tailscale(undefined, { ShieldsUp: true, NetfilterMode: 2 }) },
      "sudo tailscale set --shields-up=false");
  }, 60_000);

  test("says that another program took the port the paired browsers know", async () => {
    await setupAndPair();
    const port = (await serviceStatus())!.address!.port;
    await command(["stop"]).done();
    const pid = await servicePid();
    await until(() => !alive(pid), 10_000);
    const taken = createServer();
    await new Promise<void>((done) => taken.listen(port, "127.0.0.1", done));
    try {
      const result = await command(["setup"]).done();
      expect(result.code).toBe(1);
      expect(result.text).toContain("Port " + port + ", which your paired browsers use, is taken");
      expect(result.text).toContain("sport = :" + port);
    } finally {
      taken.close();
    }
  }, 60_000);

  test("warns about Tailscale's firewall handling, and goes on", async () => {
    const { text } = await setupAndPair({ runTailscale: tailscale(undefined, { ShieldsUp: false, NetfilterMode: 0 }) });
    expect(text).toContain("note  Tailscale does not manage the firewall");
  }, 60_000);

  test("names missing libraries with the command of this system's package manager", async () => {
    await fake("ldd", "#!/bin/sh\nprintf '\\tlibnss3.so => not found\\n\\tlibasound.so.2 => not found\\n'\n");
    await fake("apt-cache", "#!/bin/sh\nexit 100\n");
    const on = async (release: string) => {
      await writeFile(join(at.root, "os-release"), release);
      const result = await command(["setup"]).done();
      expect(result.code).toBe(1);
      expect(result.text).toContain("libraries that are not installed: libnss3.so, libasound.so.2");
      expect(existsSync(unit())).toBe(false);
      return result.text;
    };
    expect(await on("ID=ubuntu\nID_LIKE=debian\nVERSION_ID=\"24.04\"\n"))
      .toContain("sudo apt-get update && sudo apt-get install libnss3 libasound2t64");
    expect(await on("ID=debian\nVERSION_ID=\"12\"\n")).toContain("sudo apt-get update && sudo apt-get install libnss3 libasound2\n");
    await fake("apt-cache", "#!/bin/sh\nexit 0\n");
    expect(await on("ID=linuxmint\nID_LIKE=\"ubuntu debian\"\nVERSION_ID=\"22\"\n"))
      .toContain("sudo apt-get update && sudo apt-get install libnss3 libasound2t64");
    expect(await on("ID=fedora\nVERSION_ID=42\n")).toContain("sudo dnf install nss alsa-lib");
    expect(await on("ID=arch\n")).toContain("sudo pacman -S nss alsa-lib");
    expect(await on("ID=something\n")).toContain("Install the packages that have them.");

    await fake("ldd", "#!/bin/sh\necho \"$1: /lib/libc.so.6: version \\`GLIBC_2.38' not found (required by $1)\" >&2\n");
    expect((await command(["setup"]).done()).text).toContain("too old for CloudChromium: it has no GLIBC_2.38");
  }, 30_000);

  test("says how to allow the sandbox, and never runs without it", async () => {
    await writeFile(join(current(), "CloudChromium"),
      "#!/bin/sh\necho \"$*\" >>'" + join(systemd, "browser") + "'\necho 'FATAL: No usable sandbox! Update your kernel' >&2\nexit 134\n");
    const run = async () => (await command(["setup"], { machine: { ...options.machine, noSandbox: false } }).done());

    let result = await run();
    expect(result.code).toBe(1);
    expect(result.text).toContain("unprivileged user namespaces");
    await writeFile(join(at.root, "switch"), "0\n");
    expect((await run()).text).toContain("sudo sysctl -w kernel.unprivileged_userns_clone=1");

    await writeFile(join(at.root, "restriction"), "1\n");
    result = await run();
    expect(result.text).toContain("sudo " + join(current(), "cloudchromium") + " system-install");
    expect(result.text).toContain("Updates then need sudo too");
    expect(await readFile(join(systemd, "browser"), "utf8")).not.toContain("--no-sandbox");
    expect(existsSync(unit())).toBe(false);
  }, 30_000);

  test("leaves a unit of the person's own, and a link of the person's own", async () => {
    await mkdir(join(at.home, ".config/systemd/user"), { recursive: true });
    const theirs = "[Service]\nExecStart=/usr/bin/true\n";
    await writeFile(unit(), theirs);
    const refused = await command(["setup"]).done();
    expect(refused.code).toBe(1);
    expect(refused.text).toContain("There is a " + unit() + " that `setup` did not write");
    expect(await readFile(unit(), "utf8")).toBe(theirs);
    expect(await calls()).not.toContain("restart");

    await rm(unit());
    const link = join(at.home, ".local/bin/cloudchromium");
    await mkdir(join(at.home, ".local/bin"), { recursive: true });
    await symlink("/usr/bin/true", link);
    const { text } = await setupAndPair();
    expect(text).toContain("Not making the command " + link + ": a file or link of yours is there.");
    expect(await readlink(link)).toBe("/usr/bin/true");
  }, 60_000);

  test("asks to stop a service that was started by hand", async () => {
    const serve = main(["serve"], {
      ...options, programPath: join(current(), "cloudchromium"), write: () => undefined,
      machine: {
        listenAddress: () => "127.0.0.1", port: 0, noSandbox: process.getuid!() === 0, addressCheckMs: 500,
        lookupCaller: async () => ({ login: "owner@example.test" }), isOwnAddress: () => false,
        chromeBinary: join(current(), "CloudChromium")
      }
    });
    await until(() => existsSync(join(at.socketDirectory, "admin.sock")), 10_000);
    const result = await command(["setup"]).done();
    expect(result.text).toContain("you started with `cloudchromium serve` is running");
    expect(result.text).toContain("cloudchromium stop");
    expect(existsSync(unit())).toBe(false);
    await command(["stop"]).done();
    expect(await serve).toBe(0);
  }, 30_000);
});

describe.skipIf(process.platform !== "linux" || process.arch !== "x64")("the service's surroundings", () => {
  test("writes the program's path as systemd reads it: `%` doubled, `$` as it is", () => {
    expect(unitText("/home/a$b%c/cloudchromium", {})).toContain('ExecStart="/home/a$b%%c/cloudchromium" serve\n');
  });

  test("does not take over another user's runtime folder, as `su` leaves it", async () => {
    const runUser = join(at.root, "run-user");
    const own = join(runUser, String(uid));
    await mkdir(own, { recursive: true });
    let foreign = "/";
    if (uid === 0) {
      foreign = join(at.root, "another");
      await mkdir(foreign);
      await chown(foreign, 65_534, 65_534);
    } else if ((await stat(foreign)).uid === uid) {
      // In a user namespace "/" can look like one's own. A folder that is not there is nobody's.
      foreign = join(at.root, "gone");
    }
    const su = { PATH: "p", XDG_RUNTIME_DIR: foreign, DBUS_SESSION_BUS_ADDRESS: "unix:path=" + foreign + "/bus" };
    expect(withRuntimeDirectory(su, uid, runUser)).toEqual({ PATH: "p", XDG_RUNTIME_DIR: own });
    // Without one of this user's there is none to give.
    expect(withRuntimeDirectory(su, uid, join(at.root, "none"))).toEqual({ PATH: "p" });
    expect(withRuntimeDirectory({ PATH: "p" }, uid, runUser)).toEqual({ PATH: "p", XDG_RUNTIME_DIR: own });
    const right = { XDG_RUNTIME_DIR: at.runtime, DBUS_SESSION_BUS_ADDRESS: "unix:path=x" };
    expect(withRuntimeDirectory(right, uid, runUser)).toBe(right);
  });
});

describe.skipIf(process.platform !== "linux" || process.arch !== "x64")("update", () => {
  const OLD = "v2027-01-31";
  const NEW = "v2027-02-28";
  beforeEach(async () => { await installed(OLD); });
  const releases = async () => (await readdir(join(root, "releases"))).sort();
  const folder = async () => (await readdir(root)).sort();

  /** Nothing changed: the old release is in use and whole, and no half of another one is left. */
  async function unchanged(pid: number) {
    expect(await readlink(current())).toBe("releases/" + OLD);
    expect(await releases()).toEqual([OLD]);
    expect(await folder()).not.toContain("update.lock");
    expect(await servicePid()).toBe(pid);
    expect(alive(pid)).toBe(true);
    expect((await serviceStatus())?.version).toBe(OLD);
  }

  test("installs a newer release, restarts the service and keeps the one before", async () => {
    await setupAndPair();
    const pid = await servicePid();
    await page.add(NEW);
    const result = await command(["update"]).done();
    expect(result.text).toContain("Updated from " + OLD + " to " + NEW + ".");
    expect(result.code).toBe(0);
    expect(await readlink(current())).toBe("releases/" + NEW);
    expect(await releases()).toEqual([OLD, NEW]);
    expect(await folder()).toEqual(["current", "releases"]);
    expect(await servicePid()).not.toBe(pid);
    expect((await serviceStatus())?.version).toBe(NEW);
    // The paired browser is still paired.
    expect((await serviceStatus())?.browsers).toBe(1);

    expect((await command(["update"]).done()).text).toBe("Up to date: this is " + NEW + ".");
    await page.add("v2027-03-31");
    expect((await command(["update"]).done()).code).toBe(0);
    expect(await releases()).toEqual([NEW, "v2027-03-31"]);
  }, 60_000);

  test("says that the release in use is not safe, and that a newest release is old", async () => {
    await page.add("v2020-01-01", { manifest: { minimumTag: "v2027-02-01" } });
    const { text, code } = await command(["update"]).done();
    expect(text).toContain("error: Release " + OLD + " is no longer safe to use: the oldest safe one is v2027-02-01.");
    expect(text).toContain("Note: the newest release on the releases page is from 2020-01-01");
    expect(code).toBe(0);
  }, 30_000);

  test("tells the person and paired browsers that the release is no longer safe", async () => {
    await page.add("v2027-02-01", { manifest: { minimumTag: "v2027-02-01" } });
    const { text, browser } = await setupAndPair();
    for (let tries = 0; (await serviceStatus())?.update?.unsafe !== true; tries++) {
      expect(tries).toBeLessThan(400);
      await Bun.sleep(50);
    }
    const unsafe = "Release " + OLD + " is no longer safe to use: the oldest safe one is v2027-02-01.";
    const status = await command(["status"]).done();
    expect(status.text).toContain("FIX   " + unsafe);
    expect(status.code).toBe(1);
    expect((await browser.get("/machine")).json.updateRequired).toBe(true);
    const offer = command(["pair"]);
    await until(() => offer.out.some((line) => line.startsWith("Waiting")), 20_000);
    expect(offer.out.join("\n")).toContain(unsafe);
    const paired = browserFor(printedLink(offer.out.join("\n")));
    expect((await paired.browser.redeem(paired.code)).status).toBe(200);
    expect(await offer.code).toBe(0);
    expect(text).toContain("Paired: Laptop");

    // Once updated, nothing is said.
    expect((await command(["update"]).done()).code).toBe(0);
    expect((await serviceStatus())?.update).toBeUndefined();
  }, 90_000);

  test("goes to an older release only when it is named", async () => {
    await page.add("v2027-01-01");
    expect((await command(["update"]).done()).text).toBe("Nothing was changed: this is " + OLD +
      ", newer than v2027-01-01, the newest release on the releases page.");
    expect(await readlink(current())).toBe("releases/" + OLD);
    const named = await command(["update", "--tag", "v2027-01-01"]).done();
    expect(named.text).toContain("older than " + OLD);
    expect(named.code).toBe(0);
    expect(await readlink(current())).toBe("releases/v2027-01-01");
    // Nothing was running, so nothing was started.
    expect(await calls()).not.toContain("restart");
  }, 30_000);

  test("keeps the old release when the new one cannot be trusted or used", async () => {
    await setupAndPair();
    const pid = await servicePid();
    for (const [packageOptions, sentence] of [
      [{ tamper: true }, "does not match the release's manifest"],
      [{ wrongSums: true }, "do not match the package's list"],
      [{ program: false }, "does not include the program for paired computers"],
      [{ manifest: { platform: "macos-arm64" } }, "another platform"],
      [{ broken: "browser" }, "does not start here"],
      [{ broken: "program" }, "`cloudchromium` program does not run"]
    ] as const) {
      await page.add(NEW, packageOptions);
      const result = await command(["update"]).done();
      expect([sentence, result.code]).toEqual([sentence, 1]);
      expect(result.text).toContain(sentence);
      await unchanged(pid);
    }
    await page.add(NEW);
    page.files.set("/releases/download/" + NEW + "/update-linux-x86_64.json.sig", Buffer.from("x"));
    expect((await command(["update"]).done()).text).toContain("not signed");
    await unchanged(pid);
  }, 60_000);

  test("puts the old release back when the new service does not run", async () => {
    await setupAndPair();
    await page.add(NEW, { broken: "service" });
    const result = await command(["update"]).done();
    expect(result.code).toBe(1);
    expect(result.text).toContain("did not run with " + NEW + ", so " + OLD + " is in place again and running");
    expect(await readlink(current())).toBe("releases/" + OLD);
    expect(await releases()).toEqual([OLD]);
    expect((await serviceStatus())?.version).toBe(OLD);
  }, 60_000);

  test("runs one at a time, and only on a copy install.sh made", async () => {
    await page.add(NEW);
    const lock = join(root, "update.lock");
    await writeFile(lock, process.pid + " " + await startedAt(process.pid));
    const held = await command(["update"]).done();
    expect(held.text).toContain("Another update or install");
    expect(held.text).toContain("delete " + lock);
    // What a killed update left does not stand in the way, even when its number is in use again.
    for (const left of ["999999999 5", process.pid + " 1", ""]) {
      await writeFile(lock, left);
      expect([left, (await command(["update"]).done()).code]).toEqual([left, 0]);
    }

    const elsewhere = join(at.root, "unpacked");
    await mkdir(elsewhere);
    await writePackage(elsewhere, OLD);
    const result = await command(["update"], {}, elsewhere).done();
    expect(result.code).toBe(1);
    expect(result.text).toContain("not installed by install.sh");
  }, 30_000);

  /** `update` as a process of its own with its own process group, as a shell starts it. */
  function updating() {
    const child = spawn(join(current(), "cloudchromium"), ["update"],
      { env: environment, detached: true, stdio: ["ignore", "pipe", "pipe"] });
    const output = { text: "" };
    child.stdout.on("data", (chunk) => { output.text += String(chunk); });
    child.stderr.on("data", (chunk) => { output.text += String(chunk); });
    const code = new Promise<number | null>((done) => child.once("close", done));
    return { child, output, code };
  }
  const restarts = async () => (await calls()).split("\n").filter((line) => line.startsWith("restart ")).length;
  /** Runs `update` up to the point where the new service has been started and is being checked. */
  async function updateUntilRestarted() {
    const before = await restarts();
    const running = updating();
    for (const end = Date.now() + 20_000; !running.output.text.includes("Restarting") || await restarts() <= before;) {
      if (Date.now() > end) throw new Error("no restart: " + running.output.text);
      await Bun.sleep(20);
    }
    await Bun.sleep(500);
    return running;
  }

  test("finishes its check when the terminal sends Ctrl+C", async () => {
    await setupAndPair();
    await page.add(NEW);
    const running = await updateUntilRestarted();
    // To the whole group, as a terminal does: the restarted service must not get it.
    process.kill(-running.child.pid!, "SIGINT");
    expect(await running.code).toBe(0);
    expect(running.output.text).toContain("Updated from " + OLD + " to " + NEW);
    expect((await serviceStatus())?.version).toBe(NEW);
    expect(await folder()).toEqual(["current", "releases"]);
  }, 60_000);

  test("still goes back when the connection drops during the check", async () => {
    await setupAndPair();
    await page.add(NEW, { broken: "service" });
    const running = await updateUntilRestarted();
    running.child.stdout.destroy();
    running.child.stderr.destroy();
    for (const signal of ["SIGHUP", "SIGTERM", "SIGINT"] as const) process.kill(-running.child.pid!, signal);
    expect(await running.code).toBe(1);
    expect(await readlink(current())).toBe("releases/" + OLD);
    expect(await folder()).toEqual(["current", "releases"]);
    expect(await releases()).toEqual([OLD]);
    expect((await serviceStatus())?.version).toBe(OLD);
  }, 60_000);

  test("goes back at the next run from an update that was killed", async () => {
    await setupAndPair();
    await page.add(NEW, { broken: "service" });
    const running = await updateUntilRestarted();
    process.kill(running.child.pid!, "SIGKILL");
    await running.code;
    expect(await readlink(current())).toBe("releases/" + NEW);
    expect(await folder()).toContain("update.pending");

    const next = await command(["update"]).done();
    expect(next.text).toContain("The update from " + OLD + " to " + NEW + " did not finish.");
    expect(next.text).toContain("did not run with " + NEW + ", so " + OLD + " is in place again and running");
    expect(next.text).not.toContain("Up to date");
    expect(next.code).toBe(1);
    expect(await readlink(current())).toBe("releases/" + OLD);
    expect(await folder()).toEqual(["current", "releases"]);
    expect(await releases()).toEqual([OLD]);
    expect((await serviceStatus())?.version).toBe(OLD);
  }, 60_000);

  test("finishes at the next run an update that was killed, when the new release works", async () => {
    await setupAndPair();
    await page.add(NEW);
    const running = await updateUntilRestarted();
    process.kill(running.child.pid!, "SIGKILL");
    await running.code;
    const next = await command(["update"]).done();
    expect(next.text).toContain(NEW + " is in use. That update is finished.");
    expect(next.text).toContain("Up to date: this is " + NEW + ".");
    expect(next.code).toBe(0);
    expect(await folder()).toEqual(["current", "releases"]);
    expect((await serviceStatus())?.version).toBe(NEW);
  }, 60_000);

  test("restarts the old release when an update stopped before the switch or on the way back", async () => {
    await setupAndPair();
    const pid = await servicePid();
    await installed(NEW);
    await installed(OLD);
    await writeFile(join(root, "update.pending"), JSON.stringify({ from: OLD, to: NEW }));
    const result = await command(["update"]).done();
    expect(result.text).toContain(OLD + " stays in use. Run `update` again");
    expect(result.code).toBe(1);
    expect(await servicePid()).not.toBe(pid);
    expect((await serviceStatus())?.version).toBe(OLD);
    expect(await releases()).toEqual([OLD]);
    expect(await folder()).toEqual(["current", "releases"]);
  }, 60_000);

  test("does not take a Tailscale that does not answer for a broken release", async () => {
    await setupAndPair();
    await page.add(NEW);
    const result = await command(["update"], {
      environment: { ...environment, CC_TEST_NO_ADDRESS: "1" },
      machine: { port: 0, noSandbox: process.getuid!() === 0 },
      runTailscale: async () => { throw new Error("tailscale_unavailable"); }
    }).done();
    expect(result.text).toContain("Updated from " + OLD + " to " + NEW);
    expect(result.code).toBe(0);
    expect((await serviceStatus())?.version).toBe(NEW);
    expect((await serviceStatus())?.address).toBeUndefined();
  }, 60_000);

  test("keeps a release that something still runs", async () => {
    const program = join(root, "releases", OLD, "still-running");
    await copyFile("/bin/sleep", program);
    await chmod(program, 0o755);
    const running = Bun.spawn([program, "60"]);
    try {
      for (const tag of [NEW, "v2027-03-31"]) {
        await page.add(tag);
        expect((await command(["update"]).done()).code).toBe(0);
      }
      expect(await releases()).toEqual([OLD, NEW, "v2027-03-31"]);
    } finally {
      running.kill();
      await running.exited;
    }
    await page.add("v2027-04-30");
    expect((await command(["update"]).done()).code).toBe(0);
    expect(await releases()).toEqual(["v2027-03-31", "v2027-04-30"]);
  }, 30_000);

  test("does not change files when it cannot restart the service", async () => {
    await setupAndPair();
    const pid = await servicePid();
    await page.add(NEW);
    await writeFile(join(systemd, "no-bus"), "");
    const result = await command(["update"]).done();
    expect(result.text).toContain("cannot reach your systemd");
    expect(result.code).toBe(1);
    await rm(join(systemd, "no-bus"));
    await unchanged(pid);
  }, 30_000);
});

describe.skipIf(process.platform !== "linux" || process.arch !== "x64")("disable", () => {
  beforeEach(async () => { await installed("v2027-01-31"); });

  test("removes the service and no file of CloudChromium, whichever copy runs it", async () => {
    await setupAndPair();
    const pid = await servicePid();
    // A second copy, unpacked elsewhere, is what Settings may run; the home folder is reached through a link.
    const other = join(at.root, "other");
    await mkdir(other);
    await writePackage(other, "v2027-02-28");
    const linked = join(at.root, "home link");
    await symlink(at.home, linked);
    const result = await command(["disable"], { environment: { ...environment, HOME: linked } }, other).done();
    expect(result).toEqual({ code: 0, text: "Stopped and removed the service." });
    expect(alive(pid)).toBe(false);
    expect(existsSync(unit())).toBe(false);
    expect(await calls()).toContain("disable --now cloudchromium.service");
    expect(await readlink(current())).toBe("releases/v2027-01-31");
    expect(existsSync(join(root, "releases/v2027-01-31/cloudchromium"))).toBe(true);
    expect(await readlink(join(at.home, ".local/bin/cloudchromium"))).toBe(join(current(), "cloudchromium"));
    expect(existsSync(join(at.stateDirectory, "devices.json"))).toBe(true);

    // And it can be turned on again.
    await setupAndPair();
    expect(existsSync(unit())).toBe(true);
  }, 90_000);
});

describe.skipIf(process.platform !== "linux" || process.arch !== "x64")("uninstall", () => {
  beforeEach(async () => { await installed("v2027-01-31"); });
  const state = () => at.stateDirectory;

  test("removes the service, the command and the files, and keeps the data", async () => {
    await setupAndPair();
    const pid = await servicePid();
    const result = await command(["uninstall"]).done();
    expect(result.code).toBe(0);
    expect(alive(pid)).toBe(false);
    expect(existsSync(unit())).toBe(false);
    expect(existsSync(join(at.home, ".local/bin/cloudchromium"))).toBe(false);
    expect(existsSync(root)).toBe(false);
    expect(result.text).toContain("Kept your profiles, paired browsers and this computer's key in " + state());
    for (const file of ["machine.json", "devices.json", "state.json"]) {
      expect(existsSync(join(state(), file))).toBe(true);
    }
    expect(await calls()).toContain("disable --now cloudchromium.service");
  }, 60_000);

  test("deletes the data only after the word was typed", async () => {
    await setupAndPair();
    const pid = await servicePid();
    const asked: string[] = [];
    const answering = (answer: string | undefined) => ({
      confirm: async (question: string) => { asked.push(question); return answer; }
    });
    for (const [answer, sentence] of [
      ["no", "Nothing was removed."], ["", "Nothing was removed."], [undefined, "typed in a terminal"]
    ] as const) {
      const result = await command(["uninstall", "--delete-data"], answering(answer)).done();
      expect(result.code).toBe(1);
      expect(result.text).toContain(sentence);
      expect(alive(pid)).toBe(true);
      expect(existsSync(unit())).toBe(true);
      expect(existsSync(join(state(), "devices.json"))).toBe(true);
    }
    expect(asked[0]).toContain("sign-ins");
    expect(asked[0]).toContain(state());

    const result = await command(["uninstall", "--delete-data"], answering("delete")).done();
    expect(result.code).toBe(0);
    expect(existsSync(state())).toBe(false);
    expect(existsSync(at.socketDirectory)).toBe(false);
    expect(existsSync(root)).toBe(false);
  }, 60_000);

  test("leaves a unit and a link that are the person's own", async () => {
    const link = join(at.home, ".local/bin/cloudchromium");
    await mkdir(join(at.home, ".local/bin"), { recursive: true });
    await symlink("/usr/bin/true", link);
    await mkdir(join(at.home, ".config/systemd/user"), { recursive: true });
    await writeFile(unit(), "[Service]\nExecStart=/usr/bin/true\n");
    // What a killed install left goes with the rest.
    await mkdir(join(root, ".install.999999999.abc"));
    const result = await command(["uninstall"]).done();
    expect(result.code).toBe(0);
    expect(result.text).toContain("Left " + unit() + ": `setup` did not write it.");
    expect(existsSync(unit())).toBe(true);
    expect(await readlink(link)).toBe("/usr/bin/true");
    expect(await calls()).not.toContain("disable");
    expect(existsSync(root)).toBe(false);
  });

  test("leaves a command of the person's own and files it did not make", async () => {
    await mkdir(join(at.home, ".local/bin"), { recursive: true });
    await writeFile(join(at.home, ".local/bin/cloudchromium"), "mine");
    await writeFile(join(root, "note"), "mine");
    expect((await command(["uninstall"]).done()).code).toBe(0);
    expect(await readFile(join(at.home, ".local/bin/cloudchromium"), "utf8")).toBe("mine");
    expect(await readdir(root)).toEqual(["note"]);
  });
});

describe.skipIf(process.platform !== "linux" || process.arch !== "x64")("a copy for the whole computer", () => {
  const OLD = "v2027-01-31";
  const NEW = "v2027-02-28";
  const system = () => join(at.root, "opt");
  const sudo = () => ({ environment: { ...environment, SUDO_UID: "1000", SUDO_USER: "tester" } });
  let root_: ReturnType<typeof spyOn> | undefined;
  const asRoot = () => { root_ = spyOn(process, "getuid").mockImplementation(() => 0); };
  afterEach(() => { root_?.mockRestore(); root_ = undefined; });

  beforeEach(async () => {
    await installed(OLD);
    await page.add(OLD);
    await fake("apparmor_parser", "#!/bin/sh\necho \"$*\" >>\"$FAKE_SYSTEMD/apparmor\"\n");
    // As the person: the same programs, without root's folders.
    await fake("runuser", `#!/bin/sh
echo "$*" >>"$FAKE_SYSTEMD/runuser"
[ "$1 $2 $3 $4" = "-u tester -- env" ] || exit 1
[ ! -f "$FAKE_SYSTEMD/no-state" ] || case "$*" in *__service-state) echo "broken" >&2; exit 1 ;; esac
shift 4
while [ "$1" = -u ]; do shift 2; done
shift
exec "$@"
`);
  });

  test("is installed by root from the signed release, updated with sudo and removed", async () => {
    root_ = spyOn(process, "getuid").mockImplementation(() => 1000);
    const refused = await command(["system-install"]).done();
    expect(refused.text).toContain("needs sudo");
    expect(existsSync(system())).toBe(false);
    root_.mockRestore();

    asRoot();
    const result = await command(["system-install"], sudo()).done();
    expect(result.text).toContain("Installed " + OLD + " in " + system());
    expect(result.code).toBe(0);
    expect(await readlink(join(system(), "current"))).toBe("releases/" + OLD);
    for (const [name, mode] of [["", 0o755], ["releases", 0o755], ["releases/" + OLD, 0o755],
      ["releases/" + OLD + "/cloudchromium", 0o755], ["releases/" + OLD + "/SHA256SUMS", 0o644]] as const) {
      expect([name, (await stat(join(system(), name))).mode & 0o777]).toEqual([name, mode]);
    }
    const profile = await readFile(join(at.root, "apparmor.d/cloudchromium-machine"), "utf8");
    expect(profile).toContain("profile cloudchromium-machine " + system() + "/releases/*/CloudChromium flags=(unconfined)");
    expect(profile).toContain("userns,");
    expect(await readFile(join(systemd, "apparmor"), "utf8")).toContain("-r ");
    expect(result.text).toContain(join(system(), "current/cloudchromium") + " setup");
    root_!.mockRestore();

    // Setting it up moves the command and the service to the copy in /opt.
    const set = command(["setup"], {}, join(system(), "current"));
    await until(() => set.out.some((line) => line.startsWith("Waiting")), 20_000);
    expect(await readFile(unit(), "utf8")).toContain("ExecStart=\"" + join(system(), "current/cloudchromium"));
    expect(await readlink(join(at.home, ".local/bin/cloudchromium"))).toBe(join(system(), "current/cloudchromium"));
    const paired = browserFor(printedLink(set.out.join("\n")));
    await paired.browser.redeem(paired.code);
    expect(await set.code).toBe(0);

    await page.add(NEW);
    const without = await command(["update"], {}, join(system(), "current")).done();
    expect(without.code).toBe(1);
    expect(without.text).toContain("sudo " + join(system(), "current/cloudchromium") + " update");
    expect(await readlink(join(system(), "current"))).toBe("releases/" + OLD);

    asRoot();
    await writeFile(join(systemd, "no-state"), "");
    page.requested.length = 0;
    const unchecked = await command(["update"], sudo(), join(system(), "current")).done();
    expect(unchecked.text).toContain("The service of tester could not be checked, so nothing was changed.");
    expect(unchecked.code).toBe(1);
    expect(await readdir(join(system(), "releases"))).toEqual([OLD]);
    expect(page.requested.filter((path) => path.endsWith(".tar.gz"))).toEqual([]);
    await rm(join(systemd, "no-state"));

    const updated = await command(["update"], sudo(), join(system(), "current")).done();
    expect(updated.text).toContain("Other users of this computer who use this copy restart theirs");
    expect(updated.text).toContain("Updated from " + OLD + " to " + NEW);
    expect(updated.code).toBe(0);
    expect((await serviceStatus())?.version).toBe(NEW);
    const asked = await readFile(join(systemd, "runuser"), "utf8");
    expect(asked).toContain("XDG_RUNTIME_DIR=/run/user/1000");
    expect(asked).toContain("__browser-check");
    expect(asked).toContain("__restart " + NEW);

    // A release whose service does not run is taken back.
    await page.add("v2027-03-31", { broken: "service" });
    const back = await command(["update"], sudo(), join(system(), "current")).done();
    expect(back.text).toContain("so " + NEW + " is in place again and running");
    expect(await readlink(join(system(), "current"))).toBe("releases/" + NEW);
    expect((await serviceStatus())?.version).toBe(NEW);

    // `system-install` from the older copy in the home folder only renews the profile.
    await rm(join(at.root, "apparmor.d/cloudchromium-machine"));
    const older = await command(["system-install"], sudo()).done();
    expect(older.code).toBe(0);
    expect(older.text).toContain("already has " + NEW + ".");
    expect(older.text).toContain("update --tag " + OLD);
    expect(await readlink(join(system(), "current"))).toBe("releases/" + NEW);
    expect(existsSync(join(at.root, "apparmor.d/cloudchromium-machine"))).toBe(true);

    const removed = await command(["system-uninstall"], sudo(), join(system(), "current")).done();
    expect(removed.code).toBe(0);
    expect(existsSync(system())).toBe(false);
    expect(existsSync(join(at.root, "apparmor.d/cloudchromium-machine"))).toBe(false);
    expect(await readFile(join(systemd, "apparmor"), "utf8")).toContain("-R ");
    root_!.mockRestore();
  }, 90_000);
});
