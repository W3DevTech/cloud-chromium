// Agent control view: the part of a Space lease that a person can see and act on.
//
// The lease (lease.ts) says who may send commands. The control view adds what the
// browser needs to show an agent at work and to hand control back and forth:
//
//   none              no agent session
//   agent             the agent is in control
//   takeover_requested  the person asked to take over; new agent actions are refused
//   click_in_flight     takeover requested while an agent action was still under way
//   person            the agent has really stopped and the person is in control
//   handed_back       the person handed control back; the agent must look at the page again
//
// Everything here is pure and additive: the lease, the command envelope and the
// receipt keep their shape, and clients that do not know about the view ignore it.

import type { CommandEnvelope, Lease } from "./types";

export const CONTROL_PHASES = [
  "agent",
  "takeover_requested",
  "click_in_flight",
  "person",
  "handed_back"
] as const;
export type ControlPhase = (typeof CONTROL_PHASES)[number];

/** Phases of a Space that has a view; "none" means no agent session at all. */
export type ControlViewPhase = ControlPhase | "none";

export const CONTROL_REFUSAL_REASONS = [
  "takeover_pending",
  "person_in_control",
  "snapshot_required"
] as const;
export type ControlRefusalReason = (typeof CONTROL_REFUSAL_REASONS)[number];

/**
 * Why an agent action was refused by the control view. Receipts keep their old
 * `errorCode` (an older agent only knows the old codes) and add this detail.
 */
export interface ControlRefusal {
  reason: ControlRefusalReason;
  message: string;
  /** True when trying again later can succeed without the agent changing anything. */
  retryable: boolean;
  /** What the agent should do next, in words. */
  nextStep: string;
  /** Present for `snapshot_required`: the lease epoch a new snapshot must carry. */
  currentEpoch?: number;
}

/** A point in the page's viewport, in CSS pixels. */
export interface ActionPosition {
  x: number;
  y: number;
  viewportWidth?: number;
  viewportHeight?: number;
}

export type ActionKind = "click" | "type" | "key" | "navigate" | "look" | "wait" | "other";

export interface AgentActionPresentation {
  /** The command request id; unique per Space. */
  actionId: string;
  kind: ActionKind;
  /** Short text for the cursor label, e.g. "Clicking Continue". Never contains typed values. */
  label: string;
  pageId?: string;
  position?: ActionPosition;
  startedAtMs: number;
  finishedAtMs?: number;
  outcome?: "applied" | "failed" | "unknown";
}

export interface ControlView {
  spaceId: string;
  phase: ControlViewPhase;
  /** Increases on every change; clients ask for changes after the last one they saw. */
  sequence: number;
  /** Epoch and runtime generation of the lease the view was last synchronised with. */
  leaseEpoch: number;
  runtimeGeneration: number;
  /** The agent that holds or last held control in this session. */
  agentPrincipalId?: string;
  taskId?: string;
  taskName?: string;
  /** The latest agent action, for the cursor and its label. */
  action?: AgentActionPresentation;
  /** Number of agent actions with an effect (click, type, navigate) still under way. */
  inFlight: number;
  /** A click was already under way when the person asked to take over. */
  clickWasInFlight: boolean;
  /** After hand back: the agent must look at the page before it acts. */
  snapshotRequired: boolean;
  /** Tasks that the takeover paused and hand back will resume. */
  pausedTaskIds: string[];
  updatedAtMs: number;
}

export type ControlViewIntent = "takeover" | "handback";

export type ControlViewEvent =
  | { type: "lease"; lease: Pick<Lease, "holder" | "principalId" | "epoch" | "runtimeGeneration"> }
  | { type: "task"; taskId: string; taskName?: string }
  | { type: "action_started"; action: AgentActionPresentation; effectful: boolean }
  | { type: "action_target"; actionId: string; position: ActionPosition }
  | { type: "action_finished"; actionId: string; effectful: boolean; outcome: "applied" | "failed" | "unknown"; nowMs: number }
  | { type: "takeover_requested" }
  | { type: "takeover_cancelled" }
  | { type: "takeover_completed" }
  | { type: "snapshot_taken" }
  | { type: "paused_tasks"; taskIds: readonly string[] }
  | { type: "reset" };

