// The connection to a CloudChromium already running on this computer: HTTP over a Unix socket that only the
// same OS account can use. This file finds the browser, holds the session stream and sends requests.
// It never starts a browser; the only program it may run is getconf, to find the temporary directory on macOS.
// Protocol: section 2 of .agents/tasks/2026-12-24/02-local-agent-space/DESIGN.md.
import { execFileSync } from "node:child_process";
import { createHash } from "node:crypto";
import { lstatSync, readdirSync } from "node:fs";
import { request as httpRequest, type ClientRequest, type IncomingMessage } from "node:http";
import { tmpdir } from "node:os";
import { isAbsolute, join, resolve } from "node:path";
import type { AuthorizedFetch } from "./control-plane";
import { McpToolError, type McpErrorCode } from "./errors";

export const LOCAL_SERVICE = "cloudchromium-local-agent";
export const LOCAL_PROTOCOL_VERSION = 1;
/** Makes the control plane client use the product routes; only the path is sent, over the socket. */
export const LOCAL_COMMAND_URL = "http://localhost/product/commands";

const SOCKET_NAME = /^agent-([0-9a-f]{12})\.sock$/;
const INFO_TIMEOUT_MS = 2_000;
const SESSION_TIMEOUT_MS = 10_000;
/** The browser pings every 15 s; this long without a line means the connection is gone. */
const IDLE_TIMEOUT_MS = 45_000;
const MAX_BODY_BYTES = 8 * 1024 * 1024;
/** How long a failed call waits for the session stream to say why. */
const SETTLE_MS = 500;
/** How long a command may still answer after its session ended. */
const END_GRACE_MS = 1_000;

export const NOT_REACHABLE =
  "No running CloudChromium accepts local agents. Open CloudChromium, go to Settings > Labs, and turn on " +
  "\"Let agents on this computer use the browser\". Run this as the same user account as the browser. " +
  "This tool never starts a browser itself.";

const BROWSER_CLOSED = "The browser was closed. Do not start another browser; ask the user to open CloudChromium.";

const ENDED: Record<string, string> = {
  stopped_by_user: "The user stopped the agent. Ask them before you start again.",
  space_closed: "The user closed the agent's Space. Ask them before you start again.",
  disabled: "The user turned off local agents in Settings.",
  browser_quit: BROWSER_CLOSED,
  lost: BROWSER_CLOSED,
  task_finished: "This session ended because its task finished. Call task_create to start a new one.",
  sharing_changed: "The user changed which profile agents use, so this session ended. Call task_create to start a new one."
};

export function sessionEndedError(reason: string): McpToolError {
  return new McpToolError("SESSION_ENDED", ENDED[reason] ?? "The browser ended this session.");
}

/** The id a browser uses in its socket name. */
export function browserIdFor(userDataDir: string): string {
  return createHash("sha256").update(resolve(userDataDir)).digest("hex").slice(0, 12);
}

/** Where a browser may have put its socket (DESIGN.md 1.1 and 1.4). */
export function socketDirectories(env: NodeJS.ProcessEnv = process.env, platform: NodeJS.Platform = process.platform): string[] {
  const uid = process.getuid?.();
  const out: string[] = [];
  if (platform === "linux" && uid !== undefined) {
    const runtime = env.XDG_RUNTIME_DIR;
    if (runtime !== undefined && isAbsolute(runtime)) out.push(join(runtime, "cloudchromium"));
    out.push("/run/user/" + uid + "/cloudchromium", "/tmp/cloudchromium-" + uid);
  } else if (platform === "darwin") {
    out.push(join(tmpdir(), "cloudchromium"));
    try {
      const temp = execFileSync("/usr/bin/getconf", ["DARWIN_USER_TEMP_DIR"], { encoding: "utf8", timeout: 2_000 }).trim();
      if (isAbsolute(temp)) out.push(join(temp, "cloudchromium"));
    } catch { /* the first candidate is the usual one */ }
  }
  return [...new Set(out.map((path) => resolve(path)))];
}

