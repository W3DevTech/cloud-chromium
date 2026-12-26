/**
 * The Linux releases, as `update` and `system-install` read them. A package is
 * accepted only through the release's update manifest, which is checked at least
 * as strictly as the browser's own updater checks it
 * (`cc/update/update_manifest.cc`): the Ed25519 signature over the exact bytes,
 * the platform, a download under this repository's releases and the tag. Then
 * the download must have the size and SHA-256 the manifest names, and every file
 * in it must match the package's `SHA256SUMS`.
 *
 * `infra/machine/install.sh` makes the same checks before there is any program.
 */
import { spawn } from "node:child_process";
import { createHash, createPublicKey, verify } from "node:crypto";
import { constants, readFileSync } from "node:fs";
import { access, mkdir, open, readFile, rename, rm, rmdir, statfs } from "node:fs/promises";
import { join } from "node:path";
import process from "node:process";

/** Where releases are and whose signature counts. Tests pass their own. */
export interface ReleaseSource {
  /** The releases page; downloads are under `<base>/download/<tag>/`. */
  base: string;
  /** PEM. */
  publicKey: string;
}

export const RELEASES: ReleaseSource = {
  base: "https://github.com/W3DevTech/cloud-chromium/releases",
  // The same key as infra/ci/update-signing-public.pem and the browser's updater.
  publicKey: "-----BEGIN PUBLIC KEY-----\n" +
    "MCowBQYDK2VwAyEAmU5Ej8ZUkWhXt++jSz8Ds+l/4TKe7G8nAFxcfjy6SAo=\n" +
    "-----END PUBLIC KEY-----\n"
};

export const PLATFORM = "linux-x86_64";
export const MANIFEST_NAME = "update-" + PLATFORM + ".json";
const RELEASE_FILE = "cloudchromium-release.json";
const LARGEST_MANIFEST_BYTES = 16 * 1024;
const LARGEST_PACKAGE_BYTES = 4 * 1024 * 1024 * 1024;
const REQUEST_TIMEOUT_MS = 30_000;
/** A download that receives nothing for this long is given up. */
const STALL_TIMEOUT_MS = 60_000;

/** A verified manifest. */
export interface Release {
  tag: string;
  url: string;
  size: number;
  sha256: string;
  /** Whether the package holds the `cloudchromium` program. Releases from before it do not. */
  machineProgram: boolean;
  /** Releases older than this are no longer safe to use. */
  minimumTag?: string;
}

export function assetName(tag: string): string {
  return "cloud-chromium-" + tag + "-" + PLATFORM + ".tar.gz";
}

interface Tag {
  date: string;
  sequence: number;
}

/** `vYYYY-MM-DD`, with `.N` for a later release of the same day. */
export function parseTag(text: string): Tag | undefined {
  const parts = /^v(\d{4}-\d{2}-\d{2})(?:\.([1-9]\d{0,2}))?$/.exec(text);
  if (parts === null) return undefined;
  const day = new Date(parts[1] + "T00:00:00Z");
  // Refuses the 30th of February and the like.
  if (Number.isNaN(day.getTime()) || day.toISOString().slice(0, 10) !== parts[1]) return undefined;
  return { date: parts[1]!, sequence: Number(parts[2] ?? 0) };
}

/** Negative when `a` is the older release. Both must be tags. */
export function compareTags(a: string, b: string): number {
  const left = parseTag(a)!;
  const right = parseTag(b)!;
  return left.date === right.date ? left.sequence - right.sequence : left.date < right.date ? -1 : 1;
}

