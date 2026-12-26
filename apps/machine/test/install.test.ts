// infra/machine/install.sh against a releases page on 127.0.0.1. The script under
// test is the shipped one with its releases page, key and /opt replaced, and `id`
// says it is not root. One test runs it as shipped against what the release
// script publishes.
import { afterEach, beforeEach, describe, expect, test } from "bun:test";
import { createHash, generateKeyPairSync } from "node:crypto";
import { existsSync } from "node:fs";
import { chmod, mkdir, readdir, readFile, readlink, rm, symlink, writeFile } from "node:fs/promises";
import { join } from "node:path";
import process from "node:process";
import { RELEASES, verifyManifest } from "../src/release";
import { releasePage, writePackage, type PackageOptions, type ReleasePage } from "./fixtures/releases";
import { places, repository, type Places } from "./fixtures/support";

const script = join(repository, "infra/machine/install.sh");
/** Says what it was run for, and which release it is beside. */
const PROGRAM = `#!/bin/sh
here="$(dirname "$(readlink -f "$0")")"
[ "$1" != version ] || { sed -n 's/.*"tag":"\\([^"]*\\)".*/\\1/p' "$here/cloudchromium-release.json"; exit 0; }
echo "ran: $1 from $here"
`;

let at: Places;
let page: ReleasePage;
let bin: string;
beforeEach(async () => {
  at = await places();
  page = await releasePage(at.root);
  bin = join(at.root, "bin");
  await mkdir(bin);
  await fake("id", "echo 1000");
});
afterEach(async () => {
  page.close();
  await at.remove();
});

async function fake(name: string, body: string) {
  await writeFile(join(bin, name), "#!/bin/sh\n" + body + "\n");
  await chmod(join(bin, name), 0o755);
}

const root = () => join(at.home, ".local/share/cloudchromium");
const add = (tag: string, options: PackageOptions = {}) =>
  page.add(tag, { programScript: PROGRAM, ...options });

async function copyOfScript(changes: Record<string, string> = {}): Promise<string> {
  let text = await readFile(script, "utf8");
  const replace = (from: RegExp, to: string) => {
    expect(text).toMatch(from);
    text = text.replace(from, () => to);
  };
  replace(/^releases='.*'$/m, "releases='" + (changes.releases ?? page.source.base) + "'");
  replace(/^protocols='=https'$/m, "protocols='=http'");
  replace(/^system_directory='.*'$/m, "system_directory='" + join(at.root, "opt") + "'");
  replace(/^public_key='[^']*'$/m, "public_key='" + (changes.publicKey ?? page.source.publicKey).trim() + "'");
  const copy = join(at.root, "install.sh");
  await writeFile(copy, text);
  return copy;
}

/** As `curl … | sh -s -- <args>` runs it: the script on the shell's input. */
async function install(args: string[] = [], file?: string, extra: Record<string, string> = {}) {
  const child = Bun.spawn(["sh", "-s", "--", ...args], {
    cwd: at.work,
    env: { PATH: bin + ":/usr/bin:/bin", HOME: at.home, TMPDIR: at.work, ...extra },
    stdin: Bun.file(file ?? await copyOfScript()),
    stdout: "pipe", stderr: "pipe"
  });
  const [out, err, code] = await Promise.all([
    new Response(child.stdout).text(), new Response(child.stderr).text(), child.exited
  ]);
  return { code, out, err };
}

/** Nothing of an installation, and no half of one. */
async function nothingInstalled() {
  expect(await readdir(root()).catch(() => [])).toSatisfy(
    (names: string[]) => names.every((name) => name === "releases"));
  expect(await readdir(join(root(), "releases")).catch(() => [])).toEqual([]);
  expect(existsSync(join(at.home, ".local/bin/cloudchromium"))).toBe(false);
}

