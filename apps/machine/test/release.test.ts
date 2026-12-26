// What makes a release trusted: the same key and the same rules as the browser's
// updater, and then the size, the hash and the package's own list.
import { afterEach, beforeEach, describe, expect, test } from "bun:test";
import { generateKeyPairSync, sign } from "node:crypto";
import { mkdtemp, readdir, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import {
  compareTags, fetchRelease, parseTag, RELEASES, stageRelease, verifyManifest, type ReleaseSource
} from "../src/release";
import { releasePage, type ReleasePage } from "./fixtures/releases";
import { repository } from "./fixtures/support";

const source = (file: string) => readFile(join(repository, file), "utf8");

describe("the release key and place", () => {
  test("are those of the publisher, the browser's updater and install.sh", async () => {
    const pem = await source("infra/ci/update-signing-public.pem");
    expect(RELEASES.publicKey).toBe(pem);
    const install = await source("infra/machine/install.sh");
    expect(install).toContain("public_key='" + pem.trim() + "'");
    expect(install).toContain("releases='" + RELEASES.base + "'");

    const header = await source("chromium/overlay/chrome/browser/cloud_chrome/update/update_public_key.h");
    const raw = [...header.slice(header.indexOf("kUpdatePublicKey = {")).matchAll(/0x([0-9a-f]{2})/g)]
      .map((match) => parseInt(match[1]!, 16));
    expect(Buffer.from(pem.split("\n")[1]!, "base64").subarray(-32)).toEqual(Buffer.from(raw));
    const manifest = await source("chromium/overlay/chrome/browser/cloud_chrome/update/update_manifest.h");
    expect(manifest.replace(/\s+/g, " ")).toContain("\"" + RELEASES.base + "/download/\"");
  });
});

describe("release tags", () => {
  test("are read and ordered as the browser does", () => {
    for (const bad of ["", "2026-12-17", "v2026-13-01", "v2026-02-30", "v2026-12-17.", "v2026-12-17.0",
      "v2026-12-17x", "v26-12-17", "v2026-1-17", "V2026-12-17", "v2026-12-17\n", "v2026-12-17.1000"]) {
      expect(parseTag(bad)).toBeUndefined();
    }
    expect(compareTags("v2026-12-17", "v2026-12-18")).toBeLessThan(0);
    expect(compareTags("v2026-12-17", "v2026-12-17.2")).toBeLessThan(0);
    expect(compareTags("v2026-12-17.10", "v2026-12-17.9")).toBeGreaterThan(0);
    expect(compareTags("v2027-01-01", "v2026-12-31")).toBeGreaterThan(0);
    expect(compareTags("v2026-12-17", "v2026-12-17")).toBe(0);
  });
});

describe("a manifest", () => {
  const keys = generateKeyPairSync("ed25519");
  const test_: ReleaseSource = {
    base: RELEASES.base, publicKey: keys.publicKey.export({ type: "spki", format: "pem" }) as string
  };
  const tag = "v2026-12-18";
  const good = {
    schema: 1, tag, platform: "linux-x86_64",
    url: RELEASES.base + "/download/" + tag + "/cloud-chromium-" + tag + "-linux-x86_64.tar.gz",
    size: 306_000_000, sha256: "a".repeat(64), minimumTag: null, notes: RELEASES.base + "/tag/" + tag
  };
  const bytes = (value: unknown) => Buffer.from((typeof value === "string" ? value : JSON.stringify(value)) + "\n");
  const signed = (manifest: Buffer) => sign(null, manifest, keys.privateKey).toString("base64");
  const check = (change: Record<string, unknown>) => {
    const manifest = bytes({ ...good, ...change });
    return () => verifyManifest(manifest, signed(manifest), test_);
  };

  test("is accepted when signed, and says whether the package holds the program", () => {
    expect(check({})()).toEqual({
      tag, url: good.url, size: good.size, sha256: good.sha256, machineProgram: false
    });
    expect(check({ machineProgram: true, minimumTag: "v2026-12-17" })())
      .toMatchObject({ machineProgram: true, minimumTag: "v2026-12-17" });
    expect(check({ machineProgram: "yes" })().machineProgram).toBe(false);
    const manifest = bytes(good);
    expect(() => verifyManifest(manifest, signed(manifest) + "\n", test_)).not.toThrow();
  });

  test("is refused when the signature is not of these bytes and this key", () => {
    const manifest = bytes(good);
    const changed = bytes({ ...good, size: good.size + 1 });
    for (const [body, signature, key] of [
      [changed, signed(manifest), test_],
      [manifest, "not base64!", test_],
      [manifest, "", test_],
      [manifest, signed(manifest).replace("==", ""), test_],
      [manifest, signed(manifest) + "AAAA", test_],
      [manifest, signed(manifest), RELEASES]
    ] as const) {
      expect(() => verifyManifest(body, signature, key)).toThrow("not signed by CloudChromium's release key");
    }
  });

  test("is refused for another platform, a download elsewhere or a shape it may not have", () => {
    expect(check({ platform: "macos-arm64" })).toThrow("another platform");
    for (const url of [
      "https://example.com/cloud-chromium-v2026-12-18-linux-x86_64.tar.gz",
      good.url.replace("W3DevTech", "someone"),
      good.url.replaceAll("v2026-12-18", "v2026-12-17"),
      RELEASES.base + "/download/v2026-12-18/../../x.tar.gz",
      good.url.replace("https:", "http:"),
      good.url + "?x=1",
      RELEASES.base + "/download/v2026-12-18/other.tar.gz"
    ]) {
      expect(check({ url })).toThrow("points outside");
    }
    for (const change of [
      { schema: 2 }, { schema: "1" }, { tag: "latest" }, { size: 0 }, { size: -1 }, { size: 1.5 },
      { size: 5 * 1024 * 1024 * 1024 }, { size: "1" }, { sha256: "A".repeat(64) }, { sha256: "a".repeat(63) },
      { minimumTag: 3 }, { minimumTag: "soon" }, { url: 1 }, { platform: undefined }
    ]) {
      expect(check(change)).toThrow("cannot be read");
    }
    for (const text of ["{}", "[1]", "null", "{"]) {
      const manifest = bytes(text);
      expect(() => verifyManifest(manifest, signed(manifest), test_)).toThrow("cannot be read");
    }
  });
});

describe("a release from the page", () => {
  let root: string;
  let page: ReleasePage;
  beforeEach(async () => {
    root = await mkdtemp(join(tmpdir(), "cc-r-"));
    page = await releasePage(root);
  });
  afterEach(async () => {
    page.close();
    await rm(root, { recursive: true, force: true });
  });
  const stage = async (tag?: string) =>
    stageRelease(page.source, await fetchRelease(page.source, tag), join(root, "i"), () => undefined);
  const left = async () => [
    ...await readdir(join(root, "i", "releases")).catch(() => []),
    ...await readdir(join(root, "i", "download")).catch(() => [])
  ];

  test("is the latest one, or the one named, and is unpacked beside its place", async () => {
    await page.add("v2027-01-01");
    await page.add("v2027-02-01");
    expect((await fetchRelease(page.source)).tag).toBe("v2027-02-01");
    expect(await stage("v2027-01-01")).toBe(join(root, "i", "releases", "v2027-01-01.partial"));
    expect(await left()).toEqual(["v2027-01-01.partial"]);
  });

  test("is refused, leaving nothing, when anything does not match", async () => {
    for (const [options, sentence] of [
      [{ tamper: true }, "does not match the release's manifest"],
      [{ manifest: { size: 1 } }, "does not match the release's manifest"],
      [{ manifest: { sha256: "0".repeat(64) } }, "does not match the release's manifest"],
      [{ wrongSums: true }, "do not match the package's list"],
      [{ stamped: "v2027-01-02" }, "not the release the manifest names"],
      [{ program: false }, "does not include the program"],
      [{ program: false, manifest: { machineProgram: true } }, "has no cloudchromium to run"]
    ] as const) {
      await page.add("v2027-01-01", options);
      await expect(stage()).rejects.toThrow(sentence);
      expect(await left()).toEqual([]);
    }
  });

  test("says when there is no such release, and takes no other in its place", async () => {
    await expect(fetchRelease(page.source)).rejects.toThrow("latest release has no signed Linux manifest");
    await expect(fetchRelease(page.source, "v2027-03-01")).rejects.toThrow("There is no Linux release v2027-03-01");
    await expect(fetchRelease(page.source, "../x")).rejects.toThrow("Not a release tag");
    // An old manifest, whole and signed, served under a newer name.
    await page.add("v2027-01-01");
    for (const name of ["update-linux-x86_64.json", "update-linux-x86_64.json.sig"]) {
      page.files.set("/releases/download/v2027-03-01/" + name, page.files.get("/releases/download/v2027-01-01/" + name)!);
    }
    await expect(fetchRelease(page.source, "v2027-03-01")).rejects.toThrow("names another release");
  });
});
