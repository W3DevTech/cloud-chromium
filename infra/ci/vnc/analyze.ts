#!/usr/bin/env bun
/**
 * Analyzer for a (redacted) tour run directory.
 *
 *   bun analyze.ts RUN_DIR [--allowlist FILE] [--summary-out FILE] [--github-summary] [--allow-skip REASON]...
 *
 * Fails (exit 1) on: missing steps, failed usability assertions, unexpected
 * skips (not_requested and feature_absent are accepted only for command bar
 * steps; --allow-skip reasons are accepted for any step), screenshots without events, events without screenshots, unexpected
 * ERROR/FATAL lines in chrome.log, or a missing/empty video. Always writes
 * summary.json so the cause is inspectable.
 */
import { appendFileSync, existsSync, readdirSync, readFileSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { ALLOWED_SKIP_REASONS, parseEvents, stepIdFromScreenshot, type StepEvent } from "./lib/events";
import { REQUIRED_STEP_IDS, stepSpec } from "./lib/manifest";
import type { RunMeta } from "./lib/meta";

export type Severity = "error" | "warning";

export interface Finding {
  severity: Severity;
  code: string;
  message: string;
  stepId?: string;
}

export interface ChromeLogLine {
  severity: "ERROR" | "FATAL";
  source: string;
  text: string;
}

export interface AnalyzeOptions {
  runDir: string;
  allowlistPath?: string;
  extraAllowedSkips?: string[];
}

export interface Summary {
  schema: 1;
  ok: boolean;
  counts: { steps: number; pass: number; fail: number; skipped: number; screenshots: number; chromeErrors: number; unexpectedChromeErrors: number; controlPlaneRows: number; systemSamples: number };
  firstFailure: { stepId: string; reason: string | null; actual: string; tVideoMs: number | null } | null;
  failures: Array<{ stepId: string; reason: string | null; actual: string }>;
  findings: Finding[];
  steps: Array<{ stepId: string; status: string; reason: string | null; tVideoMs: number | null }>;
  video: { present: boolean; durationSec: number | null; sizeBytes: number | null; startedAt: string | null };
  meta: Partial<RunMeta> | null;
  /** Fields promoted from meta for quick reading. */
  outerSha: string | null;
  outerState: string | null;
  forkSha: string | null;
  linuxBuildRunId: string | null;
  platform: RunMeta["platform"] | null;
  unexpectedChromeLines: ChromeLogLine[];
}

const CHROME_LINE = /^\[\d+:\d+:\d{4}\/\d{6}(?:\.\d+)?:(ERROR|FATAL):([^\]]*)\]\s?(.*)$/;
const CRASH_SIGNATURES = [/\bReceived signal \d+/, /\bCheck failed:/, /Segmentation fault/, /\bSIGSEGV\b/];

/** Parse allowlist lines: `#` comments and blanks are skipped; every other line is a regex source. */
export function parseAllowlist(text: string): { patterns: RegExp[]; errors: string[] } {
  const patterns: RegExp[] = [];
  const errors: string[] = [];
  text.split("\n").forEach((line, index) => {
    const trimmed = line.trim();
    if (trimmed === "" || trimmed.startsWith("#")) return;
    try {
      patterns.push(new RegExp(trimmed));
    } catch {
      errors.push(`allowlist line ${index + 1} is not a valid regular expression`);
    }
  });
  return { patterns, errors };
}

export function scanChromeLog(text: string, allowlist: RegExp[]): { total: number; unexpected: ChromeLogLine[] } {
  let total = 0;
  const unexpected: ChromeLogLine[] = [];
  for (const line of text.split("\n")) {
    const match = CHROME_LINE.exec(line);
    const isCrashSignature = CRASH_SIGNATURES.some((pattern) => pattern.test(line));
    if (!match && !isCrashSignature) continue;
    total += 1;
    if (allowlist.some((pattern) => pattern.test(line))) continue;
    unexpected.push({
      severity: match ? (match[1] as "ERROR" | "FATAL") : "FATAL",
      source: match ? match[2]! : "crash-signature",
      text: line.slice(0, 240),
    });
  }
  return { total, unexpected };
}

function readJson<T>(path: string): T | undefined {
  try {
    return JSON.parse(readFileSync(path, "utf8")) as T;
  } catch {
    return undefined;
  }
}

function countLines(path: string): number {
  return existsSync(path) ? readFileSync(path, "utf8").split("\n").filter((line) => line.trim() !== "").length : 0;
}

