import {
  admitAgentAction,
  createControlView,
  describeAction,
  isEffectfulMethod,
  isLookMethod,
  reduceControlView,
  sanitizeLabelText,
  sanitizeTaskName,
  validateControlView,
  type ActionPosition,
  type CommandEnvelope,
  type ControlRefusal,
  type ControlView,
  type ControlViewEvent
} from "@cloud-chrome/contracts";
import type { LeaseService } from "./leases";
import type { TaskRegistry } from "./tasks";

/** What a browser window reports about itself while it shows a Space's control view. */
export interface ControlViewerReport {
  /** The window is visible and not covered; false means nobody is looking at the agent. */
  watching?: boolean;
  reducedMotion?: boolean;
  /** The cursor finished gliding to the target of this action. */
  presentedActionId?: string;
}

export interface ControlViewServiceOptions {
  leases: LeaseService;
  /** Pass `store.controlViews` to keep the views in the persisted control-plane state. */
  views?: Map<string, ControlView>;
  tasks?: TaskRegistry;
  nowMs?: () => number;
  /** Longest the agent waits for the cursor to reach its target while somebody watches. */
  glideWaitMs?: number;
  /** A window that has not reported for this long no longer counts as watching. */
  watchTtlMs?: number;
}

export interface ActionTarget {
  position: ActionPosition;
}

/** Handed to the transport while one agent command runs. */
export interface ActionHandle {
  readonly actionId: string;
  /** Publishes where the action lands (for the cursor). */
  setTarget(position: ActionPosition): void;
  /**
   * Resolves once the cursor reached the target, or at once when nobody watches,
   * the window reports reduced motion, or the wait would be longer than the limit.
   */
  awaitGlide(): Promise<void>;
  finish(outcome: "applied" | "failed" | "unknown", result?: unknown): void;
}

interface ViewerState {
  atMs: number;
  watching: boolean;
  reducedMotion: boolean;
}

const MAX_VIEWERS = 16;
const MAX_REF_NAMES = 256;

/**
 * Keeps the control view of each Space in step with its lease and with the agent
 * commands that run, and tells the transport which agent actions may start.
 *
 * Authority stays with the lease: this service only adds the refusals a person
 * needs to see (takeover pending, person in control, snapshot required), counts
 * the agent actions still under way so a takeover can wait for them, and keeps
 * what the cursor and the control bar show.
 */
export class ControlViewService {
  private readonly views: Map<string, ControlView>;
  private readonly nowMs: () => number;
  private readonly glideWaitMs: number;
  private readonly watchTtlMs: number;
  private readonly changeWaiters = new Map<string, Set<() => void>>();
  private readonly drainWaiters = new Map<string, Set<() => void>>();
  private readonly glideWaiters = new Map<string, () => void>();
  private readonly presented = new Set<string>();
  private readonly viewers = new Map<string, Map<string, ViewerState>>();
  private readonly refNames = new Map<string, Map<string, string>>();
  private readonly stopListening: () => void;

  constructor(private readonly options: ControlViewServiceOptions) {
    this.views = options.views ?? new Map();
    this.nowMs = options.nowMs ?? (() => Date.now());
    this.glideWaitMs = options.glideWaitMs ?? 450;
    this.watchTtlMs = options.watchTtlMs ?? 6_000;
    this.normalizeRestored();
    this.stopListening = options.leases.onChange((lease) => {
      this.apply(lease.spaceId, { type: "lease", lease });
    });
  }

  close(): void {
    this.stopListening();
  }

  /** The view of a Space, brought in step with its current lease first. */
  get(spaceId: string): ControlView {
    const lease = this.options.leases.get(spaceId);
    if (lease !== undefined) {
      this.apply(spaceId, { type: "lease", lease });
    }
    return { ...this.view(spaceId) };
  }

  private view(spaceId: string): ControlView {
    let view = this.views.get(spaceId);
    if (view === undefined) {
      view = createControlView(spaceId, this.nowMs());
      this.views.set(spaceId, view);
    }
    return view;
  }