export function createControlView(spaceId: string, nowMs: number): ControlView {
  return {
    spaceId,
    phase: "none",
    sequence: 0,
    leaseEpoch: 0,
    runtimeGeneration: 0,
    inFlight: 0,
    clickWasInFlight: false,
    snapshotRequired: false,
    pausedTaskIds: [],
    updatedAtMs: nowMs
  };
}

/** Methods that change the page or the browser; a takeover waits for these to finish. */
const EFFECTFUL_METHODS: ReadonlySet<string> = new Set([
  "pages.create",
  "page.activate",
  "page.close",
  "page.goto",
  "page.click",
  "page.fill",
  "page.element_click",
  "page.element_fill",
  "page.element_select",
  "page.element_press",
  "page.key_press",
  "page.mouse_click",
  "page.evaluate",
  "page.dialog.accept",
  "page.dialog.dismiss",
  "page.file_chooser.set_files",
  "page.file_upload",
  "page.frame_click",
  "page.frame_fill",
  "page.download.save"
]);

/** Methods that show the agent the page. After a hand back, one of these must succeed first. */
const LOOK_METHODS: ReadonlySet<string> = new Set([
  "page.snapshot",
  "page.element_snapshot",
  "page.frame_snapshot",
  "page.screenshot"
]);

/** Read-only methods an agent may always send, even while it must still look at the page. */
const ALWAYS_ALLOWED_METHODS: ReadonlySet<string> = new Set([
  "pages.list",
  "browser.events.read",
  "task.list",
  "task.get",
  "task.resume",
  "task.interrupt",
  "task.cancel",
  "task.finish"
]);

export function isEffectfulMethod(method: string): boolean {
  return EFFECTFUL_METHODS.has(method);
}

export function isLookMethod(method: string): boolean {
  return LOOK_METHODS.has(method);
}

function nextView(view: ControlView, change: Partial<ControlView>, nowMs?: number): ControlView {
  return {
    ...view,
    ...change,
    sequence: view.sequence + 1,
    updatedAtMs: nowMs ?? view.updatedAtMs
  };
}

function isTakeoverPhase(phase: ControlViewPhase): boolean {
  return phase === "takeover_requested" || phase === "click_in_flight";
}

/**
 * The state machine. Returns the same object when an event changes nothing, so
 * callers can detect "no change" by identity and skip notifying watchers.
 */
