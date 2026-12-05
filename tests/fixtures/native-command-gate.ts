import assert from "node:assert/strict";
import { mkdir, readFile, rename, rm, writeFile } from "node:fs/promises";
import { join } from "node:path";

const NEXT_ROUTE = "/product/native-spaces/commands/next";
const CONTROL_TIMEOUT_MS = 60_000;

export interface NativeCommandGateControl {
  arm(requestId: string): Promise<void>;
  waitUntilDelivered(requestId: string): Promise<void>;
  release(requestId: string): Promise<void>;
  cleanup(): Promise<void>;
  sessionCount(): Promise<number>;
  sessionAt(index: number): Promise<string | undefined>;
  authorizationObservations(): Promise<NativeAuthorizationObservation[]>;
  viewerSessionObservations(): Promise<NativeViewerSessionObservation[]>;
}

export interface NativeAuthorizationObservation {
  host: string;
  method: string;
  path: string;
  status: number;
}

export interface NativeViewerSessionObservation {
  request: {
    requestId?: string;
    spaceId?: string;
    pageId?: string;
    expectedEpoch?: number;
    expectedRuntimeGeneration?: number;
    method?: string;
  };
  status: number;
  requestStatus?: string;
  errorCode?: string;
  runtimeGeneration?: number;
  ticketPresent: boolean;
}

export interface NativeCommandGateServer extends NativeCommandGateControl {
  readonly port: number;
  stop(force?: boolean): Promise<void>;
}

/**
 * A fixture-only HTTPS-gateway backend for holding one real native `/next`
 * response before the browser sees it. It forwards only the exact command
 * polling route; every other product/WebSocket/stream path stays on Caddy's
 * existing control-plane backend.
 */