  private apply(spaceId: string, event: ControlViewEvent): ControlView {
    const before = this.view(spaceId);
    const after = reduceControlView(before, event, this.nowMs());
    if (after !== before) {
      this.views.set(spaceId, after);
      if (after.phase === "none" || after.phase === "person" || after.phase === "handed_back") {
        this.refNames.delete(spaceId);
      }
      this.wake(this.changeWaiters.get(spaceId));
      if (after.inFlight === 0) {
        this.wake(this.drainWaiters.get(spaceId));
      }
    }
    return after;
  }

  private wake(waiters: Set<() => void> | undefined): void {
    if (waiters === undefined) return;
    for (const waiter of [...waiters]) waiter();
  }

  /** Resolves with the view as soon as it is newer than `sinceSequence`, or after `timeoutMs`. */
  waitForChange(
    spaceId: string, sinceSequence: number, timeoutMs: number, signal?: AbortSignal
  ): Promise<ControlView> {
    const current = this.get(spaceId);
    if (current.sequence > sinceSequence || timeoutMs <= 0 || signal?.aborted) {
      return Promise.resolve(current);
    }
    return new Promise((resolve) => {
      const waiters = this.changeWaiters.get(spaceId) ?? new Set();
      this.changeWaiters.set(spaceId, waiters);
      const done = () => {
        clearTimeout(timer);
        waiters.delete(check);
        signal?.removeEventListener("abort", done);
        if (waiters.size === 0) this.changeWaiters.delete(spaceId);
        resolve(this.get(spaceId));
      };
      const check = () => {
        if (this.view(spaceId).sequence > sinceSequence) done();
      };
      const timer = setTimeout(done, timeoutMs);
      waiters.add(check);
      signal?.addEventListener("abort", done, { once: true });
    });
  }

  // --- Admission and tracking of agent actions ---

  /** Why an action of `principalId` must not start now, or `undefined` when the view allows it. */
  admit(command: CommandEnvelope, principalId: string): ControlRefusal | undefined {
    const view = this.get(command.spaceId);
    return admitAgentAction(view, {
      method: command.method, principalId, expectedEpoch: command.expectedEpoch
    });
  }

  /**
   * Starts tracking an agent command that passed the lease check. Commands of the
   * person, or of anyone who does not hold an agent lease, are not tracked.
   */
  begin(command: CommandEnvelope, principalId: string): ActionHandle | undefined {
    const lease = this.options.leases.get(command.spaceId);
    if (lease === undefined || lease.holder !== "agent" || lease.principalId !== principalId) {
      return undefined;
    }
    const before = this.get(command.spaceId);
    if (before.phase !== "agent" && before.phase !== "handed_back") {
      return undefined;
    }
    const spaceId = command.spaceId;
    const description = describeAction(command, {
      nameForRef: (ref) => this.refNames.get(spaceId)?.get(ref)
    });
    const effectful = isEffectfulMethod(command.method);
    const actionId = command.requestId;
    if (command.taskId !== undefined) {
      const name = sanitizeTaskName(this.options.tasks?.get(spaceId, command.taskId)?.name);
      this.apply(spaceId, { type: "task", taskId: command.taskId, ...(name === undefined ? {} : { taskName: name }) });
    }
    this.apply(spaceId, {
      type: "action_started",
      effectful,
      action: {
        actionId,
        kind: description.kind,
        label: description.label,
        ...(command.pageId === undefined ? {} : { pageId: command.pageId }),
        ...(description.position === undefined ? {} : { position: description.position }),
        startedAtMs: this.nowMs()
      }
    });
    let finished = false;
    return {
      actionId,
      setTarget: (position) => {
        if (!finished) this.apply(spaceId, { type: "action_target", actionId, position: cleanPosition(position) });
      },
      awaitGlide: () => this.awaitGlide(spaceId, actionId),
      finish: (outcome, result) => {
        if (finished) return;
        finished = true;
        this.glideWaiters.get(actionId)?.();
        if (outcome === "applied") {
          this.rememberResult(spaceId, command, result);
        }
        this.apply(spaceId, { type: "action_finished", actionId, effectful, outcome, nowMs: this.nowMs() });
        if (outcome === "applied" && isLookMethod(command.method)) {
          this.apply(spaceId, { type: "snapshot_taken" });
        }
      }
    };
  }