describe.skipIf(process.platform !== "linux" || process.arch !== "x64")("install.sh", () => {
  test("installs the latest release, links the command and runs setup", async () => {
    await add("v2027-01-31");
    const result = await install();
    expect(result.err.replace(/[#\s\d.%=O-]+/g, "")).toBe("");
    expect(result.code).toBe(0);
    expect(result.out).toContain("Installed CloudChromium v2027-01-31 in " + root());
    expect(result.out).toContain("ran: setup from " + join(root(), "releases/v2027-01-31"));
    expect(await readlink(join(root(), "current"))).toBe("releases/v2027-01-31");
    expect(await readlink(join(at.home, ".local/bin/cloudchromium")))
      .toBe(join(root(), "current/cloudchromium"));
    expect((await readdir(root())).sort()).toEqual(["current", "releases"]);

    // Again: nothing is downloaded, the installed copy is set up.
    page.requested.length = 0;
    const again = await install();
    expect(again.code).toBe(0);
    expect(again.out).toContain("CloudChromium v2027-01-31 is already installed.");
    expect(again.out).toContain("ran: setup");
    expect(page.requested).toEqual([]);
    const other = await install(["--tag", "v2027-02-28"]);
    expect(other.out).toContain("cloudchromium update --tag v2027-02-28");
    expect(page.requested).toEqual([]);
  });

  test("says when the newest release offered is old, and not when it is named", async () => {
    await add("v2026-01-31");
    const offered = await install();
    expect(offered.code).toBe(0);
    expect(offered.out).toMatch(/Note: the newest release offered, v2026-01-31, is \d+ days old/);
    await rm(root(), { recursive: true });
    const named = await install(["--tag", "v2026-01-31"]);
    expect(named.code).toBe(0);
    expect(named.out).not.toContain("days old");
  }, 30_000);

  test("installs the release it is told to, under XDG_DATA_HOME when set", async () => {
    await add("v2027-01-31");
    await add("v2027-02-28");
    const data = join(at.root, "data home");
    const result = await install(["--tag", "v2027-01-31"], undefined, { XDG_DATA_HOME: data });
    expect(result.code).toBe(0);
    expect(await readlink(join(data, "cloudchromium/current"))).toBe("releases/v2027-01-31");
  });

  test("leaves a link of the person's own where the command would go, and renews its own", async () => {
    await add("v2027-01-31");
    const link = join(at.home, ".local/bin/cloudchromium");
    await mkdir(join(at.home, ".local/bin"), { recursive: true });
    await symlink("/usr/bin/true", link);
    const result = await install();
    expect(result.code).toBe(0);
    expect(result.out).toContain("Not making the command");
    expect(await readlink(link)).toBe("/usr/bin/true");

    await rm(link);
    await symlink(join(root(), "releases/v2026-12-01/cloudchromium"), link);
    expect((await install()).code).toBe(0);
    expect(await readlink(link)).toBe(join(root(), "current/cloudchromium"));
  });

  test("leaves nothing behind when the connection drops, and removes what a kill left", async () => {
    await add("v2027-01-31");
    const working = () => readdir(root()).then((names) => names.filter((name) => name.startsWith(".install.")));
    // The hangup arrives while the package is being unpacked.
    await fake("tar", "kill -HUP $PPID; exit 1");
    const dropped = await install();
    expect(dropped.code).toBe(129);
    expect(await working()).toEqual([]);
    await rm(join(bin, "tar"));

    // Left by a kill or a power cut; the one of a process that still runs is another install's.
    const running = ".install." + process.pid + ".abc";
    for (const name of [".install.999999999.abc", ".install.bctOcr", running]) await mkdir(join(root(), name));
    expect((await install()).code).toBe(0);
    expect(await working()).toEqual([running]);
  });

  test("leaves a file of the person's own where the command would go", async () => {
    await add("v2027-01-31");
    await mkdir(join(at.home, ".local/bin"), { recursive: true });
    await writeFile(join(at.home, ".local/bin/cloudchromium"), "mine");
    const result = await install();
    expect(result.out).toContain("Not making the command");
    expect(await readFile(join(at.home, ".local/bin/cloudchromium"), "utf8")).toBe("mine");
  });

  test("installs nothing from a release it cannot trust or use", async () => {
    const tag = "v2027-01-31";
    for (const [options, sentence] of [
      [{ tamper: true }, "does not match the release's manifest"],
      [{ manifest: { size: 100 } }, "The download failed|does not match"],
      [{ manifest: { sha256: "0".repeat(64) } }, "does not match the release's manifest"],
      [{ wrongSums: true }, "do not match the package's list"],
      [{ stamped: "v2027-01-30" }, "not the release the manifest names"],
      [{ program: false }, "does not include the program for paired computers"],
      [{ program: false, manifest: { machineProgram: true } }, "has no cloudchromium program"],
      [{ manifest: { platform: "macos-arm64" } }, "another platform"],
      [{ manifest: { url: "https://example.com/x.tar.gz" } }, "points outside"],
      [{ manifest: { schema: 2 } }, "cannot be read"],
      [{ manifest: { sha256: "x" } }, "cannot be read"],
      [{ manifest: { size: "12" } }, "cannot be read"],
      [{ manifest: { extra: { tag: "v2027-01-30" } } }, "cannot be read"]
    ] as const) {
      await add(tag, options);
      const result = await install();
      expect([options, result.code]).toEqual([options, 1]);
      expect(result.err).toMatch(new RegExp(sentence));
      await nothingInstalled();
    }
  }, 30_000);

  test("installs nothing from a manifest that was changed or signed by another key", async () => {
    await add("v2027-01-31");
    const path = "/releases/download/v2027-01-31/update-linux-x86_64.json";
    const manifest = page.files.get(path)!;
    page.files.set(path, Buffer.from(Buffer.from(manifest).toString().replace("2027-01-31", "2027-01-30")));
    expect((await install()).err).toContain("not signed by CloudChromium's release key");
    page.files.set(path, manifest);
    page.files.set(path + ".sig", Buffer.from("nonsense"));
    expect((await install()).err).toContain("not signed");
    await add("v2027-01-31");
    const other = generateKeyPairSync("ed25519").publicKey.export({ type: "spki", format: "pem" }) as string;
    expect((await install([], await copyOfScript({ publicKey: other }))).err).toContain("not signed");
    await nothingInstalled();
  });

  test("says when the release is not there, or is not the one named", async () => {
    expect((await install()).err).toContain("latest release has no signed Linux manifest");
    expect((await install(["--tag", "v2027-03-01"])).err).toContain("There is no Linux release v2027-03-01");
    await add("v2027-01-31");
    for (const name of ["update-linux-x86_64.json", "update-linux-x86_64.json.sig"]) {
      page.files.set("/releases/download/v2027-03-01/" + name, page.files.get("/releases/download/v2027-01-31/" + name)!);
    }
    expect((await install(["--tag", "v2027-03-01"])).err).toContain("names another release, v2027-01-31");
    await nothingInstalled();
  });

  test("refuses root, other computers, old libraries and words it does not know", async () => {
    await add("v2027-01-31");
    for (const [args, name, body, sentence] of [
      [[], "id", "echo 0", "Do not run this as root"],
      [[], "uname", "[ \"$1\" = -m ] && echo aarch64 || echo Linux", "Linux x64 computers only"],
      [[], "getconf", "echo 'glibc 2.17'", "needs glibc 2.25 or newer; this system has 2.17"],
      [[], "getconf", "exit 1", "another C library"],
      [[], "openssl", "echo 'OpenSSL 1.1.1f'", "needs OpenSSL 3 or newer"],
      [["--tag"], "", "", "--tag needs a release"],
      [["--tag", "v2027-13-01"], "", "", "Not a release tag"],
      [["--tag", "x; rm -rf /"], "", "", "Not a release tag"],
      [["--force"], "", "", "Unknown argument"]
    ] as const) {
      await fake("id", "echo 1000");
      if (name !== "") await fake(name, body);
      const result = await install([...args]);
      expect([sentence, result.code]).toEqual([sentence, 1]);
      expect(result.err).toContain(sentence);
      if (name !== "" && name !== "id") await Bun.file(join(bin, name)).delete();
    }
    await nothingInstalled();
  });

  test("runs nothing when only part of the script arrived", async () => {
    await add("v2027-01-31");
    const copy = await copyOfScript();
    const whole = await readFile(copy, "utf8");
    // Every cut near the end, up to the script without its closing brace, and one in the middle.
    const end = whole.lastIndexOf("}");
    const cuts = [Math.floor(whole.length / 2), ...Array.from({ length: 90 }, (_, index) => end - index)];
    for (const cut of cuts) {
      await writeFile(copy, whole.slice(0, cut));
      const result = await install(["--tag", "v2027-01-31"], copy);
      expect([cut, result.out]).toEqual([cut, ""]);
    }
    expect(page.requested).toEqual([]);
    await nothingInstalled();
    // The whole of it, with or without the last line break, does run.
    await writeFile(copy, whole.trimEnd());
    expect((await install([], copy)).out).toContain("Installed CloudChromium v2027-01-31");
  }, 30_000);

  test("accepts what the release script publishes, and so does `update`", async () => {
    const tag = "v2027-01-31";
    const input = join(at.root, "in");
    const bundle = join(at.root, "bundle");
    const runner = join(at.root, "runner");
    for (const folder of [input, bundle, runner]) await mkdir(folder);
    await writePackage(bundle, tag, { program: false });
    await writeFile(join(bundle, "libfake.so"), "\x7fELF\n");
    await writeFile(join(at.root, "program"), PROGRAM);
    const key = generateKeyPairSync("ed25519");
    const publicKey = key.publicKey.export({ type: "spki", format: "pem" }) as string;
    await writeFile(join(at.root, "key.pub"), publicKey);
    await writeFile(join(at.root, "switch-on"), "on\n");
    await fake("gh", "[ \"$2\" = view ] && echo '{\"isDraft\":true,\"assets\":[]}'; exit 0");
    const run = async (argv: string[], env: Record<string, string>) => {
      const child = Bun.spawn(argv, { cwd: repository, env, stdout: "pipe", stderr: "pipe" });
      const [err, code] = await Promise.all([new Response(child.stderr).text(), child.exited]);
      expect([argv[0], code === 0 ? "" : err]).toEqual([argv[0], ""]);
    };
    await run(["tar", "-czf", join(input, "linux-worker.tar.gz"), "-C", bundle, "."], { PATH: "/usr/bin:/bin" });
    const commit = Bun.spawnSync(["git", "rev-parse", "HEAD"], { cwd: repository }).stdout.toString().trim();
    // The stand-in package has no real program to read a glibc version from.
    await fake("readelf", "[ \"$2\" = -V ] || echo ' 1: 0 0 FUNC GLOBAL DEFAULT UND memcpy@GLIBC_2.17'");
    const env = {
      CLOUDCHROMIUM_MACHINE_SWITCH: join(at.root, "switch-on"), PATH: bin + ":/usr/bin:/bin", HOME: at.home,
      RELEASE_TAG: tag, GITHUB_SHA: commit, GITHUB_REPOSITORY: "W3DevTech/cloud-chromium", RUNNER_TEMP: runner
    };
    const publish = (phase: string, ...args: string[]) =>
      ["bash", "infra/ci/publish-release-platform.sh", phase, "linux", ...args];
    const made = join(runner, "release-package");
    await run(publish("package", input), { ...env, CLOUDCHROMIUM_MACHINE_PROGRAM: join(at.root, "program") });
    const archive = join(made, "cloud-chromium-" + tag + "-linux-x86_64.tar.gz");
    await run(publish("sign", made), {
      ...env,
      EXPECTED_SHA256: createHash("sha256").update(await readFile(archive)).digest("hex"),
      LINUX_GLIBC: "2.17",
      CLOUDCHROMIUM_UPDATE_SIGNING_KEY: key.privateKey.export({ type: "pkcs8", format: "pem" }) as string,
      UPDATE_SIGNING_PUBLIC_KEY: join(at.root, "key.pub")
    });
    const assets = join(runner, "release-assets-linux");

    const manifest = await readFile(join(assets, "update-linux-x86_64.json"));
    const signature = await readFile(join(assets, "update-linux-x86_64.json.sig"), "utf8");
    expect(verifyManifest(manifest, signature, { base: RELEASES.base, publicKey }))
      .toMatchObject({ tag, machineProgram: true });

    // A `curl` that serves those files for the real releases page.
    await fake("curl", `out=; url=; code=
while [ $# -gt 0 ]; do
  case "$1" in
    -o) out=$2; shift ;;
    -w) code=200; shift ;;
    --proto | --proto-redir | --connect-timeout | --max-time | --max-filesize | --speed-limit | --speed-time) shift ;;
    https://*) url=$1 ;;
  esac
  shift
done
cp "${assets}/\${url##*/}" "$out"
printf '%s' "$code"`);
    const copy = await copyOfScript({ releases: RELEASES.base, publicKey });
    await writeFile(copy, (await readFile(copy, "utf8")).replace("protocols='=http'", "protocols='=https'"));
    const result = await install([], copy);
    expect(result.err).toBe("");
    expect(result.out).toContain("Installed CloudChromium " + tag);
    expect(result.out).toContain("ran: setup");
  });
});