export function analyzeRun(options: AnalyzeOptions): Summary {
  const { runDir } = options;
  const findings: Finding[] = [];
  const add = (severity: Severity, code: string, message: string, stepId?: string) => findings.push({ severity, code, message, ...(stepId ? { stepId } : {}) });
  // not_requested / feature_absent are legitimate only for command bar steps (the opt-in feature); any
  // other step skipped for those reasons is a broken tour. --allow-skip reasons apply to every step.
  const extraSkips = new Set<string>(options.extraAllowedSkips ?? []);
  const skipAllowed = (stepId: string, reason: string) =>
    extraSkips.has(reason) || (stepSpec(stepId)?.phase === "command_bar" && (ALLOWED_SKIP_REASONS as readonly string[]).includes(reason));

  const eventsPath = join(runDir, "events.jsonl");
  const steps: StepEvent[] = [];
  if (!existsSync(eventsPath)) {
    add("error", "events_missing", "events.jsonl is absent");
  } else {
    const parsed = parseEvents(readFileSync(eventsPath, "utf8"));
    for (const error of parsed.errors) add("error", "events_malformed", error);
    for (const event of parsed.events) if (event.kind === "step") steps.push(event);
  }

  const seen = new Map<string, StepEvent>();
  for (const step of steps) {
    if (seen.has(step.stepId)) add("error", "duplicate_step", `step ${step.stepId} was recorded more than once`, step.stepId);
    seen.set(step.stepId, step);
  }
  for (const id of REQUIRED_STEP_IDS) {
    if (!seen.has(id)) add("error", "missing_step", `required step ${id} never ran`, id);
  }
  for (const step of steps) {
    if (!REQUIRED_STEP_IDS.includes(step.stepId)) add("warning", "unknown_step", `step ${step.stepId} is not in the manifest`, step.stepId);
    if (step.status === "fail") add("error", "step_failed", `${step.stepId} failed: ${step.reason ?? "no reason"}: ${step.actual}`, step.stepId);
    if (step.status === "skipped" && !skipAllowed(step.stepId, step.reason ?? "")) {
      add("error", "unexpected_skip", `${step.stepId} was skipped with reason ${step.reason ?? "none"}`, step.stepId);
    }
  }

  const screensDir = join(runDir, "screens");
  const screenshots = existsSync(screensDir) ? readdirSync(screensDir).filter((name) => name.endsWith(".png")) : [];
  for (const file of screenshots) {
    const id = stepIdFromScreenshot(file);
    const step = id ? seen.get(id) : undefined;
    if (!step) add("error", "screenshot_without_event", `screens/${file} has no matching step event`, id);
    else if (step.screenshot !== `screens/${file}`) add("error", "screenshot_mismatch", `screens/${file} is not the screenshot recorded by ${step.stepId}`, step.stepId);
  }
  for (const step of steps) {
    if (!step.screenshot) add("error", "event_without_screenshot", `${step.stepId} recorded no screenshot`, step.stepId);
    else if (!existsSync(join(runDir, step.screenshot))) add("error", "screenshot_file_missing", `${step.screenshot} is recorded but absent`, step.stepId);
  }

  const logPath = join(runDir, "chrome.log");
  let chromeErrors = 0;
  let unexpected: ChromeLogLine[] = [];
  if (!existsSync(logPath)) {
    add("error", "chrome_log_missing", "chrome.log is absent");
  } else {
    const allowlistText = options.allowlistPath && existsSync(options.allowlistPath) ? readFileSync(options.allowlistPath, "utf8") : "";
    if (options.allowlistPath && !existsSync(options.allowlistPath)) add("error", "allowlist_missing", `allowlist ${options.allowlistPath} not found`);
    const allowlist = parseAllowlist(allowlistText);
    for (const error of allowlist.errors) add("error", "allowlist_invalid", error);
    const scanned = scanChromeLog(readFileSync(logPath, "utf8"), allowlist.patterns);
    chromeErrors = scanned.total;
    unexpected = scanned.unexpected;
    if (unexpected.length > 0) add("error", "chrome_log_unexpected", `${unexpected.length} unexpected ERROR/FATAL lines in chrome.log (first: ${unexpected[0]!.text.slice(0, 120)})`);
  }

  const video = readJson<{ present?: boolean; durationSec?: number; sizeBytes?: number; startedAt?: string }>(join(runDir, "video.json"));
  const videoOk = video?.present === true && (video.durationSec ?? 0) > 0 && (video.sizeBytes ?? 0) > 0;
  if (!videoOk) add("error", "video_missing", "session.mp4 is absent, empty or has no duration (video.json)");
  else if (!existsSync(join(runDir, "session.mp4"))) add("error", "video_missing", "video.json reports a video but session.mp4 is absent");

  const meta = readJson<RunMeta>(join(runDir, "meta.json"));
  if (!meta) add("error", "meta_missing", "meta.json is absent or unreadable");
  const controlRows = countLines(join(runDir, "control-plane.jsonl"));
  if (meta?.fixture.available && controlRows === 0) add("error", "control_plane_log_empty", "the fixture was available but control-plane.jsonl has no rows");
  const systemSamples = Math.max(0, countLines(join(runDir, "system.tsv")) - 1);
  if (systemSamples < 2) add("warning", "system_samples_few", `system.tsv has ${systemSamples} samples`);
  if (steps.some((step) => step.tVideoMs === null)) add("warning", "video_offset_unknown", "some events have no video-relative time");

  const failures = steps.filter((step) => step.status === "fail").map((step) => ({ stepId: step.stepId, reason: step.reason ?? null, actual: step.actual }));
  const firstFail = steps.find((step) => step.status === "fail");
  const ok = !findings.some((finding) => finding.severity === "error");
  return {
    schema: 1,
    ok,
    counts: {
      steps: steps.length,
      pass: steps.filter((step) => step.status === "pass").length,
      fail: failures.length,
      skipped: steps.filter((step) => step.status === "skipped").length,
      screenshots: screenshots.length,
      chromeErrors,
      unexpectedChromeErrors: unexpected.length,
      controlPlaneRows: controlRows,
      systemSamples,
    },
    firstFailure: firstFail ? { stepId: firstFail.stepId, reason: firstFail.reason ?? null, actual: firstFail.actual, tVideoMs: firstFail.tVideoMs } : null,
    failures,
    findings,
    steps: steps.map((step) => ({ stepId: step.stepId, status: step.status, reason: step.reason ?? null, tVideoMs: step.tVideoMs })),
    video: { present: videoOk, durationSec: video?.durationSec ?? null, sizeBytes: video?.sizeBytes ?? null, startedAt: video?.startedAt ?? null },
    meta: meta ?? null,
    outerSha: meta?.outerSha ?? null,
    outerState: meta?.outerState ?? null,
    forkSha: meta?.forkSha ?? null,
    linuxBuildRunId: meta?.linuxBuildRunId ?? null,
    platform: meta?.platform ?? null,
    unexpectedChromeLines: unexpected.slice(0, 20),
  };
}