  /** Remembers the names a frame snapshot showed, so the next click can say "Clicking Continue". */
  private rememberResult(spaceId: string, command: CommandEnvelope, result: unknown): void {
    if (command.method !== "page.frame_snapshot" || typeof result !== "object" || result === null) return;
    const nodes = (result as { nodes?: unknown }).nodes;
    if (!Array.isArray(nodes)) return;
    const names = this.refNames.get(spaceId) ?? new Map<string, string>();
    for (const node of nodes) {
      if (typeof node !== "object" || node === null) continue;
      const { ref, label } = node as { ref?: unknown; label?: unknown };
      if (typeof ref === "string" && typeof label === "string") {
        names.delete(ref);
        names.set(ref, sanitizeLabelText(label));
        if (names.size > MAX_REF_NAMES) {
          const oldest = names.keys().next().value as string | undefined;
          if (oldest !== undefined) names.delete(oldest);
        }
      }
    }
    this.refNames.set(spaceId, names);
  }

  // --- Takeover ---

  /**
   * Begins a takeover: from now on the agent's new actions are refused. Returns
   * the view; `clickWasInFlight` tells whether an agent action was still under way.
   */
  requestTakeover(spaceId: string): ControlView {
    this.get(spaceId);
    this.apply(spaceId, { type: "takeover_requested" });
    return this.get(spaceId);
  }

  /** Resolves true once no agent action with an effect is under way, false after `timeoutMs`. */
  waitForDrain(spaceId: string, timeoutMs: number): Promise<boolean> {
    if (this.view(spaceId).inFlight === 0) return Promise.resolve(true);
    return new Promise((resolve) => {
      const waiters = this.drainWaiters.get(spaceId) ?? new Set();
      this.drainWaiters.set(spaceId, waiters);
      const settle = (drained: boolean) => {
        clearTimeout(timer);
        waiters.delete(check);
        if (waiters.size === 0) this.drainWaiters.delete(spaceId);
        resolve(drained);
      };
      const check = () => {
        if (this.view(spaceId).inFlight === 0) settle(true);
      };
      const timer = setTimeout(() => settle(this.view(spaceId).inFlight === 0), Math.max(0, timeoutMs));
      waiters.add(check);
    });
  }

  /** The takeover did not go through (the lease change failed); the agent carries on. */
  cancelTakeover(spaceId: string): void {
    this.apply(spaceId, { type: "takeover_cancelled" });
  }

  /**
   * The takeover is final: the lease is the person's, the browser acknowledged it
   * (when one is paired) and no agent action is under way. Returns the new view.
   */
  completeTakeover(spaceId: string): ControlView {
    const lease = this.options.leases.get(spaceId);
    if (lease !== undefined && lease.holder === "human") {
      this.apply(spaceId, { type: "takeover_completed" });
    }
    return this.get(spaceId);
  }

  recordPausedTasks(spaceId: string, taskIds: readonly string[]): void {
    this.apply(spaceId, { type: "paused_tasks", taskIds });
  }

  /** The ended agent session: no view phase remains (Stop, or the agent was removed). */
  endSession(spaceId: string): ControlView {
    this.apply(spaceId, { type: "reset" });
    return this.get(spaceId);
  }

  /** The agent `subjectId` lost its place in the Space; drop its session. */
  forget(spaceId: string, subjectId: string): void {
    if (this.view(spaceId).agentPrincipalId === subjectId) {
      this.apply(spaceId, { type: "reset" });
    }
  }

  // --- What the browser window shows ---