export interface FoundBrowser {
  browserId: string;
  socketPath: string;
  userDataDir: string;
  browserVersion: string;
  protocolVersions: number[];
}

/** The sockets in `directory` that are safe to use: the directory is ours and private, the socket is ours. */
function ownSockets(directory: string): Array<{ id: string; path: string }> {
  const uid = process.getuid?.();
  try {
    const stat = lstatSync(directory);
    if (!stat.isDirectory() || stat.uid !== uid || (stat.mode & 0o777) !== 0o700) return [];
    return readdirSync(directory).flatMap((name) => {
      const match = SOCKET_NAME.exec(name);
      if (match === null) return [];
      const path = join(directory, name);
      try {
        const socket = lstatSync(path);
        return socket.isSocket() && socket.uid === uid ? [{ id: match[1]!, path }] : [];
      } catch {
        return [];
      }
    });
  } catch {
    return [];
  }
}

interface SocketRequest {
  socketPath: string;
  method: string;
  path: string;
  headers?: Record<string, string>;
  body?: string;
  signal?: AbortSignal;
  onRequest?: (request: ClientRequest) => void;
}

function abortError(): Error {
  return new DOMException("The operation was aborted.", "AbortError");
}

/** Starts a request on the socket and resolves with the response head. Redirects are refused. */
function open(options: SocketRequest): Promise<{ request: ClientRequest; response: IncomingMessage }> {
  return new Promise((resolvePromise, reject) => {
    if (options.signal?.aborted) { reject(abortError()); return; }
    const request = httpRequest({
      socketPath: options.socketPath,
      method: options.method,
      path: options.path,
      agent: false,
      headers: {
        ...options.headers,
        host: "localhost",
        ...(options.body === undefined ? {} : { "content-length": String(Buffer.byteLength(options.body)) })
      }
    });
    const onAbort = () => { reject(abortError()); request.destroy(); };
    options.signal?.addEventListener("abort", onAbort, { once: true });
    request.once("close", () => {
      options.signal?.removeEventListener("abort", onAbort);
      reject(new Error("the connection closed before an answer"));
    });
    request.on("error", reject);
    request.once("response", (response) => {
      const status = response.statusCode ?? 0;
      if (status < 200 || (status >= 300 && status < 400)) {
        request.destroy();
        reject(new Error("unexpected HTTP " + status));
        return;
      }
      resolvePromise({ request, response });
    });
    options.onRequest?.(request);
    request.end(options.body);
  });
}

function readBody(response: IncomingMessage): Promise<Buffer> {
  return new Promise((resolvePromise, reject) => {
    const chunks: Buffer[] = [];
    let size = 0;
    response.on("data", (chunk: Buffer) => {
      size += chunk.length;
      if (size > MAX_BODY_BYTES) {
        response.destroy();
        reject(new Error("the answer is over " + MAX_BODY_BYTES + " bytes"));
        return;
      }
      chunks.push(chunk);
    });
    response.once("end", () => resolvePromise(Buffer.concat(chunks)));
    response.once("error", reject);
    response.once("close", () => reject(new Error("the connection closed in the middle of an answer")));
  });
}

async function socketFetch(options: SocketRequest): Promise<Response> {
  const { request, response } = await open(options);
  const abort = () => request.destroy();
  options.signal?.addEventListener("abort", abort, { once: true });
  try {
    const body = await readBody(response);
    const status = response.statusCode!;
    const type = response.headers["content-type"];
    return new Response(status === 204 || status === 205 ? null : new Uint8Array(body), {
      status, ...(type === undefined ? {} : { headers: { "content-type": type } })
    });
  } catch (error) {
    throw options.signal?.aborted ? abortError() : error;
  } finally {
    options.signal?.removeEventListener("abort", abort);
  }
}