export function reduceControlView(view: ControlView, event: ControlViewEvent, nowMs: number): ControlView {
  switch (event.type) {
    case "lease": {
      const { lease } = event;
      if (lease.runtimeGeneration !== view.runtimeGeneration && view.runtimeGeneration !== 0) {
        // A new runtime: whatever the old one showed no longer applies.
        return nextView(
          { ...createControlView(view.spaceId, nowMs), sequence: view.sequence },
          { leaseEpoch: lease.epoch, runtimeGeneration: lease.runtimeGeneration,
            ...(lease.holder === "agent"
              ? { phase: "agent" as const, agentPrincipalId: lease.principalId } : {}) },
          nowMs
        );
      }
      if (lease.epoch === view.leaseEpoch && lease.runtimeGeneration === view.runtimeGeneration) {
        return view;
      }
      const sync = { leaseEpoch: lease.epoch, runtimeGeneration: lease.runtimeGeneration };
      if (lease.holder === "agent") {
        if (view.phase === "person" && view.agentPrincipalId === lease.principalId) {
          return nextView(view, { ...sync, phase: "handed_back", snapshotRequired: true,
            clickWasInFlight: false, inFlight: 0, action: undefined }, nowMs);
        }
        // A new agent, or the first delegation.
        return nextView(view, { ...sync, phase: "agent", agentPrincipalId: lease.principalId,
          snapshotRequired: view.phase === "person" || view.phase === "handed_back",
          clickWasInFlight: false, action: undefined,
          inFlight: view.phase === "agent" && view.agentPrincipalId === lease.principalId ? view.inFlight : 0,
          ...(view.agentPrincipalId === lease.principalId ? {} : { taskId: undefined, taskName: undefined,
            pausedTaskIds: [] }) }, nowMs);
      }
      // The lease moved to a person (or nobody).
      if (view.phase === "agent") {
        // Taken over without asking the view first (an older client or an administrator).
        return nextView(view, { ...sync, phase: "person", inFlight: 0, action: undefined }, nowMs);
      }
      if (isTakeoverPhase(view.phase)) {
        // Our own takeover is under way; it completes when the browser has acknowledged it.
        return nextView(view, sync, nowMs);
      }
      if (view.phase === "handed_back") {
        return nextView(view, { ...sync, phase: "person", snapshotRequired: false }, nowMs);
      }
      return nextView(view, sync, nowMs);
    }
    case "task": {
      if (view.taskId === event.taskId && view.taskName === event.taskName) return view;
      return nextView(view, { taskId: event.taskId, taskName: event.taskName }, nowMs);
    }
    case "action_started": {
      if (view.phase !== "agent" && view.phase !== "handed_back") return view;
      return nextView(view, {
        action: event.action,
        inFlight: view.inFlight + (event.effectful ? 1 : 0)
      }, nowMs);
    }
    case "action_target": {
      if (view.action?.actionId !== event.actionId) return view;
      return nextView(view, { action: { ...view.action, position: event.position } }, nowMs);
    }
    case "action_finished": {
      const inFlight = Math.max(0, view.inFlight - (event.effectful ? 1 : 0));
      const action = view.action?.actionId === event.actionId
        ? { ...view.action, finishedAtMs: event.nowMs, outcome: event.outcome }
        : view.action;
      const phase = view.phase === "click_in_flight" && inFlight === 0 ? "takeover_requested" : view.phase;
      return nextView(view, { inFlight, action, phase }, nowMs);
    }
    case "takeover_requested": {
      if (view.phase === "agent" || view.phase === "handed_back") {
        const clickInFlight = view.inFlight > 0;
        return nextView(view, {
          phase: clickInFlight ? "click_in_flight" : "takeover_requested",
          clickWasInFlight: clickInFlight
        }, nowMs);
      }
      return view;
    }
    case "takeover_cancelled": {
      if (!isTakeoverPhase(view.phase)) return view;
      return nextView(view, { phase: "agent", clickWasInFlight: false }, nowMs);
    }
    case "takeover_completed": {
      if (!isTakeoverPhase(view.phase) || view.inFlight > 0) return view;
      // The cursor is the agent's: once the person is in control there is nothing left to point at.
      return nextView(view, { phase: "person", snapshotRequired: false, action: undefined }, nowMs);
    }
    case "snapshot_taken": {
      if (view.phase !== "handed_back") return view;
      return nextView(view, { phase: "agent", snapshotRequired: false }, nowMs);
    }
    case "paused_tasks": {
      return nextView(view, { pausedTaskIds: [...event.taskIds] }, nowMs);
    }
    case "reset": {
      if (view.phase === "none") return view;
      return nextView({ ...createControlView(view.spaceId, nowMs), sequence: view.sequence,
        leaseEpoch: view.leaseEpoch, runtimeGeneration: view.runtimeGeneration }, {}, nowMs);
    }
  }
}

export interface AdmissionInput {
  method: string;
  principalId: string;
  expectedEpoch: number;
}

/**
 * Decides whether a new action from `principalId` may start. Returns a refusal
 * for the agent of the view while a person has control or is taking it, and
 * while the agent has to look at the page again after a hand back. Everyone
 * else, and every action while the agent is in control, is admitted here (the
 * lease itself still decides who holds the epoch).
 */
