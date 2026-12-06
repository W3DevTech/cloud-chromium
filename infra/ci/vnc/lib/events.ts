import { appendFileSync, mkdirSync, writeFileSync } from "node:fs";
import { dirname, join } from "node:path";

/** Stable machine-readable schema version of events.jsonl and control-plane.jsonl rows. */
export const EVENT_SCHEMA_VERSION = 1;

export type StepStatus = "pass" | "fail" | "skipped";

/** Skip reasons the analyzer accepts. Anything else is reported as an unexpected skip. */
export const ALLOWED_SKIP_REASONS = ["feature_absent", "not_requested"] as const;
export type AllowedSkipReason = (typeof ALLOWED_SKIP_REASONS)[number];

export interface StepEvent {
  schema: typeof EVENT_SCHEMA_VERSION;
  kind: "step";
  seq: number;
  /** UTC wall clock, ISO-8601 with milliseconds. */
  ts: string;
  /** Milliseconds since the video recording started, or null before it is known. */
  tVideoMs: number | null;
  stepId: string;
  action: string;
  expected: string;
  actual: string;
  status: StepStatus;
  /** Machine-readable reason: a skip reason or a failure code. */
  reason?: string;
  spaceId?: string;
  pageId?: string;
  /** Path relative to the run directory, e.g. screens/03-sidebar_visible.png. */
  screenshot?: string;
  durationMs: number;
}

export interface NoteEvent {
  schema: typeof EVENT_SCHEMA_VERSION;
  kind: "note";
  seq: number;
  ts: string;
  tVideoMs: number | null;
  source: string;
  message: string;
  data?: Record<string, unknown>;
}

export type RunEvent = StepEvent | NoteEvent;

export const STEP_ID_PATTERN = /^[a-z][a-z0-9_]{1,63}$/;

export function screenshotName(index: number, stepId: string): string {
  if (!Number.isInteger(index) || index < 0 || index > 999) throw new RangeError("screenshot index out of range");
  if (!STEP_ID_PATTERN.test(stepId)) throw new RangeError(`invalid step id: ${stepId}`);
  return `screens/${String(index).padStart(2, "0")}-${stepId}.png`;
}

/** Inverse of screenshotName: returns the step id, or undefined for a name that is not ours. */
export function stepIdFromScreenshot(name: string): string | undefined {
  const match = /^(?:screens\/)?\d{2,3}-([a-z][a-z0-9_]{1,63})\.png$/.exec(name);
  return match?.[1];
}

export interface EventLogOptions {
  /** Run directory that will hold events.jsonl and screens/. */
  dir: string;
  now?: () => number;
  /** Epoch milliseconds when the recording started; may be set later. */
  videoStartMs?: number;
}

export interface StepInput {
  stepId: string;
  action: string;
  expected: string;
  actual: string;
  status: StepStatus;
  reason?: string;
  spaceId?: string;
  pageId?: string;
  screenshot?: string;
  durationMs?: number;
}

/** Append-only JSONL writer shared by the tour driver and its background monitors. */
export class EventLog {
  readonly path: string;
  private seq = 0;
  private videoStartMs: number | undefined;
  private readonly now: () => number;

  constructor(private readonly options: EventLogOptions) {
    this.now = options.now ?? Date.now;
    this.videoStartMs = options.videoStartMs;
    this.path = join(options.dir, "events.jsonl");
    mkdirSync(join(options.dir, "screens"), { recursive: true });
    writeFileSync(this.path, "", { flag: "a" });
  }

  setVideoStart(epochMs: number): void {
    this.videoStartMs = epochMs;
  }

  private stamp(): { ts: string; tVideoMs: number | null } {
    const nowMs = this.now();
    return {
      ts: new Date(nowMs).toISOString(),
      tVideoMs: this.videoStartMs === undefined ? null : nowMs - this.videoStartMs,
    };
  }