async function probe(id: string, socketPath: string): Promise<FoundBrowser | undefined> {
  try {
    const response = await socketFetch({
      socketPath, method: "GET", path: "/local/v1/info", signal: AbortSignal.timeout(INFO_TIMEOUT_MS)
    });
    if (!response.ok) return undefined;
    const info = await response.json() as Partial<FoundBrowser> & { service?: unknown };
    if (info.service !== LOCAL_SERVICE || info.browserId !== id || !Array.isArray(info.protocolVersions)) return undefined;
    return {
      browserId: id, socketPath, protocolVersions: info.protocolVersions,
      userDataDir: String(info.userDataDir ?? ""), browserVersion: String(info.browserVersion ?? "")
    };
  } catch {
    // Nothing is listening (a browser that crashed leaves its socket behind) or it is not ours to talk to.
    return undefined;
  }
}

const HTTP_ERRORS: Partial<Record<string, string>> = {
  SPACES_OFF: "Ask the user to turn on Spaces in Settings > Appearance.",
  ONBOARDING_OPEN: "Ask the user to finish the welcome guide in the browser.",
  NO_WINDOW: "Ask the user to open a browser window.",
  SHARED_PROFILE_MISSING: "Ask the user to choose the profile for agents again in Settings > Labs.",
  SPACE_EXISTS: "Call task_list.",
  TOO_LARGE: "Send less at once.",
  NOT_AUTHORIZED: "Call task_create to start a new task.",
  INVALID_ARGUMENT: "Check the arguments.",
  INTERNAL: "Try again, or ask the user to look at the browser."
};

/** What to do about a limit, by what the browser says was limited. */
function tooMany(message: string): string {
  if (/\btabs\b/i.test(message)) return "Close a page you no longer need with page_close.";
  if (/\btasks\b/i.test(message)) return "Finish a task you no longer need with task_stop.";
  if (/\bcommands\b/i.test(message)) return "Wait for the running commands to finish.";
  return "Wait, or ask the user to stop another agent.";
}

async function httpError(response: Response, what: string): Promise<McpToolError> {
  const body = await response.json().catch(() => undefined) as { error?: { code?: unknown; message?: unknown } } | undefined;
  const code = typeof body?.error?.code === "string" ? body.error.code : undefined;
  const message = typeof body?.error?.message === "string" ? body.error.message.slice(0, 300) : "HTTP " + response.status + ".";
  if (code === "UNSUPPORTED_PROTOCOL") {
    return new McpToolError("BROWSER_VERSION", "This browser speaks another version of the local agent protocol. " + message,
      "Update CloudChromium and this MCP server so that they match.");
  }
  if (code === "TOO_MANY") return new McpToolError("TOO_MANY", what + " failed: " + message, tooMany(message));
  const known = code !== undefined && code in HTTP_ERRORS;
  return new McpToolError(known ? code as McpErrorCode : "ENDPOINT_REJECTED", what + " failed: " + message,
    known ? HTTP_ERRORS[code!] : undefined);
}

interface Session {
  number: number;
  socketPath: string;
  token: string;
  /** Why it ended, once it has. */
  ended?: string;
  stream: ClientRequest;
  requests: Set<ClientRequest>;
  closed: Promise<void>;
  finish: (reason: string) => void;
}

export interface LocalConnectionOptions {
  /** The browser to use when several run (--browser). */
  browser?: string;
  /** The directories to look in; the platform's by default. */
  directories?: () => string[];
  idleTimeoutMs?: number;
}

export class LocalConnection {
  /** The name the browser shows the person for this agent. */
  clientName: () => string = () => "MCP agent";
  private session?: Session;
  private opening?: Promise<number>;
  private opened = 0;
  /** Why earlier sessions ended, by number. A session released by this client has no entry. */
  private readonly reasons = new Map<number, string>();

  constructor(private readonly options: LocalConnectionOptions = {}) {}