export function admitAgentAction(view: ControlView, input: AdmissionInput): ControlRefusal | undefined {
  if (view.phase === "none" || view.agentPrincipalId !== input.principalId) return undefined;
  switch (view.phase) {
    case "takeover_requested":
    case "click_in_flight":
      return {
        reason: "takeover_pending",
        message: "The person is taking over control of this browser. No new actions are accepted.",
        retryable: true,
        nextStep: "Wait for the person to hand control back, then take a new snapshot."
      };
    case "person":
      return {
        reason: "person_in_control",
        message: "The person is in control of this browser. Agent actions are not accepted until they hand control back.",
        retryable: true,
        nextStep: "Wait for the person to hand control back, then take a new snapshot."
      };
    case "handed_back":
      if (ALWAYS_ALLOWED_METHODS.has(input.method) || isLookMethod(input.method)) {
        // The epoch of a hand back is new; a look carrying the old one is told the new one.
        if (input.expectedEpoch !== view.leaseEpoch && isLookMethod(input.method)) {
          return snapshotRequired(view);
        }
        return undefined;
      }
      return snapshotRequired(view);
    case "agent":
      return undefined;
  }
}

function snapshotRequired(view: ControlView): ControlRefusal {
  return {
    reason: "snapshot_required",
    message: "The person changed the page and handed control back. Take a new snapshot before acting.",
    retryable: true,
    nextStep: "Send page.snapshot (or page.frame_snapshot) with the current lease epoch, then act on the new refs.",
    currentEpoch: view.leaseEpoch
  };
}

const MAX_LABEL_LENGTH = 60;

/** Removes control characters and layout, collapses spaces and cuts at a word-ish length. */
export function sanitizeLabelText(value: unknown, maxLength = MAX_LABEL_LENGTH): string {
  if (typeof value !== "string") return "";
  // Bidirectional controls can reorder text in the bar; drop them with the control characters.
  const cleaned = value
    // eslint-disable-next-line no-control-regex
    .replace(/[\u0000-\u001f\u007f-\u009f\u200b-\u200f\u202a-\u202e\u2066-\u2069\ufeff]/g, " ")
    .replace(/\s+/g, " ")
    .trim();
  if (cleaned.length <= maxLength) return cleaned;
  return cleaned.slice(0, maxLength - 1).trimEnd() + "\u2026";
}

export interface ActionDescription {
  kind: ActionKind;
  label: string;
  position?: ActionPosition;
}

export interface DescribeActionHints {
  /** Resolve a snapshot ref to the name the agent saw, when the control plane remembers one. */
  nameForRef?: (ref: string) => string | undefined;
}

function record(value: unknown): Record<string, unknown> {
  return typeof value === "object" && value !== null && !Array.isArray(value)
    ? value as Record<string, unknown> : {};
}