  step(input: StepInput): StepEvent {
    if (!STEP_ID_PATTERN.test(input.stepId)) throw new RangeError(`invalid step id: ${input.stepId}`);
    if (input.status === "skipped" && !input.reason) throw new RangeError("a skipped step needs a reason");
    const event: StepEvent = {
      schema: EVENT_SCHEMA_VERSION,
      kind: "step",
      seq: ++this.seq,
      ...this.stamp(),
      stepId: input.stepId,
      action: input.action,
      expected: input.expected,
      actual: input.actual,
      status: input.status,
      ...(input.reason === undefined ? {} : { reason: input.reason }),
      ...(input.spaceId === undefined ? {} : { spaceId: input.spaceId }),
      ...(input.pageId === undefined ? {} : { pageId: input.pageId }),
      ...(input.screenshot === undefined ? {} : { screenshot: input.screenshot }),
      durationMs: input.durationMs ?? 0,
    };
    appendFileSync(this.path, JSON.stringify(event) + "\n");
    return event;
  }

  note(source: string, message: string, data?: Record<string, unknown>): NoteEvent {
    const event: NoteEvent = {
      schema: EVENT_SCHEMA_VERSION,
      kind: "note",
      seq: ++this.seq,
      ...this.stamp(),
      source,
      message,
      ...(data === undefined ? {} : { data }),
    };
    appendFileSync(this.path, JSON.stringify(event) + "\n");
    return event;
  }
}

export interface ControlPlaneEvent {
  schema: typeof EVENT_SCHEMA_VERSION;
  ts: string;
  tVideoMs: number | null;
  /** lease: holder/epoch/runtimeGeneration observation; transition: command issued by the tour; log: control-plane stdout record. */
  source: "lease" | "transition" | "log" | "browser_event";
  spaceId?: string;
  data: Record<string, unknown>;
}

export class ControlPlaneLog {
  readonly path: string;
  private videoStartMs: number | undefined;

  constructor(dir: string, private readonly now: () => number = Date.now, videoStartMs?: number) {
    this.path = join(dir, "control-plane.jsonl");
    this.videoStartMs = videoStartMs;
    mkdirSync(dirname(this.path), { recursive: true });
    writeFileSync(this.path, "", { flag: "a" });
  }

  setVideoStart(epochMs: number): void {
    this.videoStartMs = epochMs;
  }

  append(source: ControlPlaneEvent["source"], data: Record<string, unknown>, spaceId?: string): void {
    const nowMs = this.now();
    const row: ControlPlaneEvent = {
      schema: EVENT_SCHEMA_VERSION,
      ts: new Date(nowMs).toISOString(),
      tVideoMs: this.videoStartMs === undefined ? null : nowMs - this.videoStartMs,
      source,
      ...(spaceId === undefined ? {} : { spaceId }),
      data,
    };
    appendFileSync(this.path, JSON.stringify(row) + "\n");
  }
}

export interface ParsedEvents {
  events: RunEvent[];
  errors: string[];
}

/** Parse events.jsonl, reporting malformed rows instead of throwing so the analyzer can fail clearly. */
export function parseEvents(text: string): ParsedEvents {
  const events: RunEvent[] = [];
  const errors: string[] = [];
  text.split("\n").forEach((line, index) => {
    if (line.trim() === "") return;
    let value: unknown;
    try {
      value = JSON.parse(line);
    } catch {
      errors.push(`events.jsonl line ${index + 1}: not valid JSON`);
      return;
    }
    const row = value as { schema?: unknown; kind?: unknown } | null;
    if (row === null || typeof row !== "object" || row.schema !== EVENT_SCHEMA_VERSION) {
      errors.push(`events.jsonl line ${index + 1}: unsupported schema`);
      return;
    }
    if (row.kind === "step") {
      const step = row as unknown as StepEvent;
      if (!STEP_ID_PATTERN.test(String(step.stepId)) || !["pass", "fail", "skipped"].includes(step.status)) {
        errors.push(`events.jsonl line ${index + 1}: malformed step`);
        return;
      }
      events.push(step);
    } else if (row.kind === "note") {
      events.push(row as unknown as NoteEvent);
    } else {
      errors.push(`events.jsonl line ${index + 1}: unknown kind`);
    }
  });
  return { events, errors };
}