/** Throws a sentence for the person when the manifest may not be trusted or used. */
export function verifyManifest(manifest: Uint8Array, signature: string, source: ReleaseSource): Release {
  const trimmed = signature.replace(/^[ \t\r\n\f\v]+|[ \t\r\n\f\v]+$/g, "");
  // 64 bytes in base64. Node's own decoder passes over what it does not know.
  if (!/^[A-Za-z0-9+/]{86}==$/.test(trimmed) ||
      !verify(null, manifest, createPublicKey(source.publicKey), Buffer.from(trimmed, "base64"))) {
    throw new Error("The release's manifest is not signed by CloudChromium's release key. Nothing was changed.");
  }
  const malformed = () => new Error("The release's manifest cannot be read. Nothing was changed.");
  let found: Record<string, unknown>;
  try {
    found = JSON.parse(new TextDecoder("utf-8", { fatal: true }).decode(manifest)) as Record<string, unknown>;
  } catch {
    throw malformed();
  }
  if (found === null || typeof found !== "object" || Array.isArray(found)) throw malformed();
  const { schema, tag, platform, url, size, sha256, minimumTag } = found;
  if (schema !== 1 || typeof tag !== "string" || parseTag(tag) === undefined || typeof platform !== "string" ||
      typeof url !== "string" || typeof size !== "number" || !Number.isSafeInteger(size) || size <= 0 ||
      size > LARGEST_PACKAGE_BYTES || typeof sha256 !== "string" || !/^[0-9a-f]{64}$/.test(sha256) ||
      !(minimumTag === undefined || minimumTag === null ||
        (typeof minimumTag === "string" && parseTag(minimumTag) !== undefined))) {
    throw malformed();
  }
  if (platform !== PLATFORM) {
    throw new Error("The release's manifest is for another platform. Nothing was changed.");
  }
  // Exactly this repository's asset of this tag, so also no `..`, query or other host.
  if (url !== source.base + "/download/" + tag + "/" + assetName(tag)) {
    throw new Error("The release's manifest points outside CloudChromium's releases. Nothing was changed.");
  }
  return {
    tag, url, size, sha256, machineProgram: found.machineProgram === true,
    ...(typeof minimumTag === "string" ? { minimumTag } : {})
  };
}

/** The verified manifest of the newest release, or of the release `tag` names. */
export async function fetchRelease(source: ReleaseSource, tag?: string): Promise<Release> {
  if (tag !== undefined && parseTag(tag) === undefined) {
    throw new Error("Not a release tag: " + tag + ". A tag looks like v2027-01-31.");
  }
  const from = source.base + (tag === undefined ? "/latest/download/" : "/download/" + tag + "/");
  const missing = tag === undefined
    ? "The latest release has no signed Linux manifest, so it cannot be used here. Releases made after " +
      "the program for paired computers was added have one. Nothing was changed."
    : "There is no Linux release " + tag + " with a signed manifest. Nothing was changed.";
  const manifest = await small(source, from + MANIFEST_NAME, LARGEST_MANIFEST_BYTES, missing);
  const signature = await small(source, from + MANIFEST_NAME + ".sig", 1_024, missing);
  const release = verifyManifest(manifest, new TextDecoder().decode(signature), source);
  if (tag !== undefined && release.tag !== tag) {
    throw new Error("The manifest of " + tag + " names another release, " + release.tag + ". Nothing was changed.");
  }
  return release;
}

export function needsProgram(release: Release): void {
  if (release.machineProgram) return;
  throw new Error("Release " + release.tag + " does not include the program for paired computers, so it cannot " +
    "be used here. Releases made after the program was added include it. Nothing was changed.");
}

async function request(source: ReleaseSource, url: string, signal: AbortSignal): Promise<Response> {
  let response: Response;
  try {
    response = await fetch(url, { signal, redirect: "follow", headers: { "cache-control": "no-cache" } });
  } catch (error) {
    throw new Error("Could not reach " + new URL(url).host + ": " +
      (error instanceof Error ? error.message : String(error)));
  }
  // GitHub sends downloads on to another of its hosts, never to plain HTTP.
  if (new URL(response.url).protocol !== new URL(source.base).protocol) {
    throw new Error("The download was sent on to an address without encryption. Nothing was changed.");
  }
  return response;
}

async function small(
  source: ReleaseSource, url: string, limit: number, missing: string
): Promise<Uint8Array> {
  const response = await request(source, url, AbortSignal.timeout(REQUEST_TIMEOUT_MS));
  if (response.status === 404) throw new Error(missing);
  if (response.status !== 200 || response.body === null) {
    throw new Error("Could not download " + url + " (status " + response.status + ").");
  }
  const chunks: Uint8Array[] = [];
  let length = 0;
  for await (const chunk of response.body as unknown as AsyncIterable<Uint8Array>) {
    length += chunk.length;
    if (length > limit) throw new Error("The release's manifest is too large. Nothing was changed.");
    chunks.push(chunk);
  }
  return Buffer.concat(chunks);
}

