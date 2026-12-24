import {
  admitAgentAction, createControlView, describeAction, isLookMethod, reduceControlView,
  type CommandEnvelope, type ControlView, type Receipt, type Task
} from "../../../../packages/contracts/src";
import type { AuthorizedFetch } from "../../src/mcp/control-plane";

type Reply = Partial<Omit<Receipt, "requestId" | "runtimeGeneration">> | "hang" | { http: number; body?: unknown };

/**
 * An in-process stand-in for the control plane's HTTP routes. It records every command it
 * receives and answers from a table, so the session can be tested without a browser.
 */
export class FakePlane {
  readonly commands: CommandEnvelope[] = [];
  taskState: "active" | "interrupted" | "finished" | "cancelled" = "active";
  spaces: unknown[] = [{
    spaceId: "space-1", runtimeGeneration: 3, runtimeState: "running", lifecycleState: "active",
    lease: { epoch: 5, runtimeGeneration: 3, expiresAtMs: Date.now() + 1e9 }
  }];
  /** Per-method override; a function can look at the command. */
  replies = new Map<string, Reply | ((command: CommandEnvelope) => Reply)>();
  /** Extra latency for every answer, in ms. */
  delayMs = 0;
  hits: string[] = [];

  /**
   * The control view of the control plane (phase, lease epoch), driven by the real state machine of
   * packages/contracts. Off until `enableControl()`; then `/product/control/view` answers, and commands are
   * refused the way the control plane refuses them (LEASE_STALE with a refusal) while a person is in control
   * or until the agent has taken a snapshot after a hand back.
   */
  view?: ControlView;
  readonly agentPrincipalId = "agent-1";
  taskName?: string;
  /** Actions the plane accepted, with the label the browser would show. */
  readonly actions: Array<{ method: string; label: string; params: unknown }> = [];

  enableControl(): void {
    this.view = createControlView("space-1", 0);
    this.apply({ type: "lease", lease: { holder: "agent", principalId: this.agentPrincipalId, epoch: 5, runtimeGeneration: 3 } });
  }

  private apply(event: Parameters<typeof reduceControlView>[1]): void {
    this.view = reduceControlView(this.view!, event, Date.now());
    const lease = (this.spaces[0] as { lease: Record<string, unknown> }).lease;
    lease.epoch = this.view.leaseEpoch;
    lease.holder = this.view.phase === "person" ? "human" : "agent";
    lease.controlPhase = this.view.phase;
  }

  /** The person presses Take over in the browser: the agent's tasks are paused and the lease is theirs. */
  personTakesOver(): void {
    // Like the control plane: only a task that was active is paused by the takeover (and resumed by the hand back).
    this.pausedByPerson = this.taskState === "active";
    this.apply({ type: "takeover_requested" });
    this.apply({ type: "lease", lease: { holder: "human", principalId: "person", epoch: this.view!.leaseEpoch + 1, runtimeGeneration: 3 } });
    this.apply({ type: "takeover_completed" });
    this.taskState = "interrupted";
  }
  private pausedByPerson = false;

  /** The person presses Hand back: a new epoch, the paused task resumes, the agent must look again. */
  personHandsBack(): void {
    this.apply({ type: "lease", lease: { holder: "agent", principalId: this.agentPrincipalId, epoch: this.view!.leaseEpoch + 1, runtimeGeneration: 3 } });
    if (this.pausedByPerson) this.taskState = "active";
  }

  private controlReceipt(command: CommandEnvelope): Partial<Receipt> | undefined {
    if (this.view === undefined) return undefined;
    const refusal = admitAgentAction(this.view, {
      method: command.method, principalId: this.agentPrincipalId, expectedEpoch: command.expectedEpoch
    });
    if (refusal !== undefined) return { status: "failed", errorCode: "LEASE_STALE", refusal };
    if (command.expectedEpoch !== this.view.leaseEpoch) return { status: "failed", errorCode: "LEASE_STALE" };
    return undefined;
  }

