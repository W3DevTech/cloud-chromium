// A browser for tests of the local connection: a real Unix socket server following section 2 of
// .agents/tasks/2026-12-24/02-local-agent-space/DESIGN.md. It keeps just enough state for one session at a time.
import { chmodSync, mkdirSync, rmSync } from "node:fs";
import { createServer, type IncomingMessage, type Server, type ServerResponse } from "node:http";
import type { Socket } from "node:net";
import { join } from "node:path";
import { browserIdFor } from "../../src/mcp/local-connection";

export type FakePhase = "agent" | "person" | "handed_back";

interface Page {
  pageId: string; url: string; title: string; documentGeneration: number; texts: string[];
  /** Set while the address opened in it has not committed. */
  loading?: boolean;
}

interface Session {
  id: string;
  token: string;
  stream: ServerResponse;
  spaceId?: string;
  phase: FakePhase;
  epoch: number;
  sequence: number;
  tasks: Map<string, { id: string; name?: string; state: string }>;
  pages: Map<string, Page>;
}

type Body = Record<string, any>;

export class FakeLocalBrowser {
  readonly browserId: string;
  readonly socketPath: string;
  readonly userDataDir: string;
  /** Every request, as "METHOD path" or, for commands, the command method. */
  readonly requests: string[] = [];
  readonly clientNames: string[] = [];
  sessions = 0;
  session?: Session;
  protocolVersions = [1];
  /** Answer session/create with this error. */
  createError?: { status: number; code: string; message: string };
  /** Text every page holds after it loads. */
  texts = ["Example story"];
  /** How long pages.create takes to commit; the page is listed as about:blank and loading until then. */
  loadDelayMs = 0;
  /** pages.create answers without a page, as a download does. */
  noPage = false;
  /** How many listings leave the newest page out. */
  hideListings = 0;
  /** Looks at a page fail this way, this many times. */
  lookFailures: string[] = [];
  private server?: Server;
  private readonly sockets = new Set<Socket>();
  private ping?: ReturnType<typeof setInterval>;

  constructor(runtimeDirectory: string, name = "profile", private readonly options: { pingMs?: number } = {}) {
    this.userDataDir = join(runtimeDirectory, name);
    this.browserId = browserIdFor(this.userDataDir);
    const directory = join(runtimeDirectory, "cloudchromium");
    mkdirSync(directory, { recursive: true, mode: 0o700 });
    chmodSync(directory, 0o700);
    this.socketPath = join(directory, "agent-" + this.browserId + ".sock");
  }

  async start(): Promise<this> {
    const server = createServer((request, response) => void this.handle(request, response));
    server.on("connection", (socket) => {
      this.sockets.add(socket);
      socket.once("close", () => this.sockets.delete(socket));
    });
    await new Promise<void>((resolve) => server.listen(this.socketPath, resolve));
    chmodSync(this.socketPath, 0o600);
    this.server = server;
    return this;
  }

  /** The browser dies: every connection drops with no `ended` line. */
  async crash(): Promise<void> {
    clearInterval(this.ping);
    delete this.session;
    for (const socket of this.sockets) socket.destroy();
    const server = this.server;
    delete this.server;
    if (server !== undefined) await new Promise<void>((resolve) => server.close(() => resolve()));
    rmSync(this.socketPath, { force: true });
  }

  /** Ends the session, as the browser does for Stop, a closed Space and so on. */
  end(reason: string): void {
    const session = this.session;
    if (session === undefined) return;
    delete this.session;
    clearInterval(this.ping);
    session.stream.end(JSON.stringify({ type: "ended", reason }) + "\n");
  }

  takeOver(): void { this.change("person"); }
  handBack(): void {
    // With no page to look at, the browser asks for no look.
    this.change(this.session!.pages.size === 0 ? "agent" : "handed_back");
  }

  private change(phase: FakePhase): void {
    const session = this.session!;
    session.phase = phase;
    session.epoch += 1;
    session.sequence += 1;
  }

  private send(response: ServerResponse, status: number, body: unknown): void {
    if (response.destroyed || response.writableEnded) return;
    const text = JSON.stringify(body);
    response.writeHead(status, {
      "content-type": "application/json", "cache-control": "no-store", "content-length": Buffer.byteLength(text)
    });
    response.end(text);
  }

  private error(response: ServerResponse, status: number, code: string, message: string): void {
    this.send(response, status, { error: { code, message } });
  }

  private space(session: Session): Body {
    return {
      spaceId: session.spaceId, runtimeState: "running", runtimeGeneration: 1,
      lease: { holder: session.phase === "person" ? "human" : "agent", epoch: session.epoch, runtimeGeneration: 1 }
    };
  }

