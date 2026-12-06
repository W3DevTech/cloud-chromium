import { describe, expect, test } from "bun:test";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { analyzeRun, parseAllowlist, scanChromeLog, summaryMarkdown } from "../analyze";
import { REQUIRED_STEP_IDS } from "../lib/manifest";
import { writeFakeRun, type FakeRunOptions } from "./helpers";

const allowlistFile = join(import.meta.dir, "..", "allowlist-chrome-errors.txt");

function analyze(options: FakeRunOptions = {}, extra: { allowlist?: string; allowSkips?: string[] } = {}) {
  const dir = mkdtempSync(join(tmpdir(), "vnc-analyze-"));
  writeFakeRun(dir, options);
  const summary = analyzeRun({ runDir: dir, allowlistPath: extra.allowlist ?? allowlistFile, extraAllowedSkips: extra.allowSkips ?? [] });
  return { dir, summary, codes: summary.findings.filter((f) => f.severity === "error").map((f) => f.code) };
}

describe("analyzer", () => {
  test("a complete passing run is ok and summarizes identity", () => {
    const { summary } = analyze();
    expect(summary.ok).toBe(true);
    expect(summary.counts).toMatchObject({ steps: REQUIRED_STEP_IDS.length, fail: 0, skipped: 0, screenshots: REQUIRED_STEP_IDS.length });
    expect(summary.outerSha).toBe("a".repeat(40));
    expect(summary.forkSha).toBe("b".repeat(40));
    expect(summary.linuxBuildRunId).toBe("123");
    expect(summary.firstFailure).toBeNull();
    expect(summary.video).toMatchObject({ present: true, durationSec: 12.5 });
  });

  test("NEGATIVE: a missing step fails the run", () => {
    const { summary, codes } = analyze({ omit: ["sidebar_visible_default"] });
    expect(summary.ok).toBe(false);
    expect(codes).toContain("missing_step");
    expect(summary.findings.find((f) => f.code === "missing_step")?.stepId).toBe("sidebar_visible_default");
  });

  test("NEGATIVE: a screenshot without an event fails the run", () => {
    const { summary, codes } = analyze({ strayScreenshots: ["30-ghost_step.png", "garbage.png"] });
    expect(summary.ok).toBe(false);
    expect(codes.filter((code) => code === "screenshot_without_event")).toHaveLength(2);
  });

  test("NEGATIVE: an event without its screenshot file fails the run", () => {
    const { codes } = analyze({ noScreenshot: ["new_tab"] });
    expect(codes).toContain("screenshot_file_missing");
  });

  test("NEGATIVE: an unexpected ERROR line fails, an allowlisted one does not", () => {
    const unexpected = analyze({ chromeLog: "[10:10:1206/101010.123:ERROR:space_sidebar_controller.cc(88)] dangling observer\n" });
    expect(unexpected.codes).toContain("chrome_log_unexpected");
    expect(unexpected.summary.counts.unexpectedChromeErrors).toBe(1);
    expect(unexpected.summary.unexpectedChromeLines[0]?.source).toContain("space_sidebar_controller.cc");

    const benign = analyze({ chromeLog: "[10:10:1206/101010.123:ERROR:bus.cc(407)] Failed to connect to the bus: no socket\n" });
    expect(benign.summary.ok).toBe(true);
    expect(benign.summary.counts).toMatchObject({ chromeErrors: 1, unexpectedChromeErrors: 0 });
  });

  test("NEGATIVE: FATAL lines and crash signatures fail even if they look like noise", () => {
    expect(analyze({ chromeLog: "[1:1:1206/101010.000:FATAL:gpu_process_host.cc(1)] gpu died\n" }).codes).toContain("chrome_log_unexpected");
    expect(analyze({ chromeLog: "Received signal 11 SEGV_MAPERR 000000000000\n" }).codes).toContain("chrome_log_unexpected");
  });

  test("NEGATIVE: a failed usability assertion fails the run and names the first failure", () => {
    const { summary, codes } = analyze({ status: { new_tab: "fail", tab_close_active_sane: "fail" } });
    expect(codes.filter((code) => code === "step_failed")).toHaveLength(2);
    expect(summary.firstFailure).toMatchObject({ stepId: "new_tab", reason: "synthetic_failure" });
    expect(summary.counts.fail).toBe(2);
  });

  test("NEGATIVE: not_requested and feature_absent are rejected for a step outside the command bar phase", () => {
    for (const reason of ["not_requested", "feature_absent"]) {
      const { summary, codes } = analyze({ status: { new_tab: "skipped" }, skipReasons: { new_tab: reason } });
      expect(summary.ok).toBe(false);
      expect(codes).toContain("unexpected_skip");
      expect(summary.findings.find((f) => f.code === "unexpected_skip")?.stepId).toBe("new_tab");
    }
    // Fixture steps are not exempt either.
    expect(analyze({ status: { signin_dex: "skipped" }, skipReasons: { signin_dex: "not_requested" } }).codes).toContain("unexpected_skip");
  });

  test("command bar steps skipped for not_requested or feature_absent still pass, and the headline shows the count", () => {
    const skips = Object.fromEntries(REQUIRED_STEP_IDS.filter((id) => id.startsWith("command_bar_")).map((id) => [id, "skipped" as const]));
    const reasons = Object.fromEntries(Object.keys(skips).map((id, index) => [id, index % 2 === 0 ? "not_requested" : "feature_absent"]));
    const { summary } = analyze({ status: skips, skipReasons: reasons });
    expect(summary.ok).toBe(true);
    expect(summary.counts.skipped).toBe(8);
    expect(summaryMarkdown(summary)).toContain("## Usability tour: PASS (8 skipped)");
  });

  test("the headline has no skipped suffix when nothing was skipped", () => {
    expect(summaryMarkdown(analyze().summary)).toContain("## Usability tour: PASS\n");
  });

  test("skips: feature_absent and not_requested are allowed, others are not", () => {
    const ok = analyze({ status: { command_bar_open: "skipped" }, skipReasons: { command_bar_open: "feature_absent" } });
    expect(ok.summary.ok).toBe(true);
    expect(ok.summary.counts.skipped).toBe(1);
    const bad = analyze({ status: { signin_dex: "skipped" }, skipReasons: { signin_dex: "fixture_unavailable" } });
    expect(bad.codes).toContain("unexpected_skip");
    const allowed = analyze({ status: { signin_dex: "skipped" }, skipReasons: { signin_dex: "fixture_unavailable" } }, { allowSkips: ["fixture_unavailable"] });
    expect(allowed.summary.ok).toBe(true);
  });

  test("NEGATIVE: missing or empty video, missing meta, empty control-plane log with a fixture", () => {
    expect(analyze({ video: false }).codes).toContain("video_missing");
    expect(analyze({ meta: false }).codes).toContain("meta_missing");
    expect(analyze({ fixtureAvailable: true, controlRows: 0 }).codes).toContain("control_plane_log_empty");
    expect(analyze({ fixtureAvailable: true, controlRows: 3 }).summary.ok).toBe(true);
  });

  test("NEGATIVE: an unreadable allowlist is reported rather than ignored", () => {
    const dir = mkdtempSync(join(tmpdir(), "vnc-allow-"));
    const bad = join(dir, "allow.txt");
    writeFileSync(bad, "# comment\n([unclosed\n");
    expect(analyze({}, { allowlist: bad }).codes).toContain("allowlist_invalid");
    expect(analyze({}, { allowlist: join(dir, "absent.txt") }).codes).toContain("allowlist_missing");
  });

  test("an empty run directory fails on every artifact instead of throwing", () => {
    const dir = mkdtempSync(join(tmpdir(), "vnc-empty-"));
    const summary = analyzeRun({ runDir: dir, allowlistPath: allowlistFile });
    expect(summary.ok).toBe(false);
    const codes = summary.findings.map((f) => f.code);
    expect(codes).toEqual(expect.arrayContaining(["events_missing", "missing_step", "chrome_log_missing", "video_missing", "meta_missing"]));
    rmSync(dir, { recursive: true });
  });

  test("markdown summary lists every step and the failing findings", () => {
    const { summary } = analyze({ status: { new_tab: "fail" } });
    const markdown = summaryMarkdown(summary);
    expect(markdown).toContain("Usability tour: FAIL");
    expect(markdown).toContain("| new_tab | FAIL | synthetic_failure |");
    expect(markdown.match(/^\| [a-z_]+ \|/gm)).toHaveLength(REQUIRED_STEP_IDS.length);
  });
});

describe("chrome log scanning", () => {
  test("allowlist file seed entries compile and only match intended lines", () => {
    const { patterns, errors } = parseAllowlist(readFileSync(allowlistFile, "utf8"));
    expect(errors).toEqual([]);
    expect(patterns.length).toBeGreaterThan(0);
    const scanned = scanChromeLog("[1:1:1206/101010.100:ERROR:cloud_chrome_service.cc(5)] real bug Failed to connect to the bus\n", patterns);
    expect(scanned.unexpected).toHaveLength(1);
    expect(scanChromeLog("[1:1:1206/101010.100:ERROR:bus.cc(407)] Failed to connect to the bus: x\n", patterns)).toMatchObject({ total: 1, unexpected: [] });
  });
  test("INFO and WARNING lines are ignored", () => {
    expect(scanChromeLog("[1:1:1206/101010.100:WARNING:x.cc(1)] meh\n[1:1:1206/101010.100:INFO:x.cc(1)] ok\n", []).total).toBe(0);
  });
});