  readonly fetch: AuthorizedFetch = async (input, init = {}) => {
    const url = new URL(String(input));
    this.hits.push((init.method ?? "GET") + " " + url.pathname);
    if (url.pathname === "/spaces" || url.pathname === "/product/spaces") {
      return Response.json(this.spaces);
    }
    if (url.pathname === "/product/control/view") {
      if (this.view === undefined) return Response.json({ errorCode: "INVALID_ARGUMENT" }, { status: 404 });
      const view = this.taskName === undefined ? this.view : { ...this.view, taskName: this.taskName };
      return Response.json({ controlView: view, watched: false });
    }
    if (url.pathname === "/commands" || url.pathname === "/product/commands") {
      const command = JSON.parse(String(init.body)) as CommandEnvelope;
      this.commands.push(command);
      if (this.delayMs > 0) await new Promise((resolve) => setTimeout(resolve, this.delayMs));
      const configured = this.replies.get(command.method);
      const refused = this.controlReceipt(command);
      const reply = refused ?? (typeof configured === "function" ? configured(command) : configured);
      if (reply === "hang") {
        await new Promise<never>((_, reject) => init.signal?.addEventListener("abort", () => reject(new DOMException("aborted", "AbortError"))));
      }
      if (reply !== undefined && typeof reply === "object" && "http" in reply) {
        return Response.json(reply.body ?? {}, { status: reply.http });
      }
      const body = this.defaultReply(command, reply as Partial<Receipt> | undefined);
      if (this.view !== undefined && body.status === "applied") {
        if (isLookMethod(command.method)) this.apply({ type: "snapshot_taken" });
        const described = describeAction(command);
        this.actions.push({ method: command.method, label: described.label, params: command.params });
      }
      return Response.json({ requestId: command.requestId, runtimeGeneration: command.expectedRuntimeGeneration, ...body });
    }
    return new Response("not found", { status: 404 });
  };

  methods(): string[] {
    return this.commands.map((command) => command.method);
  }

  private defaultReply(command: CommandEnvelope, reply: Partial<Receipt> | undefined): Partial<Receipt> {
    if (reply !== undefined) return { status: "applied", ...reply };
    const task = (state = this.taskState): Task & { name?: string } => ({
      id: "task-1", spaceId: "space-1", createdBy: "u", state, pages: {}, ...(this.taskName === undefined ? {} : { name: this.taskName })
    }) as Task;
    switch (command.method) {
      case "task.create": {
        const name = (command.params as { name?: unknown }).name;
        if (typeof name === "string") this.taskName = name;
        return { status: "applied", result: { task: task() } };
      }
      case "task.get": return { status: "applied", result: { task: task() } };
      case "task.list": return { status: "applied", result: { tasks: [task()] } };
      case "task.interrupt": this.taskState = "interrupted"; return { status: "applied", result: { task: task() } };
      case "task.resume": this.taskState = "active"; return { status: "applied", result: { task: task() } };
      case "task.finish": this.taskState = "finished"; return { status: "applied", result: { task: task("finished"), closedPageIds: ["page-2"], retainedTaskPageIds: [] } };
      case "page.snapshot": return { status: "applied", result: { page: this.page(), snapshot: { nodes: [], truncated: false } } };
      case "page.element_snapshot": return { status: "applied", result: {
        page: this.page(), snapshot: { nodes: [], truncated: false }, elements: [], elementsTruncated: false, nonce: "n"
      } };
      case "page.element_fill": return { status: "applied", result: { verified: true, found: true } };
      case "pages.list": return { status: "applied", result: { pages: [this.page()] } };
      case "pages.create": return { status: "applied", result: { page: this.page() } };
      default: return { status: "applied" };
    }
  }

  page(overrides: Record<string, unknown> = {}) {
    return {
      pageId: "page-2", spaceId: "space-1", runtimeGeneration: 3, documentGeneration: 0, transferGeneration: 0,
      url: "http://127.0.0.1/x", title: "X", active: true, lifecycleState: "open", ...overrides
    };
  }
}
