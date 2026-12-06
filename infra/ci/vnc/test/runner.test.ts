import { describe, expect, test } from "bun:test";
import { mkdtempSync, readFileSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { EventLog } from "../lib/events";
import { skip, TourRunner, verdict } from "../lib/tour-runner";
import { buildChromeArgs } from "../lib/chrome";
import { copyControlPlaneLog, loadFixture, parseEnvFile } from "../lib/product";
import { ControlPlaneLog } from "../lib/events";

function runner(options: { screenshotFails?: boolean; timeoutMs?: number } = {}) {
  const dir = mkdtempSync(join(tmpdir(), "vnc-runner-"));
  const events = new EventLog({ dir });
  const tour = new TourRunner({
    runDir: dir, events, defaultTimeoutMs: options.timeoutMs ?? 1_000,
    screenshot: (path) => { if (options.screenshotFails) throw new Error("no display"); writeFileSync(path, "png"); },
  });
  const rows = () => readFileSync(events.path, "utf8").trim().split("\n").map((line) => JSON.parse(line));
  return { dir, tour, rows };
}

describe("TourRunner", () => {
  test("records an event and a same-named screenshot for every step", async () => {
    const { tour, rows, dir } = runner();
    await tour.step({ id: "desktop_ready", action: "a", expected: "e" }, async () => verdict({ pass: true, actual: "ok" }));
    const [row] = rows();
    expect(row).toMatchObject({ stepId: "desktop_ready", status: "pass", screenshot: "screens/01-desktop_ready.png" });
    expect(readFileSync(join(dir, row.screenshot), "utf8")).toBe("png");
  });

  test("a failing verdict, a thrown error and a timeout all record fail with a reason", async () => {
    const { tour, rows } = runner({ timeoutMs: 50 });
    await tour.step({ id: "desktop_ready", action: "a", expected: "e" }, async () => verdict({ pass: false, reason: "desktop_not_ready", actual: "no WM" }));
    await tour.step({ id: "browser_launch", action: "a", expected: "e" }, async () => { throw new Error("boom"); });
    await tour.step({ id: "new_tab", action: "a", expected: "e" }, () => new Promise(() => {}));
    expect(rows().map((row) => [row.status, row.reason])).toEqual([["fail", "desktop_not_ready"], ["fail", "exception"], ["fail", "step_timeout"]]);
    expect(tour.failed()).toEqual(["desktop_ready", "browser_launch", "new_tab"]);
  });

  test("a step cannot pass without its screenshot", async () => {
    const { tour, rows } = runner({ screenshotFails: true });
    const status = await tour.step({ id: "desktop_ready", action: "a", expected: "e" }, async () => verdict({ pass: true, actual: "ok" }));
    expect(status).toBe("fail");
    expect(rows()[0]).toMatchObject({ reason: "screenshot_failed" });
    expect(rows()[0].screenshot).toBeUndefined();
  });

  test("dependent steps skip: dependency_failed after a failure, the original reason after a skip", async () => {
    const { tour, rows } = runner();
    await tour.step({ id: "signin_dex", action: "a", expected: "e" }, async () => skip("fixture_unavailable", "no fixture"));
    await tour.step({ id: "control_indicator_human", action: "a", expected: "e", requires: ["signin_dex"] }, async () => { throw new Error("must not run"); });
    await tour.step({ id: "desktop_ready", action: "a", expected: "e" }, async () => verdict({ pass: false, reason: "x", actual: "bad" }));
    await tour.step({ id: "browser_launch", action: "a", expected: "e", requires: ["desktop_ready"] }, async () => { throw new Error("must not run"); });
    const [, second, , fourth] = rows();
    expect(second).toMatchObject({ status: "skipped", reason: "fixture_unavailable" });
    expect(fourth).toMatchObject({ status: "skipped", reason: "dependency_failed" });
  });

  test("rejects steps that are not in the manifest", async () => {
    const { tour } = runner();
    await expect(tour.step({ id: "invented_step", action: "a", expected: "e" }, async () => verdict({ pass: true, actual: "" }))).rejects.toThrow();
  });
});

describe("chrome arguments", () => {
  const base = { binary: "/opt/cloud-chromium/chrome", profileDir: "/tmp/p", crashDir: "/tmp/c", commandBar: false, startUrl: "chrome://cloud-chrome-remote/" };
  test("headful, software GL, logging scoped by vmodule, throwaway profile, start URL last", () => {
    const args = buildChromeArgs(base);
    expect(args).toContain("--no-sandbox");
    expect(args).toContain("--disable-gpu");
    expect(args).toContain("--enable-logging=stderr");
    expect(args).toContain("--v=1");
    expect(args.find((arg) => arg.startsWith("--vmodule="))).toContain("*/cloud_chrome/*=2");
    expect(args).toContain("--user-data-dir=/tmp/p");
    expect(args).not.toContain("--headless");
    expect(args.at(-1)).toBe("chrome://cloud-chrome-remote/");
    expect(args.find((arg) => arg.startsWith("--enable-features="))).toBe("--enable-features=CloudChromeRemoteViewer");
  });
  test("the command bar flag is passed only when requested; sandbox stays on when asked", () => {
    expect(buildChromeArgs({ ...base, commandBar: true }).find((arg) => arg.startsWith("--enable-features="))).toBe("--enable-features=CloudChromeRemoteViewer,CloudChromeCommandBar");
    expect(buildChromeArgs({ ...base, sandbox: true })).not.toContain("--no-sandbox");
  });
});

describe("fixture helpers", () => {
  test("parseEnvFile and loadFixture", () => {
    expect(parseEnvFile("A_B=1\n# no\nC=https://x/dex\n")).toEqual({ A_B: "1", C: "https://x/dex" });
    const dir = mkdtempSync(join(tmpdir(), "vnc-fixture-"));
    expect(loadFixture(dir)).toBeUndefined();
    writeFileSync(join(dir, "client.env"), [
      "CLOUD_CHROME_TEST_DEX_ISSUER=https://127.0.0.1:19443/dex", "CLOUD_CHROME_TEST_PRODUCT_ORIGIN=https://127.0.0.1:18443",
      "CLOUD_CHROME_TEST_REMOTE_URL=http://127.0.0.1:18888/", "CLOUD_CHROME_TEST_CERT_SPKI_PINS=abc=,def=",
    ].join("\n"));
    require("node:fs").mkdirSync(join(dir, "dex"));
    writeFileSync(join(dir, "dex", "credentials.json"), JSON.stringify([{ email: "owner@example.invalid", password: "p-owner-secret" }]));
    const fixture = loadFixture(dir)!;
    expect(fixture.productOrigin).toBe("https://127.0.0.1:18443");
    expect(fixture.secretValues).toContain("p-owner-secret");
  });

  test("control-plane log copy keeps only whitelisted JSON fields and drops free text", () => {
    const dir = mkdtempSync(join(tmpdir(), "vnc-cp-"));
    const source = join(dir, "control-plane.log");
    writeFileSync(source, [
      `{"service":"cloud-chrome-control-plane","runtime":"chromium","spaceId":"space-1","epoch":2,"runtimeGeneration":1,"auth":"Bearer token from CLOUD_CHROME_AUTH_TOKEN","userDataDir":"/home/x/profile"}`,
      "plain text with Bearer abcdefghij1234567890", `{"unrelated":true}`,
    ].join("\n"));
    const log = new ControlPlaneLog(dir);
    expect(copyControlPlaneLog(source, log)).toBe(1);
    const row = readFileSync(log.path, "utf8");
    expect(row).toContain("space-1");
    expect(row).not.toContain("userDataDir");
    expect(row).not.toContain("abcdefghij");
  });
});