function targetName(params: Record<string, unknown>, hints: DescribeActionHints): string {
  const hint = record(params.presentation).targetName;
  if (typeof hint === "string" && sanitizeLabelText(hint) !== "") return sanitizeLabelText(hint);
  if (typeof params.ref === "string") return sanitizeLabelText(hints.nameForRef?.(params.ref));
  const selector = params.selector;
  if (typeof selector === "string") {
    const match = /^(?:text|role)[:=](?:[A-Za-z][A-Za-z0-9_-]*\[name=["']?(.*?)["']?\]|(.*))$/s.exec(selector);
    const raw = match?.[1] ?? match?.[2];
    if (selector.startsWith("ref:") || selector.startsWith("ref=")) {
      return sanitizeLabelText(hints.nameForRef?.(selector.slice(4)));
    }
    return sanitizeLabelText(raw);
  }
  const object = record(selector);
  if (object.kind === "text") return sanitizeLabelText(object.value);
  if (object.kind === "role") return sanitizeLabelText(object.name);
  if (object.kind === "ref") return sanitizeLabelText(hints.nameForRef?.(String(object.value ?? "")));
  return "";
}

function finitePosition(params: Record<string, unknown>): ActionPosition | undefined {
  if (typeof params.x === "number" && typeof params.y === "number" &&
      Number.isFinite(params.x) && Number.isFinite(params.y)) {
    return { x: params.x, y: params.y };
  }
  return undefined;
}

function hostOf(url: unknown): string {
  if (typeof url !== "string") return "";
  try {
    const parsed = new URL(url);
    return parsed.host || parsed.protocol.replace(":", "");
  } catch {
    return "";
  }
}

/**
 * Builds the cursor label for a command. The label never contains a value the
 * agent types (a password would show in the bar) or a page's own markup; names
 * come from the accessible name of the target and are cut to a short length.
 */
export function describeAction(
  command: Pick<CommandEnvelope, "method" | "params">,
  hints: DescribeActionHints = {}
): ActionDescription {
  const params = record(command.params);
  const withName = (verb: string, fallback: string): string => {
    const name = targetName(params, hints);
    return name === "" ? fallback : `${verb} ${name}`;
  };
  switch (command.method) {
    case "page.click":
    case "page.element_click":
    case "page.frame_click":
      return { kind: "click", label: withName("Clicking", "Clicking") };
    case "page.mouse_click": {
      const position = finitePosition(params);
      return { kind: "click", label: "Clicking", ...(position === undefined ? {} : { position }) };
    }
    case "page.fill":
    case "page.element_fill":
    case "page.frame_fill":
      return { kind: "type", label: withName("Typing in", "Typing") };
    case "page.element_select":
      return { kind: "other", label: withName("Selecting in", "Selecting an option") };
    case "page.element_press":
    case "page.key_press": {
      const key = sanitizeLabelText(params.key, 20);
      // A single character is typed text: a password could be spelled out key by key.
      if (Array.from(key).length === 1) return { kind: "key", label: "Pressing a key" };
      return { kind: "key", label: key === "" ? "Pressing a key" : `Pressing ${key}` };
    }
    case "page.goto": {
      const host = sanitizeLabelText(hostOf(params.url));
      return { kind: "navigate", label: host === "" ? "Opening a page" : `Opening ${host}` };
    }
    case "pages.create":
      return { kind: "navigate", label: "Opening a new tab" };
    case "page.activate":
      return { kind: "other", label: "Switching tab" };
    case "page.close":
      return { kind: "other", label: "Closing a tab" };
    case "page.snapshot":
    case "page.element_snapshot":
    case "page.frame_snapshot":
      return { kind: "look", label: "Reading the page" };
    case "page.screenshot":
      return { kind: "look", label: "Looking at the page" };
    case "page.wait_for":
      return { kind: "wait", label: "Waiting" };
    case "page.file_upload":
    case "page.file_chooser.set_files":
      return { kind: "other", label: "Choosing a file" };
    case "page.dialog.accept":
    case "page.dialog.dismiss":
      return { kind: "other", label: "Answering a dialog" };
    default:
      return { kind: "other", label: "Working" };
  }
}

/** Task names are shown in the control bar: short, one line, no control characters. */
export function sanitizeTaskName(value: unknown): string | undefined {
  const cleaned = sanitizeLabelText(value, 80);
  return cleaned === "" ? undefined : cleaned;
}

export function isControlPhase(value: unknown): value is ControlViewPhase {
  return value === "none" || (typeof value === "string" && (CONTROL_PHASES as readonly string[]).includes(value));
}

/** Validates a persisted or received view; throws on anything that is not one. */
export function validateControlView(view: ControlView): void {
  const bad = (field: string): never => {
    throw new Error("control_view_invalid_" + field);
  };
  if (typeof view !== "object" || view === null) bad("shape");
  if (typeof view.spaceId !== "string" || view.spaceId.trim() === "") bad("spaceId");
  if (!isControlPhase(view.phase)) bad("phase");
  for (const field of ["sequence", "leaseEpoch", "runtimeGeneration", "inFlight", "updatedAtMs"] as const) {
    const value = view[field];
    if (typeof value !== "number" || !Number.isFinite(value) || value < 0) bad(field);
  }
  if (typeof view.clickWasInFlight !== "boolean" || typeof view.snapshotRequired !== "boolean") bad("flags");
  if (!Array.isArray(view.pausedTaskIds) || view.pausedTaskIds.some((id) => typeof id !== "string")) {
    bad("pausedTaskIds");
  }
  if (view.agentPrincipalId !== undefined && typeof view.agentPrincipalId !== "string") bad("agentPrincipalId");
}