  /** The one running browser to use. Throws BROWSER_UNREACHABLE, BROWSER_AMBIGUOUS or BROWSER_VERSION. */
  async find(): Promise<FoundBrowser> {
    const wanted = this.options.browser;
    const sockets = (this.options.directories ?? socketDirectories)().flatMap(ownSockets)
      .filter((socket) => wanted === undefined || socket.id === wanted);
    const found = new Map<string, FoundBrowser>();
    for (const browser of await Promise.all(sockets.map((socket) => probe(socket.id, socket.path)))) {
      if (browser !== undefined && !found.has(browser.browserId)) found.set(browser.browserId, browser);
    }
    const browsers = [...found.values()];
    if (browsers.length === 0) {
      throw new McpToolError("BROWSER_UNREACHABLE",
        NOT_REACHABLE + (wanted === undefined ? "" : " No browser with the id " + wanted + " was found."));
    }
    if (browsers.length > 1) {
      throw new McpToolError("BROWSER_AMBIGUOUS",
        "More than one CloudChromium is running. Choose one with --browser <id>:\n" +
        browsers.map((browser) => "  " + browser.browserId + "  " + browser.userDataDir).join("\n"));
    }
    const browser = browsers[0]!;
    if (!browser.protocolVersions.includes(LOCAL_PROTOCOL_VERSION)) {
      throw new McpToolError("BROWSER_VERSION", "This browser speaks another version of the local agent protocol.",
        "Update CloudChromium and this MCP server so that they match.");
    }
    return browser;
  }

  /** The number of the session that is open now. */
  get live(): number | undefined {
    return this.session !== undefined && this.session.ended === undefined ? this.session.number : undefined;
  }

  /** The error for a task whose session is over, or undefined while it is open. */
  fault(number: number | undefined): McpToolError | undefined {
    if (number === undefined || number === this.live) return undefined;
    return sessionEndedError(this.reasons.get(number) ?? "task_finished");
  }

  check(number: number | undefined): void {
    const fault = this.fault(number);
    if (fault !== undefined) throw fault;
  }

  /** Waits a moment for the stream of session `number` to report that it ended. */
  async settle(number: number | undefined, ms = SETTLE_MS): Promise<void> {
    const session = this.session;
    if (session === undefined || session.number !== number || session.ended !== undefined) return;
    let timer: ReturnType<typeof setTimeout> | undefined;
    await Promise.race([session.closed, new Promise<void>((done) => { timer = setTimeout(done, ms); })]);
    clearTimeout(timer);
  }

  /** The open session, or a new one. This is what makes the browser show a Space, so only task_create calls it. */
  async openSession(signal?: AbortSignal): Promise<number> {
    if (this.live !== undefined) return this.live;
    this.opening ??= this.start(signal).finally(() => { this.opening = undefined; });
    return this.opening;
  }

  private async start(signal?: AbortSignal): Promise<number> {
    const browser = await this.find();
    const limit = AbortSignal.any([AbortSignal.timeout(SESSION_TIMEOUT_MS), ...(signal === undefined ? [] : [signal])]);
    // The signal covers the wait for the first line only: afterwards the stream lives as long as the session.
    const starting = new AbortController();
    const abort = () => starting.abort();
    limit.addEventListener("abort", abort, { once: true });
    try {
      if (limit.aborted) throw abortError();
      const { request, response } = await open({
        socketPath: browser.socketPath, method: "POST", path: "/local/v1/session", signal: starting.signal,
        headers: { "content-type": "application/json" },
        body: JSON.stringify({
          protocolVersion: LOCAL_PROTOCOL_VERSION,
          clientName: this.clientName().trim().slice(0, 80) || "MCP agent",
          clientPid: process.pid
        })
      });
      if (response.statusCode !== 200) {
        const body = await readBody(response);
        throw await httpError(new Response(new Uint8Array(body), { status: response.statusCode! }), "Opening a session");
      }
      return await this.follow(browser.socketPath, request, response, starting.signal);
    } catch (error) {
      if (error instanceof McpToolError || signal?.aborted) throw error;
      throw new McpToolError("BROWSER_UNREACHABLE", "The browser did not open a session (" +
        (error instanceof Error ? error.message : String(error)) + "). " + NOT_REACHABLE);
    } finally {
      limit.removeEventListener("abort", abort);
    }
  }