const cell = (text: string) => text.replace(/\|/g, "\\|").replace(/\n/g, " ");

/** Markdown for $GITHUB_STEP_SUMMARY. Text status words only, so it reads the same everywhere. */
export function summaryMarkdown(summary: Summary): string {
  const lines: string[] = [];
  const skipped = summary.counts.skipped > 0 ? ` (${summary.counts.skipped} skipped)` : "";
  lines.push(`## Usability tour: ${summary.ok ? "PASS" : "FAIL"}${skipped}`);
  lines.push("");
  lines.push(`Steps ${summary.counts.steps}: ${summary.counts.pass} pass, ${summary.counts.fail} fail, ${summary.counts.skipped} skipped. Screenshots ${summary.counts.screenshots}. Unexpected chrome.log ERROR/FATAL lines: ${summary.counts.unexpectedChromeErrors}.`);
  lines.push("");
  lines.push(`Outer ${summary.outerSha ?? "unknown"} (${summary.outerState ?? "unknown"}); fork ${summary.forkSha ?? "unknown"}; Linux build run ${summary.linuxBuildRunId ?? "unknown"}; ${summary.platform?.os ?? "unknown platform"}.`);
  lines.push("");
  lines.push("| Step | Result | Reason | Video time |");
  lines.push("| --- | --- | --- | --- |");
  for (const step of summary.steps) {
    const time = step.tVideoMs === null ? "n/a" : `${(step.tVideoMs / 1000).toFixed(1)} s`;
    lines.push(`| ${cell(step.stepId)} | ${step.status.toUpperCase()} | ${cell(step.reason ?? "")} | ${time} |`);
  }
  const errors = summary.findings.filter((finding) => finding.severity === "error");
  if (errors.length > 0) {
    lines.push("");
    lines.push("### Findings that fail the job");
    lines.push("");
    for (const finding of errors) lines.push(`- ${finding.code}: ${cell(finding.message)}`);
  }
  if (summary.unexpectedChromeLines.length > 0) {
    lines.push("");
    lines.push("### First unexpected chrome.log lines (redacted)");
    lines.push("");
    lines.push("```");
    for (const line of summary.unexpectedChromeLines.slice(0, 10)) lines.push(line.text);
    lines.push("```");
    lines.push("Add a regular expression with a reason comment to infra/ci/vnc/allowlist-chrome-errors.txt only when the line is a known benign environment artefact.");
  }
  return lines.join("\n") + "\n";
}

if (import.meta.main) {
  const args = process.argv.slice(2);
  const runDir = args[0];
  if (!runDir) {
    console.error("usage: analyze.ts RUN_DIR [--allowlist FILE] [--summary-out FILE] [--github-summary] [--allow-skip REASON]...");
    process.exit(2);
  }
  let allowlistPath: string | undefined;
  let summaryOut = join(runDir, "summary.json");
  let github = false;
  const extraSkips: string[] = [];
  for (let index = 1; index < args.length; index += 1) {
    const flag = args[index];
    if (flag === "--allowlist") allowlistPath = args[++index];
    else if (flag === "--summary-out") summaryOut = args[++index] ?? summaryOut;
    else if (flag === "--github-summary") github = true;
    else if (flag === "--allow-skip") extraSkips.push(args[++index] ?? "");
    else {
      console.error(`unknown option ${flag}`);
      process.exit(2);
    }
  }
  const summary = analyzeRun({ runDir, ...(allowlistPath ? { allowlistPath } : {}), extraAllowedSkips: extraSkips });
  writeFileSync(summaryOut, JSON.stringify(summary, null, 2) + "\n");
  const markdown = summaryMarkdown(summary);
  if (github && process.env.GITHUB_STEP_SUMMARY) appendFileSync(process.env.GITHUB_STEP_SUMMARY, markdown);
  console.log(markdown);
  process.exit(summary.ok ? 0 : 1);
}