  private async handle(request: IncomingMessage, response: ServerResponse): Promise<void> {
    const headers = request.headers;
    if (headers.origin !== undefined || headers.host !== "localhost" || Object.keys(headers).some((name) => name.startsWith("sec-fetch-"))) {
      return this.error(response, 403, "NOT_AUTHORIZED", "Forbidden header.");
    }
    const chunks: Buffer[] = [];
    for await (const chunk of request) chunks.push(chunk as Buffer);
    const path = request.url!;
    if (request.method === "POST" && headers["content-type"] !== "application/json") {
      return this.error(response, 415, "INVALID_ARGUMENT", "Wrong content type.");
    }
    const body = chunks.length === 0 ? {} : JSON.parse(Buffer.concat(chunks).toString()) as Body;
    this.requests.push(path === "/product/commands" ? body.method : request.method + " " + path);
    if (path === "/local/v1/info") {
      return this.send(response, 200, {
        service: "cloudchromium-local-agent", protocolVersions: this.protocolVersions, browserId: this.browserId,
        browserVersion: "160.0.0.0", userDataDir: this.userDataDir
      });
    }
    if (path === "/local/v1/session") return this.startSession(response, body);
    const session = this.session;
    if (session === undefined || headers.authorization !== "Bearer " + session.token) {
      return this.error(response, 401, "SESSION_ENDED", "Unknown token.");
    }
    if (path === "/product/spaces") return this.send(response, 200, session.spaceId === undefined ? [] : [this.space(session)]);
    if (path === "/product/spaces/create") {
      if (this.createError !== undefined) {
        return this.error(response, this.createError.status, this.createError.code, this.createError.message);
      }
      if (Object.keys(body).length !== 0) return this.error(response, 400, "INVALID_ARGUMENT", "No fields are allowed.");
      session.spaceId = "window-" + session.id;
      return this.send(response, 200, this.space(session));
    }
    if (path === "/product/control/view") {
      return this.send(response, 200, {
        controlView: {
          spaceId: session.spaceId, phase: session.phase, sequence: session.sequence, leaseEpoch: session.epoch,
          runtimeGeneration: 1, agentPrincipalId: "local-agent:" + session.id, inFlight: 0, clickWasInFlight: false,
          snapshotRequired: session.phase === "handed_back", pausedTaskIds: [], updatedAtMs: Date.now()
        },
        watched: true
      });
    }
    if (path === "/product/commands") return this.command(session, response, body);
    return this.error(response, 404, "NOT_FOUND", "Unknown route.");
  }

  private startSession(response: ServerResponse, body: Body): void {
    if (body.protocolVersion !== 1) return this.error(response, 426, "UNSUPPORTED_PROTOCOL", "Version 1 only.");
    this.end("lost");
    this.sessions += 1;
    this.clientNames.push(body.clientName);
    const session: Session = {
      id: "s-" + this.sessions.toString(16).padStart(8, "0"), token: "token-" + this.sessions + "-" + "x".repeat(32), stream: response,
      phase: "agent", epoch: 1, sequence: 1, tasks: new Map(), pages: new Map()
    };
    this.session = session;
    response.writeHead(200, { "content-type": "application/x-ndjson", "cache-control": "no-store" });
    response.write(JSON.stringify({ type: "session", protocolVersion: 1, sessionId: session.id, token: session.token, browserId: this.browserId }) + "\n");
    this.ping = setInterval(() => response.write(JSON.stringify({ type: "ping" }) + "\n"), this.options.pingMs ?? 15_000);
    this.ping.unref();
    response.once("close", () => { if (this.session === session) delete this.session; });
  }

