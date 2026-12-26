// What the service says about an old release, and what it keeps of a check.
import { describe, expect, test } from "bun:test";
import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { laterTag, staleSentence, startUpdateChecks, updateNotice } from "../src/update-check";
import { releasePage } from "./fixtures/releases";

describe("an installed release", () => {
  test("is unsafe below the floor, behind below the newest, else fine", () => {
    const known = { latest: "v2027-03-01", minimumTag: "v2027-02-01" };
    expect(updateNotice("v2027-01-31", known)).toMatchObject({ unsafe: true });
    expect(updateNotice("v2027-02-01", known)).toMatchObject({ unsafe: false });
    expect(updateNotice("v2027-03-01", known)).toBeUndefined();
    expect(updateNotice("v2027-03-02", known)).toBeUndefined();
    expect(updateNotice("v2027-01-31", {})).toBeUndefined();
  });

  test("keeps the latest floor, and notes a newest release from long ago", () => {
    expect(laterTag("v2027-02-01", "v2027-01-01")).toBe("v2027-02-01");
    expect(laterTag(undefined, "v2027-01-01")).toBe("v2027-01-01");
    const day = Date.parse("2027-01-01T00:00:00Z");
    expect(staleSentence("v2027-01-01", day + 30 * 86_400_000)).toBeUndefined();
    expect(staleSentence("v2027-01-01", day + 91 * 86_400_000)).toContain("from 2027-01-01");
  });

  test("is checked at once, and the answer kept, the floor even past an older manifest", async () => {
    const root = await mkdtemp(join(tmpdir(), "cloud-chrome-update-check-"));
    const page = await releasePage(root);
    const file = join(root, "update-check.json");
    const failures: unknown[] = [];
    const start = () => startUpdateChecks({ releases: page.source, file, log: (entry) => failures.push(entry) });
    const settled = async (checks: ReturnType<typeof start>, latest: string) => {
      for (let tries = 0; checks.known().latest !== latest; tries++) {
        expect(tries).toBeLessThan(200);
        await Bun.sleep(20);
      }
    };
    try {
      await page.add("v2027-03-01", { manifest: { minimumTag: "v2027-02-01" } });
      const first = start();
      await settled(first, "v2027-03-01");
      await first.stop();
      expect(JSON.parse(await readFile(file, "utf8"))).toEqual({ latest: "v2027-03-01", minimumTag: "v2027-02-01" });
      // A release page that serves an old manifest again does not lower the floor.
      await page.add("v2027-01-01");
      const second = start();
      await settled(second, "v2027-01-01");
      expect(second.known().minimumTag).toBe("v2027-02-01");
      await second.stop();
      expect(failures).toEqual([]);
    } finally {
      page.close();
      await rm(root, { recursive: true, force: true });
    }
  }, 30_000);
});
