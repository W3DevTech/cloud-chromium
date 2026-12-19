import type { CommandEnvelope, Receipt } from "../../../../packages/contracts/src";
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

  readonly fetch: AuthorizedFetch = async (input, init = {}) => {
    const url = new URL(String(input));
    this.hits.push((init.method ?? "GET") + " " + url.pathname);
    if (url.pathname === "/spaces" || url.pathname === "/product/spaces") {
      return Response.json(this.spaces);
    }
    if (url.pathname === "/commands" || url.pathname === "/product/commands") {
      const command = JSON.parse(String(init.body)) as CommandEnvelope;
      this.commands.push(command);
      if (this.delayMs > 0) await new Promise((resolve) => setTimeout(resolve, this.delayMs));
      const configured = this.replies.get(command.method);
      const reply = typeof configured === "function" ? configured(command) : configured;
      if (reply === "hang") {
        await new Promise<never>((_, reject) => init.signal?.addEventListener("abort", () => reject(new DOMException("aborted", "AbortError"))));
      }
      if (reply !== undefined && typeof reply === "object" && "http" in reply) {
        return Response.json(reply.body ?? {}, { status: reply.http });
      }
      const body = this.defaultReply(command, reply as Partial<Receipt> | undefined);
      return Response.json({ requestId: command.requestId, runtimeGeneration: command.expectedRuntimeGeneration, ...body });
    }
    return new Response("not found", { status: 404 });
  };

  methods(): string[] {
    return this.commands.map((command) => command.method);
  }

  private defaultReply(command: CommandEnvelope, reply: Partial<Receipt> | undefined): Partial<Receipt> {
    if (reply !== undefined) return { status: "applied", ...reply };
    const task = (state = this.taskState) => ({ id: "task-1", spaceId: "space-1", createdBy: "u", state, pages: {} });
    switch (command.method) {
      case "task.create": return { status: "applied", result: { task: task() } };
      case "task.get": return { status: "applied", result: { task: task() } };
      case "task.list": return { status: "applied", result: { tasks: [task()] } };
      case "task.interrupt": this.taskState = "interrupted"; return { status: "applied", result: { task: task() } };
      case "task.resume": this.taskState = "active"; return { status: "applied", result: { task: task() } };
      case "task.finish": this.taskState = "finished"; return { status: "applied", result: { task: task("finished"), closedPageIds: ["page-2"], retainedTaskPageIds: [] } };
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
