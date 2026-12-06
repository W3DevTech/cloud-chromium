import { describe, expect, test } from "bun:test";
import { mkdtempSync, readFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { ControlPlaneLog, EventLog, parseEvents, screenshotName, stepIdFromScreenshot } from "../lib/events";

const temp = () => mkdtempSync(join(tmpdir(), "vnc-events-"));

describe("EventLog", () => {
  test("writes UTC timestamps, video-relative time, step id and screenshot name", () => {
    const dir = temp();
    let now = Date.parse("2026-12-06T10:00:05.250Z");
    const log = new EventLog({ dir, videoStartMs: Date.parse("2026-12-06T10:00:00.000Z"), now: () => now });
    log.step({ stepId: "browser_launch", action: "launch", expected: "alive", actual: "alive", status: "pass", spaceId: "space-1", pageId: "page-1", screenshot: screenshotName(2, "browser_launch"), durationMs: 90 });
    now += 1_000;
    log.note("watchdog", "ok");
    const rows = readFileSync(log.path, "utf8").trim().split("\n").map((line) => JSON.parse(line));
    expect(rows[0]).toMatchObject({ schema: 1, kind: "step", seq: 1, ts: "2026-12-06T10:00:05.250Z", tVideoMs: 5250, stepId: "browser_launch", status: "pass", spaceId: "space-1", pageId: "page-1", screenshot: "screens/02-browser_launch.png" });
    expect(rows[1]).toMatchObject({ kind: "note", seq: 2, tVideoMs: 6250 });
  });

  test("tVideoMs is null until the video start is known, then relative", () => {
    const log = new EventLog({ dir: temp(), now: () => 10_000 });
    expect(log.step({ stepId: "desktop_ready", action: "a", expected: "e", actual: "a", status: "pass" }).tVideoMs).toBeNull();
    log.setVideoStart(4_000);
    expect(log.step({ stepId: "new_tab", action: "a", expected: "e", actual: "a", status: "pass" }).tVideoMs).toBe(6_000);
  });

  test("rejects a bad step id and a skipped step without a reason", () => {
    const log = new EventLog({ dir: temp() });
    expect(() => log.step({ stepId: "Bad Id", action: "a", expected: "e", actual: "a", status: "pass" })).toThrow();
    expect(() => log.step({ stepId: "new_tab", action: "a", expected: "e", actual: "a", status: "skipped" })).toThrow();
  });
});

describe("screenshot names", () => {
  test("round trip and reject foreign names", () => {
    expect(screenshotName(3, "sidebar_visible_default")).toBe("screens/03-sidebar_visible_default.png");
    expect(stepIdFromScreenshot("screens/03-sidebar_visible_default.png")).toBe("sidebar_visible_default");
    expect(stepIdFromScreenshot("03-new_tab.png")).toBe("new_tab");
    expect(stepIdFromScreenshot("notes.png")).toBeUndefined();
    expect(() => screenshotName(1, "Not Valid")).toThrow();
  });
});

describe("parseEvents", () => {
  test("reports malformed rows instead of throwing", () => {
    const good = JSON.stringify({ schema: 1, kind: "step", seq: 1, ts: "t", tVideoMs: 0, stepId: "new_tab", action: "a", expected: "e", actual: "a", status: "pass", durationMs: 1 });
    const parsed = parseEvents([good, "{not json", JSON.stringify({ schema: 2 }), JSON.stringify({ schema: 1, kind: "step", stepId: "X", status: "pass" }), ""].join("\n"));
    expect(parsed.events).toHaveLength(1);
    expect(parsed.errors).toHaveLength(3);
  });
});

describe("ControlPlaneLog", () => {
  test("appends typed rows with video time", () => {
    const dir = temp();
    const log = new ControlPlaneLog(dir, () => 5_000, 1_000);
    log.append("lease", { holder: "agent", epoch: 3, runtimeGeneration: 1 }, "space-9");
    const row = JSON.parse(readFileSync(log.path, "utf8").trim());
    expect(row).toMatchObject({ schema: 1, source: "lease", spaceId: "space-9", tVideoMs: 4000, data: { holder: "agent", epoch: 3 } });
  });
});