/** Writes the package to `path` and checks it against the manifest. */
export async function downloadPackage(source: ReleaseSource, release: Release, path: string): Promise<void> {
  const abort = new AbortController();
  let timer = setTimeout(() => abort.abort(), STALL_TIMEOUT_MS);
  const damaged = () =>
    new Error("The download does not match the release's manifest. Nothing was changed. Try again.");
  const file = await open(path, "w", 0o600);
  try {
    const response = await request(source, release.url, abort.signal);
    if (response.status !== 200 || response.body === null) {
      throw new Error("Could not download " + release.url + " (status " + response.status + ").");
    }
    const hash = createHash("sha256");
    let length = 0;
    for await (const chunk of response.body as unknown as AsyncIterable<Uint8Array>) {
      clearTimeout(timer);
      timer = setTimeout(() => abort.abort(), STALL_TIMEOUT_MS);
      length += chunk.length;
      if (length > release.size) throw damaged();
      hash.update(chunk);
      await file.write(chunk);
    }
    if (length !== release.size || hash.digest("hex") !== release.sha256) throw damaged();
  } catch (error) {
    if (abort.signal.aborted) throw new Error("The download stopped. Nothing was changed. Try again.");
    throw error;
  } finally {
    clearTimeout(timer);
    await file.close();
  }
}

/** What `cloudchromium-release.json` beside a package says, when it is one. */
export function readReleaseFile(folder: string): { tag: string; platform: string } | undefined {
  try {
    const found = JSON.parse(readFileSync(join(folder, RELEASE_FILE), "utf8")) as
      { tag?: unknown; platform?: unknown };
    if (typeof found.tag !== "string" || parseTag(found.tag) === undefined || typeof found.platform !== "string") {
      return undefined;
    }
    return { tag: found.tag, platform: found.platform };
  } catch {
    return undefined;
  }
}

/**
 * Downloads and unpacks a release into `<root>/releases/<tag>.partial` and
 * checks it. The caller moves it into place or deletes it; on an error nothing
 * is left.
 */
export async function stageRelease(
  source: ReleaseSource, release: Release, root: string, write: (line: string) => void
): Promise<string> {
  needsProgram(release);
  const releases = join(root, "releases");
  const archive = join(root, "download", assetName(release.tag));
  const staged = join(releases, release.tag + ".partial");
  await mkdir(releases, { recursive: true });
  await mkdir(join(root, "download"), { recursive: true });
  // The package, its unpacked files and a little room.
  const { bavail, bsize } = await statfs(releases);
  if (bavail * bsize < release.size * 4) {
    throw new Error("Not enough free disk space in " + root + ": about " +
      Math.ceil(release.size * 4 / 1_048_576) + " MB are needed. Nothing was changed.");
  }
  try {
    write("Downloading " + release.tag + " (" + Math.ceil(release.size / 1_048_576) + " MB)...");
    await downloadPackage(source, release, archive);
    await rm(staged, { recursive: true, force: true });
    await mkdir(staged);
    await must(["tar", "-xzf", archive, "-C", staged, "--no-same-owner"], staged,
      "The package could not be unpacked. Check the free disk space. Nothing was changed.");
    await must(["sha256sum", "--strict", "--quiet", "--check", "SHA256SUMS"], staged,
      "The unpacked files do not match the package's list. Nothing was changed.");
    const identity = readReleaseFile(staged);
    if (identity?.tag !== release.tag || identity.platform !== PLATFORM) {
      throw new Error("The package is not the release the manifest names. Nothing was changed.");
    }
    for (const name of ["CloudChromium", "cloudchromium"]) {
      await access(join(staged, name), constants.X_OK).catch(() => {
        throw new Error("The package of " + release.tag + " has no " + name + " to run. Nothing was changed.");
      });
    }
    return staged;
  } catch (error) {
    await rm(staged, { recursive: true, force: true });
    throw error;
  } finally {
    await rm(archive, { force: true });
    await rmdir(join(root, "download")).catch(() => undefined);
  }
}

/** Moves a staged release to its place. The one that is in use is never replaced. */
export async function placeRelease(staged: string, root: string, tag: string): Promise<string> {
  const folder = join(root, "releases", tag);
  await rm(folder, { recursive: true, force: true });
  await rename(staged, folder);
  return folder;
}

/** Runs in `cwd` with this process's own settings for `tar` and `sha256sum`. */
async function must(argv: string[], cwd: string, failure: string): Promise<void> {
  const code = await new Promise<number | null>((done) => {
    const child = spawn(argv[0]!, argv.slice(1), { cwd, stdio: "ignore", env: { ...process.env, LC_ALL: "C" } });
    child.once("error", () => done(null));
    child.once("close", done);
  });
  if (code !== 0) throw new Error(failure);
}

/** The text of a file, or undefined. */
export async function textOf(path: string): Promise<string | undefined> {
  return readFile(path, "utf8").catch(() => undefined);
}
