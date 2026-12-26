// A releases page on 127.0.0.1 with its own signing key, holding small packages:
// shell scripts in place of the browser and the program.
import { createHash, generateKeyPairSync, sign } from "node:crypto";
import { chmod, mkdir, mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { join, resolve } from "node:path";
import process from "node:process";
import { repository } from "./support";
import { assetName, MANIFEST_NAME, type ReleaseSource } from "../../src/release";

const installedEntry = resolve(repository, "apps/machine/test/fixtures/installed-entry.ts");

export interface PackageOptions {
  /** Left out: the release has no program, as those from before it was added. */
  program?: boolean;
  /** "service": its service does not start. "browser": its browser does not. "program": it does not run. */
  broken?: "service" | "browser" | "program";
  /** Fields of the manifest to change before it is signed. */
  manifest?: Record<string, unknown>;
  /** Changes the archive after the manifest named it. */
  tamper?: boolean;
  /** A file of the package is changed after `SHA256SUMS` was written. */
  wrongSums?: boolean;
  /** The tag the package's release file says, when not the release's. */
  stamped?: string;
  /** What `cloudchromium` is, when a test wants to see only that it was run. */
  programScript?: string;
}

export async function releasePage(root: string) {
  const { privateKey, publicKey } = generateKeyPairSync("ed25519");
  const files = new Map<string, Uint8Array>();
  const requested: string[] = [];
  let latest: string | undefined;
  const server = Bun.serve({
    hostname: "127.0.0.1",
    port: 0,
    fetch(request) {
      const path = new URL(request.url).pathname;
      requested.push(path);
      const found = latest !== undefined && path.startsWith("/releases/latest/download/")
        ? files.get(path.replace("latest/download", "download/" + latest)) : files.get(path);
      return found === undefined ? new Response("Not Found", { status: 404 }) : new Response(new Uint8Array(found));
    }
  });
  const source: ReleaseSource = {
    base: "http://127.0.0.1:" + server.port + "/releases",
    publicKey: publicKey.export({ type: "spki", format: "pem" }) as string
  };

  const manifestSigned = (tag: string, manifest: Uint8Array) => {
    files.set("/releases/download/" + tag + "/" + MANIFEST_NAME, manifest);
    files.set("/releases/download/" + tag + "/" + MANIFEST_NAME + ".sig",
      Buffer.from(sign(null, manifest, privateKey).toString("base64")));
  };

  /** Adds a release and makes it the latest one. */
  const add = async (tag: string, options: PackageOptions = {}) => {
    const work = await mkdtemp(join(root, "pkg-"));
    const folder = join(work, "package");
    await mkdir(folder);
    await writePackage(folder, options.stamped ?? tag, options);
    const archive = join(work, assetName(tag));
    const packed = Bun.spawn(["tar", "-czf", archive, "-C", folder, "."]);
    if (await packed.exited !== 0) throw new Error("tar failed");
    const bytes = await readFile(archive);
    const url = source.base + "/download/" + tag + "/" + assetName(tag);
    const manifest = {
      schema: 1, tag, platform: "linux-x86_64", url, size: bytes.length,
      sha256: createHash("sha256").update(bytes).digest("hex"), minimumTag: null,
      notes: source.base + "/tag/" + tag,
      ...(options.program === false ? {} : { machineProgram: true }),
      ...options.manifest
    };
    manifestSigned(tag, Buffer.from(JSON.stringify(manifest) + "\n"));
    if (options.tamper) bytes[bytes.length - 20] = bytes[bytes.length - 20]! ^ 1;
    files.set("/releases/download/" + tag + "/" + assetName(tag), bytes);
    latest = tag;
    await rm(work, { recursive: true, force: true });
  };

  return {
    source, add, files, requested, manifestSigned,
    close: () => server.stop(true)
  };
}

/** The files of a package, as a release holds them. */
export async function writePackage(folder: string, tag: string, options: PackageOptions = {}): Promise<void> {
  const write = async (name: string, contents: string) => {
    await writeFile(join(folder, name), contents);
    await chmod(join(folder, name), 0o755);
  };
  await write("CloudChromium", options.broken === "browser"
    ? "#!/bin/sh\necho 'CloudChromium: error while loading shared libraries: libnss3.so' >&2\nexit 127\n"
    : `#!/bin/sh
case "$*" in
  *--version*) echo "CloudChromium 160.0.1.2" ;;
  *--dump-dom*) echo "<html><head><title>started</title></head></html>" ;;
esac
`);
  if (options.program !== false) {
    await write("cloudchromium", options.programScript ?? (options.broken === "program" ? "#!/bin/sh\nexit 1\n" : `#!/bin/sh
here="$(dirname "$(readlink -f "$0")")"
${options.broken === "service" ? "[ \"$1\" != serve ] || exit 1\n" : ""}[ "$1" != version ] || { sed -n 's/.*"tag":"\\([^"]*\\)".*/\\1/p' "$here/cloudchromium-release.json"; exit 0; }
CC_TEST_PROGRAM="$here/cloudchromium" exec '${process.execPath}' --no-env-file '${installedEntry}' "$@"
`));
  }
  await writeFile(join(folder, "cloudchromium-release.json"),
    JSON.stringify({ tag, commit: "0".repeat(40), platform: "linux-x86_64" }) + "\n");
  const listed = ["CloudChromium", ...(options.program === false ? [] : ["cloudchromium"])];
  const sums = await Promise.all(listed.map(async (name) =>
    createHash("sha256").update(await readFile(join(folder, name))).digest("hex") + "  " + name + "\n"));
  await writeFile(join(folder, "SHA256SUMS"), sums.join(""));
  if (options.wrongSums) await write("CloudChromium", "#!/bin/sh\n# changed\n");
}

export type ReleasePage = Awaited<ReturnType<typeof releasePage>>;
