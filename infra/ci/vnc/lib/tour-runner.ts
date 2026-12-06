import { existsSync, statSync } from "node:fs";
import { join } from "node:path";
import type { Verdict } from "../assertions";
import { type EventLog, type StepStatus, screenshotName } from "./events";
import { TOUR_STEPS } from "./manifest";

export type StepResult =
  | { kind: "verdict"; verdict: Verdict; spaceId?: string; pageId?: string }
  | { kind: "skip"; reason: string; actual: string; spaceId?: string; pageId?: string };

export const verdict = (value: Verdict, context: { spaceId?: string; pageId?: string } = {}): StepResult => ({ kind: "verdict", verdict: value, ...context });
export const skip = (reason: string, actual: string): StepResult => ({ kind: "skip", reason, actual });

export interface StepDefinition {
  id: string;
  action: string;
  expected: string;
  /** Steps whose pass this one depends on. A failed dependency skips this step as dependency_failed. */
  requires?: string[];
  timeoutMs?: number;
}

export interface TourRunnerOptions {
  runDir: string;
  events: EventLog;
  /** Writes a PNG of the whole display to the given path. */
  screenshot: (path: string) => void;
  defaultTimeoutMs?: number;
  now?: () => number;
}

function describeError(error: unknown): string {
  // Error messages come from our own helpers, never page content; still bound them.
  return (error instanceof Error ? error.message : String(error)).replace(/\s+/g, " ").slice(0, 300);
}

/**
 * Runs one named step at a time: executes the check, takes a screenshot named
 * after the step, and appends one events.jsonl row. A step is only recorded as
 * pass when its screenshot exists, so every screenshot has an event and every
 * non-skipped event has a screenshot.
 */
export class TourRunner {
  readonly results = new Map<string, { status: StepStatus; reason?: string }>();
  private readonly now: () => number;

  constructor(private readonly options: TourRunnerOptions) {
    this.now = options.now ?? Date.now;
  }

  async step(definition: StepDefinition, run: () => Promise<StepResult>): Promise<StepStatus> {
    const index = TOUR_STEPS.findIndex((spec) => spec.id === definition.id) + 1;
    if (index === 0) throw new Error(`step ${definition.id} is not in the tour manifest`);
    const started = this.now();
    let status: StepStatus;
    let reason: string | undefined;
    let actual: string;
    let spaceId: string | undefined;
    let pageId: string | undefined;

    const blocking = (definition.requires ?? []).map((id) => ({ id, result: this.results.get(id) })).find(({ result }) => result?.status !== "pass");
    if (blocking) {
      status = "skipped";
      reason = blocking.result?.status === "skipped" && blocking.result.reason !== "dependency_failed"
        ? blocking.result.reason
        : "dependency_failed";
      actual = `requires ${blocking.id}, which ${blocking.result?.status ?? "did not run"}`;
    } else {
      try {
        const outcome = await withTimeout(run(), definition.timeoutMs ?? this.options.defaultTimeoutMs ?? 60_000, definition.id);
        spaceId = outcome.spaceId;
        pageId = outcome.pageId;
        if (outcome.kind === "skip") {
          status = "skipped";
          reason = outcome.reason;
          actual = outcome.actual;
        } else {
          status = outcome.verdict.pass ? "pass" : "fail";
          reason = outcome.verdict.reason;
          actual = outcome.verdict.actual;
        }
      } catch (error) {
        status = "fail";
        reason = error instanceof StepTimeout ? "step_timeout" : "exception";
        actual = describeError(error);
      }
    }

    const relative = screenshotName(index, definition.id);
    const absolute = join(this.options.runDir, relative);
    let shot: string | undefined = relative;
    try {
      this.options.screenshot(absolute);
      if (!existsSync(absolute) || statSync(absolute).size === 0) throw new Error("empty screenshot");
    } catch (error) {
      shot = undefined;
      if (status === "pass") {
        status = "fail";
        reason = "screenshot_failed";
        actual = `${actual}; screenshot failed: ${describeError(error)}`;
      }
    }

    this.results.set(definition.id, { status, ...(reason === undefined ? {} : { reason }) });
    this.options.events.step({
      stepId: definition.id,
      action: definition.action,
      expected: definition.expected,
      actual,
      status,
      ...(reason === undefined ? {} : { reason }),
      ...(spaceId === undefined ? {} : { spaceId }),
      ...(pageId === undefined ? {} : { pageId }),
      ...(shot === undefined ? {} : { screenshot: shot }),
      durationMs: this.now() - started,
    });
    console.log(`step ${String(index).padStart(2, "0")} ${definition.id}: ${status}${reason ? ` (${reason})` : ""}`);
    return status;
  }

  failed(): string[] {
    return [...this.results].filter(([, result]) => result.status === "fail").map(([id]) => id);
  }
}

class StepTimeout extends Error {
  constructor(id: string) {
    super(`step ${id} exceeded its time limit`);
  }
}

async function withTimeout<T>(promise: Promise<T>, timeoutMs: number, id: string): Promise<T> {
  let timer: ReturnType<typeof setTimeout> | undefined;
  try {
    return await Promise.race([
      promise,
      new Promise<never>((_, reject) => {
        timer = setTimeout(() => reject(new StepTimeout(id)), timeoutMs);
      }),
    ]);
  } finally {
    if (timer !== undefined) clearTimeout(timer);
  }
}
