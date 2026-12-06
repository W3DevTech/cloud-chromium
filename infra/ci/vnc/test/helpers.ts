import { mkdirSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { EventLog, screenshotName, type StepStatus } from "../lib/events";
import { TOUR_STEPS } from "../lib/manifest";

export interface FakeRunOptions {
  /** Step ids to leave out of events.jsonl entirely. */
  omit?: string[];
  /** Per-step status override; others pass. Skips need a reason via `skipReasons`. */
  status?: Record<string, StepStatus>;
  skipReasons?: Record<string, string>;
  /** Step ids whose screenshot file is not written. */
  noScreenshot?: string[];
  /** Extra screenshot files with no event. */
  strayScreenshots?: string[];
  chromeLog?: string;
  video?: boolean;
  meta?: boolean;
  controlRows?: number;
  fixtureAvailable?: boolean;
}

const PNG_STUB = Buffer.from("89504e470d0a1a0a", "hex");

export function writeFakeRun(dir: string, options: FakeRunOptions = {}): void {
  mkdirSync(join(dir, "screens"), { recursive: true });
  const log = new EventLog({ dir, videoStartMs: 1_000, now: (() => { let t = 2_000; return () => (t += 500); })() });
  TOUR_STEPS.forEach((spec, index) => {
    if (options.omit?.includes(spec.id)) return;
    const status = options.status?.[spec.id] ?? "pass";
    const screenshot = screenshotName(index + 1, spec.id);
    log.step({
      stepId: spec.id, action: "a", expected: "e", actual: status === "fail" ? "it broke" : "fine", status,
      ...(status === "skipped" ? { reason: options.skipReasons?.[spec.id] ?? "feature_absent" } : {}),
      ...(status === "fail" ? { reason: "synthetic_failure" } : {}),
      screenshot,
    });
    if (!options.noScreenshot?.includes(spec.id)) writeFileSync(join(dir, screenshot), PNG_STUB);
  });
  for (const name of options.strayScreenshots ?? []) writeFileSync(join(dir, "screens", name), PNG_STUB);
  writeFileSync(join(dir, "chrome.log"), options.chromeLog ?? "[1:1:1206/101010.000:INFO:foo.cc(1)] started\n");
  if (options.video !== false) {
    writeFileSync(join(dir, "session.mp4"), "x");
    writeFileSync(join(dir, "video.json"), JSON.stringify({ present: true, durationSec: 12.5, sizeBytes: 1234, startedAt: "2026-12-06T10:00:00.000Z" }));
  }
  if (options.meta !== false) {
    writeFileSync(join(dir, "meta.json"), JSON.stringify({
      schema: 1, outerSha: "a".repeat(40), outerState: "clean", forkSha: "b".repeat(40), linuxBuildRunId: "123",
      platform: { os: "Ubuntu 24.04", kernel: "Linux 6.8", arch: "x64", runnerImage: "20261201.1" },
      fixture: { available: options.fixtureAvailable ?? false },
    }));
  }
  writeFileSync(join(dir, "control-plane.jsonl"),
    Array.from({ length: options.controlRows ?? 0 }, (_, i) => JSON.stringify({ schema: 1, source: "lease", data: { i } })).join("\n") + "\n");
  writeFileSync(join(dir, "system.tsv"), "utc\tp\n2026-12-06T10:00:00Z\t3\n2026-12-06T10:00:05Z\t4\n");
}