  /** Reads the session stream. Resolves once the browser has sent the session line. */
  private follow(socketPath: string, stream: ClientRequest, response: IncomingMessage, signal: AbortSignal): Promise<number> {
    return new Promise((resolvePromise, reject) => {
      let session: Session | undefined;
      let over = false;
      let idle: ReturnType<typeof setTimeout> | undefined;
      let settled!: () => void;
      const closed = new Promise<void>((done) => { settled = done; });
      const finish = (reason: string) => {
        if (over) return;
        over = true;
        clearTimeout(idle);
        signal.removeEventListener("abort", onAbort);
        stream.destroy();
        if (session === undefined) {
          reject(new Error("the session stream closed before it started"));
          return;
        }
        session.ended = reason;
        if (reason !== "released") {
          this.reasons.set(session.number, reason);
          const pending = session.requests;
          setTimeout(() => { for (const request of pending) request.destroy(); }, END_GRACE_MS).unref();
        }
        settled();
      };
      const onAbort = () => finish("lost");
      signal.addEventListener("abort", onAbort, { once: true });
      const arm = () => {
        clearTimeout(idle);
        idle = setTimeout(() => finish("lost"), this.options.idleTimeoutMs ?? IDLE_TIMEOUT_MS);
      };
      const line = (text: string) => {
        let value: { type?: unknown; token?: unknown; reason?: unknown };
        try { value = JSON.parse(text) as typeof value; } catch { return; }
        if (session === undefined) {
          if (value.type !== "session" || typeof value.token !== "string") { finish("lost"); return; }
          signal.removeEventListener("abort", onAbort);
          session = { number: ++this.opened, socketPath, token: value.token, stream, requests: new Set(), closed, finish };
          this.session = session;
          resolvePromise(session.number);
        } else if (value.type === "ended") {
          finish(typeof value.reason === "string" ? value.reason : "lost");
        }
      };
      let buffer = "";
      response.setEncoding("utf8");
      response.on("data", (chunk: string) => {
        arm();
        buffer += chunk;
        for (let at = buffer.indexOf("\n"); at >= 0 && !over; at = buffer.indexOf("\n")) {
          const text = buffer.slice(0, at);
          buffer = buffer.slice(at + 1);
          if (text.trim() !== "") line(text);
        }
        if (buffer.length > 64 * 1024) finish("lost");
      });
      response.on("error", () => finish("lost"));
      response.once("end", () => finish("lost"));
      response.once("close", () => finish("lost"));
      stream.on("error", () => finish("lost"));
      arm();
    });
  }

  /** `fetch` for the product routes, with the session's token. */
  readonly fetch: AuthorizedFetch = async (url, init = {}) => {
    const session = this.session;
    if (session === undefined) {
      throw new McpToolError("NO_TASK", "There is no session with the browser yet.", "Call task_create first.");
    }
    this.check(session.number);
    const target = new URL(url);
    let response: Response;
    let sent: ClientRequest | undefined;
    try {
      response = await socketFetch({
        socketPath: session.socketPath,
        method: init.method ?? "GET",
        path: target.pathname + target.search,
        headers: { ...init.headers as Record<string, string> | undefined, authorization: "Bearer " + session.token },
        ...(typeof init.body === "string" ? { body: init.body } : {}),
        ...(init.signal == null ? {} : { signal: init.signal }),
        onRequest: (request) => { sent = request; session.requests.add(request); }
      });
    } catch (error) {
      if (init.signal?.aborted) throw error;
      await this.settle(session.number);
      this.check(session.number);
      throw new McpToolError("ENDPOINT_UNREACHABLE", "The connection to the browser failed (" +
        (error instanceof Error ? error.message : String(error)) + "), so the outcome is unknown.",
      "Check with page_list or page_snapshot before you repeat the action.");
    } finally {
      if (sent !== undefined) session.requests.delete(sent);
    }
    if (response.ok) return response;
    if (response.status === 401) {
      await this.settle(session.number);
      session.finish("lost");
      this.check(session.number);
    }
    throw await httpError(response, "The request");
  };

  /** Ends the session from this side. The browser keeps the Space. */
  release(): void {
    this.session?.finish("released");
  }
}