  /** Records what a window shows. Returns whether any window now watches this Space. */
  report(spaceId: string, report: ControlViewerReport, viewerId = "default"): boolean {
    const nowMs = this.nowMs();
    const viewers = this.viewers.get(spaceId) ?? new Map<string, ViewerState>();
    this.viewers.set(spaceId, viewers);
    this.pruneViewers(viewers, nowMs);
    if (report.watching !== undefined || report.reducedMotion !== undefined || !viewers.has(viewerId)) {
      if (viewers.size >= MAX_VIEWERS && !viewers.has(viewerId)) {
        const oldest = viewers.keys().next().value as string | undefined;
        if (oldest !== undefined) viewers.delete(oldest);
      }
      const previous = viewers.get(viewerId);
      viewers.delete(viewerId);
      viewers.set(viewerId, {
        atMs: nowMs,
        watching: report.watching ?? previous?.watching ?? false,
        reducedMotion: report.reducedMotion ?? previous?.reducedMotion ?? false
      });
    } else {
      const previous = viewers.get(viewerId)!;
      viewers.set(viewerId, { ...previous, atMs: nowMs });
    }
    if (typeof report.presentedActionId === "string" && report.presentedActionId.length <= 256) {
      this.presented.add(report.presentedActionId);
      if (this.presented.size > 256) {
        const oldest = this.presented.values().next().value as string | undefined;
        if (oldest !== undefined) this.presented.delete(oldest);
      }
      this.glideWaiters.get(report.presentedActionId)?.();
    }
    return this.isWatched(spaceId);
  }

  private pruneViewers(viewers: Map<string, ViewerState>, nowMs: number): void {
    for (const [id, state] of viewers) {
      if (nowMs - state.atMs > this.watchTtlMs) viewers.delete(id);
    }
  }

  /** A visible, uncovered window reported recently. Nobody watching means nobody to wait for. */
  isWatched(spaceId: string): boolean {
    const viewers = this.viewers.get(spaceId);
    if (viewers === undefined) return false;
    this.pruneViewers(viewers, this.nowMs());
    return [...viewers.values()].some((state) => state.watching);
  }

  private awaitGlide(spaceId: string, actionId: string): Promise<void> {
    const viewers = this.viewers.get(spaceId);
    const watchers = viewers === undefined ? [] : [...viewers.values()].filter((state) =>
      state.watching && this.nowMs() - state.atMs <= this.watchTtlMs);
    // Nobody looks, or everybody asked for reduced motion: there is nothing to wait for.
    if (watchers.length === 0 || watchers.every((state) => state.reducedMotion) ||
        this.glideWaitMs <= 0 || this.presented.has(actionId)) {
      return Promise.resolve();
    }
    return new Promise((resolve) => {
      const done = () => {
        clearTimeout(timer);
        this.glideWaiters.delete(actionId);
        resolve();
      };
      const timer = setTimeout(done, this.glideWaitMs);
      this.glideWaiters.set(actionId, done);
    });
  }

  // --- Persistence ---

  snapshot(): ControlView[] {
    return [...this.views.values()].map((view) => structuredClone(view));
  }

  /**
   * After a restart nothing is under way and no takeover waits for a browser:
   * a takeover that had not finished falls back to the lease holder.
   */
  private normalizeRestored(): void {
    for (const [spaceId, view] of this.views) {
      let next = view;
      if (next.inFlight !== 0) next = { ...next, inFlight: 0 };
      if (next.phase === "takeover_requested" || next.phase === "click_in_flight") {
        const lease = this.options.leases.get(spaceId);
        next = { ...next, phase: lease?.holder === "human" ? "person" : "agent" };
      }
      if (next !== view) this.views.set(spaceId, { ...next, sequence: next.sequence + 1 });
    }
  }
}

function cleanPosition(position: ActionPosition): ActionPosition {
  const finite = (value: unknown): value is number => typeof value === "number" && Number.isFinite(value);
  return {
    x: finite(position.x) ? position.x : 0,
    y: finite(position.y) ? position.y : 0,
    ...(finite(position.viewportWidth) && position.viewportWidth > 0 ? { viewportWidth: position.viewportWidth } : {}),
    ...(finite(position.viewportHeight) && position.viewportHeight > 0 ? { viewportHeight: position.viewportHeight } : {})
  };
}

/** Throws unless every view is well formed; used when loading persisted state. */
export function validateControlViews(views: readonly ControlView[]): void {
  const seen = new Set<string>();
  for (const view of views) {
    validateControlView(view);
    if (seen.has(view.spaceId)) throw new Error("control_view_duplicate_space");
    seen.add(view.spaceId);
  }
}