export async function serveNativeCommandGate(
  port: number,
  upstream: string,
  stateDirectory: string,
  expectedOrigin: string,
): Promise<NativeCommandGateServer> {
  assert(new URL(upstream).protocol === "http:" || new URL(upstream).protocol === "https:");
  const expectedHost = new URL(expectedOrigin).host;
  await mkdir(stateDirectory, { recursive: true, mode: 0o700 });
  const paths = gatePaths(stateDirectory);
  let stateWriteTail: Promise<void> = Promise.resolve();
  async function readEntries<T>(path: string): Promise<T[]> {
    try {
      return JSON.parse(await readFile(path, "utf8")) as T[];
    } catch (error) {
      if ((error as NodeJS.ErrnoException).code === "ENOENT") return [];
      throw error;
    }
  }
  async function appendEntry<T>(path: string, value: T, limit?: number): Promise<void> {
    const operation = stateWriteTail.then(async () => {
      const entries = await readEntries<T>(path);
      entries.push(value);
      const stored = limit === undefined ? entries : entries.slice(-limit);
      await writeMarker(path, JSON.stringify(stored));
    });
    stateWriteTail = operation.catch(() => undefined);
    await operation;
  }
  const server = Bun.serve({
    hostname: "127.0.0.1",
    port,
    idleTimeout: 75,
    maxRequestBodySize: 1024 * 1024,
    async fetch(request) {
      const requestUrl = new URL(request.url);
      if (requestUrl.pathname === "/healthz" && request.method === "GET") {
        return new Response("ok\n", { headers: { "content-type": "text/plain" } });
      }
      const requestHost = request.headers.get("x-forwarded-host") ?? request.headers.get("host") ?? "";
      if (requestHost.toLowerCase() !== expectedHost.toLowerCase()) {
        return new Response(null, { status: 421 });
      }
      if (!requestUrl.pathname.startsWith("/product/") && requestUrl.pathname !== "/viewer/session") {
        return new Response(null, { status: 404 });
      }
      const headers = new Headers(request.headers);
      for (const header of ["connection", "content-length", "host", "transfer-encoding", "upgrade"]) {
        headers.delete(header);
      }
      headers.delete("x-forwarded-host");
      headers.set("accept-encoding", "identity");
      const requestBytes = request.method === "GET" || request.method === "HEAD"
        ? undefined : await request.arrayBuffer();
      const forwardedUrl = new URL(upstream);
      forwardedUrl.pathname = requestUrl.pathname;
      forwardedUrl.search = requestUrl.search;
      const bearer = /^Bearer\s+(.+)$/i.exec(request.headers.get("authorization") ?? "")?.[1];
      const observesBearer = bearer !== undefined && requestUrl.pathname.startsWith("/product/");
      let viewerRequest: NativeViewerSessionObservation["request"] | undefined;
      if (requestUrl.pathname === "/viewer/session" && requestBytes !== undefined) {
        viewerRequest = sanitizeViewerSessionRequest(requestBytes);
      }
      const timeout = AbortSignal.timeout(CONTROL_TIMEOUT_MS);
      let upstreamResponse: Response;
      let responseBytes: ArrayBuffer;
      try {
        upstreamResponse = await fetch(forwardedUrl, {
          method: request.method,
          headers,
          ...(requestBytes === undefined ? {} : { body: requestBytes }),
          redirect: "error",
          signal: timeout,
        });
        responseBytes = await upstreamResponse.arrayBuffer();
      } catch {
        if (timeout.aborted) {
          return Response.json({ errorCode: "NATIVE_TEST_UPSTREAM_TIMEOUT" }, { status: 504 });
        }
        return Response.json({ errorCode: "NATIVE_TEST_UPSTREAM_UNAVAILABLE" }, { status: 502 });
      }
      if (request.method === "POST" && requestUrl.pathname === "/product/login/complete" &&
          upstreamResponse.status === 201) {
        const session = decodeJson(responseBytes) as { sessionId?: unknown } | undefined;
        if (typeof session?.sessionId === "string" && session.sessionId) {
          await appendEntry(paths.sessions, session.sessionId);
        }
      }
      const payload = decodeJson(responseBytes) as {
        command?: { command?: { requestId?: unknown } } | null;
      } | null | undefined;
      const armedId = await readMarker(paths.armed);
      if (requestUrl.pathname === NEXT_ROUTE && armedId !== undefined &&
          payload?.command?.command?.requestId === armedId) {
        await writeMarker(paths.delivered, armedId);
        if (!await waitForMarker(paths.released, armedId, CONTROL_TIMEOUT_MS)) {
          await clearGate(paths, armedId);
          return Response.json({ errorCode: "NATIVE_TEST_GATE_TIMEOUT" }, { status: 504 });
        }
        await clearGate(paths, armedId);
      }
      if (observesBearer) {
        await appendEntry<NativeAuthorizationObservation>(paths.authObservations, {
          host: requestHost,
          method: request.method,
          path: requestUrl.pathname,
          status: upstreamResponse.status,
        }, 512);
      }
      if (viewerRequest !== undefined) {
        const viewerResponse = decodeJson(responseBytes) as Record<string, unknown> | undefined;
        await appendEntry<NativeViewerSessionObservation>(paths.viewerObservations, {
          request: viewerRequest,
          status: upstreamResponse.status,
          ...(typeof viewerResponse?.status === "string" ? { requestStatus: viewerResponse.status } : {}),
          ...(typeof viewerResponse?.errorCode === "string" ? { errorCode: viewerResponse.errorCode } : {}),
          ...(typeof viewerResponse?.runtimeGeneration === "number"
            ? { runtimeGeneration: viewerResponse.runtimeGeneration } : {}),
          ticketPresent: typeof viewerResponse?.ticket === "string",
        }, 128);
      }
      const responseBody = upstreamResponse.status === 204 || upstreamResponse.status === 304
        ? null : responseBytes;
      return new Response(responseBody, {
        status: upstreamResponse.status,
        ...(responseBody === null ? { statusText: upstreamResponse.statusText } : {}),
        headers: filteredResponseHeaders(upstreamResponse.headers),
      });
    },
  });

  return {
    port: server.port ?? (() => { throw new Error("native_command_gate_missing_port"); })(),
    async arm(requestId) {
      assertRequestId(requestId);
      const current = await readMarker(paths.armed);
      if (current !== undefined && current !== requestId) {
        throw new Error("native_command_gate_busy");
      }
      await rm(paths.delivered, { force: true });
      await rm(paths.released, { force: true });
      await writeMarker(paths.armed, requestId);
    },
    async waitUntilDelivered(requestId) {
      assertRequestId(requestId);
      if (!await waitForMarker(paths.delivered, requestId, CONTROL_TIMEOUT_MS)) {
        throw new Error("native_command_gate_delivery_timeout");
      }
    },
    async release(requestId) {
      assertRequestId(requestId);
      if (await readMarker(paths.delivered) !== requestId) {
        throw new Error("native_command_gate_not_delivered");
      }
      await writeMarker(paths.released, requestId);
    },
    async cleanup() {
      const activeId = await readMarker(paths.armed);
      if (activeId !== undefined) {
        await writeMarker(paths.released, activeId);
        const deadline = Date.now() + 2_000;
        while (Date.now() < deadline && await readMarker(paths.armed) === activeId) {
          await Bun.sleep(25);
        }
        await clearGate(paths, activeId);
      }
      await stateWriteTail;
      await Promise.all([
        rm(paths.sessions, { force: true }),
        rm(paths.authObservations, { force: true }),
        rm(paths.viewerObservations, { force: true }),
      ]);
    },
    async sessionCount() { return (await readEntries<string>(paths.sessions)).length; },
    async sessionAt(index) {
      assert(Number.isSafeInteger(index) && index >= 0, "Invalid private test session index");
      return (await readEntries<string>(paths.sessions))[index];
    },
    async authorizationObservations() { return readEntries<NativeAuthorizationObservation>(paths.authObservations); },
    async viewerSessionObservations() {
      return readEntries<NativeViewerSessionObservation>(paths.viewerObservations);
    },
    async stop(force) {
      await server.stop(force);
      await rm(stateDirectory, { recursive: true, force: true });
    },
  };
}