  private async command(session: Session, response: ServerResponse, command: Body): Promise<void> {
    const base = { requestId: command.requestId, runtimeGeneration: 1 };
    const applied = (result: unknown) => this.send(response, 200, { ...base, status: "applied", result });
    const failed = (errorCode: string, extra: Body = {}) => this.send(response, 200, { ...base, status: "failed", errorCode, ...extra });
    const refused = (reason: string) => failed("LEASE_STALE", {
      refusal: { reason, message: reason, retryable: reason === "snapshot_required", nextStep: "wait", currentEpoch: session.epoch }
    });
    const method = command.method as string;
    // The browser's Admit rules (local_agent_protocol.cc).
    const refusal = (): boolean => {
      const task = ["task.get", "task.list", "task.finish", "task.cancel"].includes(method);
      if (session.phase === "person" && !task) {
        refused("person_in_control");
        return true;
      }
      if (session.phase === "handed_back" && !task && (!["task.interrupt", "pages.list", "page.snapshot"].includes(method) ||
        (method === "page.snapshot" && command.expectedEpoch !== session.epoch))) {
        refused("snapshot_required");
        return true;
      }
      return false;
    };
    if (refusal()) return;
    if (command.expectedEpoch !== session.epoch) return failed("LEASE_STALE");
    const summary = (page: Page) => ({
      pageId: page.pageId, spaceId: session.spaceId, runtimeGeneration: 1, documentGeneration: page.documentGeneration,
      url: page.url, title: page.title, active: true, lifecycleState: "open", ...(page.loading === true ? { loading: true } : {})
    });
    const task = (entry: { id: string; name?: string; state: string }) =>
      ({ ...entry, spaceId: session.spaceId, createdBy: "local-agent:" + session.id, pages: {} });
    const load = (page: Page, url: string) => {
      page.url = url;
      page.title = "Title of " + url;
      page.documentGeneration += 1;
      page.texts = [...this.texts];
    };
    const page = session.pages.get(command.pageId);
    // A snapshot names no refs, so the browser does not hold it to a document generation.
    if (command.pageId !== undefined && (page === undefined || (method !== "page.snapshot" &&
      command.expectedDocumentGeneration !== undefined && page.documentGeneration !== command.expectedDocumentGeneration))) {
      return failed("REF_STALE");
    }
    switch (method) {
      case "task.create": {
        const entry = { id: "task-" + session.id.slice(2) + "-" + (session.tasks.size + 1), state: "active", ...(command.params.name ? { name: command.params.name } : {}) };
        session.tasks.set(entry.id, entry);
        return applied({ task: task(entry) });
      }
      case "task.get": return applied({ task: task(session.tasks.get(command.taskId)!) });
      case "task.list": return applied({ tasks: [...session.tasks.values()].map(task) });
      case "task.interrupt":
        this.takeOver();
        return applied({ task: task(session.tasks.get(command.taskId)!) });
      case "task.finish":
      case "task.cancel": {
        const entry = session.tasks.get(command.taskId)!;
        entry.state = method === "task.finish" ? "finished" : "cancelled";
        applied({ task: task(entry), closedPageIds: [], retainedTaskPageIds: [...session.pages.keys()] });
        if ([...session.tasks.values()].every((other) => other.state !== "active")) this.end("task_finished");
        return;
      }
      case "pages.list": {
        const listed = [...session.pages.values()];
        if (this.hideListings > 0) {
          this.hideListings -= 1;
          listed.pop();
        }
        if (session.pages.size === 0 && session.phase === "handed_back") {
          session.phase = "agent";
          session.sequence += 1;
        }
        return applied({ pages: listed.map(summary) });
      }
      case "pages.create": {
        const created: Page = { pageId: "native-" + (session.pages.size + 1), url: "about:blank", title: "", documentGeneration: 0, texts: [] };
        session.pages.set(created.pageId, created);
        const url = command.params.url as string;
        if (this.noPage) {
          // Blank, and no longer loading.
        } else if (this.loadDelayMs > 0) {
          created.loading = true;
          setTimeout(() => { delete created.loading; load(created, url); }, this.loadDelayMs).unref();
        } else {
          load(created, url);
        }
        return applied({ page: summary(created) });
      }
      case "page.goto":
        load(page!, command.params.url);
        return applied(summary(page!));
      case "page.close":
        session.pages.delete(command.pageId);
        return applied({});
      case "page.snapshot": {
        const failure = this.lookFailures.shift();
        if (failure !== undefined) return failed(failure);
        if (session.phase === "handed_back") {
          session.phase = "agent";
          session.sequence += 1;
        }
        return applied({
          page: summary(page!),
          snapshot: {
            truncated: false,
            nodes: [{ role: "rootWebArea", name: page!.title, depth: 0 },
              { role: "genericContainer", name: "", depth: 1 },
              ...page!.texts.map((name) => ({ role: "link", name, depth: 2, ref: "ignored" }))]
          }
        });
      }
      case "page.wait_for": {
        const wanted = String(command.params.condition).slice("text:".length);
        const deadline = Date.now() + command.params.timeoutMs;
        while (Date.now() < deadline) {
          if (response.destroyed || this.session !== session || refusal()) return;
          if (page!.texts.some((text) => text.includes(wanted))) return applied({ matched: true, text: wanted, page: summary(page!) });
          await new Promise((resolve) => setTimeout(resolve, 20));
        }
        return failed("DEADLINE_EXCEEDED");
      }
      default: return failed("INVALID_ARGUMENT", method === "page.element_snapshot" ? { failure: { reason: "unsupported_runtime" } } : {});
    }
  }
}