/** Uses only the run's pinned SSH control channel; no HTTP control route exists. */
export function sshNativeCommandGate(sshConfig: string, sshTarget: string): NativeCommandGateControl {
  type Action = "arm" | "wait" | "release" | "clear" | "scrub" | "session-count" |
    "session-get" | "auth-observations" | "viewer-observations";
  async function run(action: Action, argument = ""): Promise<string> {
    if (["arm", "wait", "release"].includes(action)) assertRequestId(argument);
    if (action === "session-get") assert(/^(0|[1-9][0-9]*)$/.test(argument), "Invalid private test session index");
    const process = Bun.spawn([
      "ssh", "-F", sshConfig, "-o", "BatchMode=yes", sshTarget,
      `bash ~/ci-fixture/native-login/native-command-gate-control.sh ${action}${argument ? " " + argument : ""}`,
    ], { stdout: "pipe", stderr: "ignore", timeout: CONTROL_TIMEOUT_MS + 5_000 });
    const [exitCode, output] = await Promise.all([
      process.exited,
      new Response(process.stdout).text(),
    ]);
    if (exitCode !== 0) throw new Error(`native_command_gate_ssh_${action}_failed`);
    return output.trim();
  }
  return {
    arm: async (requestId) => { await run("arm", requestId); },
    waitUntilDelivered: async (requestId) => { await run("wait", requestId); },
    release: async (requestId) => { await run("release", requestId); },
    cleanup: async () => { await run("scrub"); },
    sessionCount: async () => Number(await run("session-count")),
    async sessionAt(index) {
      assert(Number.isSafeInteger(index) && index >= 0, "Invalid private test session index");
      const result = await run("session-get", String(index));
      return result || undefined;
    },
    async authorizationObservations() {
      return JSON.parse(await run("auth-observations")) as NativeAuthorizationObservation[];
    },
    async viewerSessionObservations() {
      return JSON.parse(await run("viewer-observations")) as NativeViewerSessionObservation[];
    },
  };
}

function gatePaths(directory: string) {
  return {
    armed: join(directory, "armed"),
    delivered: join(directory, "delivered"),
    released: join(directory, "released"),
    sessions: join(directory, "sessions.json"),
    authObservations: join(directory, "authorization-observations.json"),
    viewerObservations: join(directory, "viewer-session-observations.json"),
  };
}

function assertRequestId(value: string): void {
  assert(/^[a-zA-Z0-9._-]{1,128}$/.test(value), "Invalid fixture command request ID");
}

async function writeMarker(path: string, value: string): Promise<void> {
  const temporary = `${path}.${crypto.randomUUID()}.tmp`;
  await writeFile(temporary, `${value}\n`, { mode: 0o600, flag: "wx" });
  await rename(temporary, path);
}

async function readMarker(path: string): Promise<string | undefined> {
  try {
    const value = (await readFile(path, "utf8")).trim();
    return /^[a-zA-Z0-9._-]{1,128}$/.test(value) ? value : undefined;
  } catch {
    return undefined;
  }
}

async function waitForMarker(path: string, expected: string, timeoutMs: number): Promise<boolean> {
  const deadline = Date.now() + timeoutMs;
  do {
    if (await readMarker(path) === expected) return true;
    await Bun.sleep(25);
  } while (Date.now() < deadline);
  return false;
}

async function clearGate(paths: ReturnType<typeof gatePaths>, requestId: string): Promise<void> {
  if (await readMarker(paths.armed) !== requestId) return;
  await rm(paths.armed, { force: true });
  await rm(paths.delivered, { force: true });
  await rm(paths.released, { force: true });
}

function decodeJson(bytes: ArrayBuffer): unknown {
  try { return JSON.parse(new TextDecoder().decode(bytes)); }
  catch { return undefined; }
}

function sanitizeViewerSessionRequest(bytes: ArrayBuffer): NativeViewerSessionObservation["request"] {
  const parsed = decodeJson(bytes);
  if (parsed === null || typeof parsed !== "object") return {};
  const value = parsed as Record<string, unknown>;
  return {
    ...(typeof value.requestId === "string" ? { requestId: value.requestId } : {}),
    ...(typeof value.spaceId === "string" ? { spaceId: value.spaceId } : {}),
    ...(typeof value.pageId === "string" ? { pageId: value.pageId } : {}),
    ...(typeof value.expectedEpoch === "number" ? { expectedEpoch: value.expectedEpoch } : {}),
    ...(typeof value.expectedRuntimeGeneration === "number"
      ? { expectedRuntimeGeneration: value.expectedRuntimeGeneration } : {}),
    ...(typeof value.method === "string" ? { method: value.method } : {}),
  };
}

function filteredResponseHeaders(source: Headers): Headers {
  const result = new Headers(source);
  for (const header of ["connection", "content-encoding", "content-length", "transfer-encoding", "upgrade"]) {
    result.delete(header);
  }
  return result;
}
