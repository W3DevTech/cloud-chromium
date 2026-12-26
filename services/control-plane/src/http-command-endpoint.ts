import {
  ContractErrorException,
  TransferIdempotencyConflictError,
  validateViewerGrant,
  type CommandEnvelope,
  type Receipt,
  type SurfaceReadyEvent,
  type ViewerGrant
} from "@cloud-chrome/contracts";
import {
  LocalCommandTransport,
  VIEWER_COMMAND_METHODS,
  type LocalCommandDispatchOptions
} from "./local-command-transport";
import type { ProductGateway } from "./auth/product-gateway";
import type { AuthorizationActor } from "./authorization";
import { DOCUMENT_JPEG_PROTOCOL } from "./viewer-frame-scope";
import { framePhaseTimingEnabled, recordFramePhaseEvent } from "./frame-phase-timing";
import { holdUntilBodyEnds, type WorkerActivity } from "./activity";

/**
 * HTTP adapter for the deterministic command transport.
 *
 * Authentication is intentionally supplied by the transport's fixed
 * principal; this adapter is a local process fixture, not a production auth
 * or cloud gateway.
 */
export class HttpCommandEndpoint {
  private readonly viewerTickets = new Map<string, PendingViewerTicket>();
  private streamGeneration = 0;

  constructor(private readonly transport: LocalCommandTransport) {}

  async handle(request: Request): Promise<Response> {
    const body = await parseCommand(request);
    if (body instanceof Response) {
      return body;
    }
    const receipt = await this.transport.send(body, {
      signal: request.signal
    } satisfies LocalCommandDispatchOptions);
    const sensitive = body.method === "page.file_upload" || body.method === "page.file_download" ||
      body.method === "page.viewer_file_upload" || body.method === "page.viewer_file_download" ||
      body.method === "browser.events.read" || body.method === "page.frame_snapshot";
    return jsonResponse(receipt, 200, sensitive ? { "cache-control": "no-store" } : undefined);
  }

  async handleViewerCommand(
    request: Request,
    resolveTransport?: (spaceId: string, pageId: string) => Promise<LocalCommandTransport>
  ): Promise<Response> {
    const body = await parseCommand(request);
    if (body instanceof Response) {
      return body;
    }
    if (!VIEWER_COMMAND_METHODS.has(body.method) || body.pageId === undefined) {
      return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 400);
    }
    try {
      const transport = resolveTransport === undefined ? this.transport : await resolveTransport(body.spaceId, body.pageId);
      const receipt = await transport.send(body, { signal: request.signal });
      return jsonResponse(receipt, 200, { "cache-control": "no-store" });
    } catch {
      return jsonResponse({ errorCode: "NOT_AUTHORIZED" }, 403);
    }
  }

  async handleScreenshot(request: Request): Promise<Response> {
    const body = await parseCommand(request);
    if (body instanceof Response) {
      return body;
    }
    if (body.method !== "page.screenshot") {
      return jsonResponse({
        requestId: body.requestId,
        status: "failed",
        errorCode: "INVALID_ARGUMENT",
        runtimeGeneration: body.expectedRuntimeGeneration
      } satisfies Receipt, 400);
    }

    const receipt = await this.transport.send(body, {
      signal: request.signal
    } satisfies LocalCommandDispatchOptions);
    if (receipt.status !== "applied") {
      return jsonResponse(receipt);
    }
    const artifact = this.transport.artifactFor(body.requestId, body.spaceId);
    if (artifact === undefined) {
      return jsonResponse({
        errorCode: "INVALID_ARGUMENT",
        message: "Screenshot artifacts require a real Chromium runtime"
      }, 501);
    }
    const artifactBody = new ArrayBuffer(artifact.data.byteLength);
    new Uint8Array(artifactBody).set(artifact.data);
    return new Response(artifactBody, {
      status: 200,
      headers: {
        "content-type": artifact.contentType,
        "content-disposition": `attachment; filename="${artifact.fileName}"`,
        "x-request-id": body.requestId
      }
    });
  }

  async handleStream(request: Request): Promise<Response> {
    const body = await parseCommand(request);
    if (body instanceof Response) {
      return body;
    }
    if (body.method !== "page.stream" || body.pageId === undefined) {
      return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 400);
    }
    const receipt = await this.transport.send(body, {
      signal: request.signal
    } satisfies LocalCommandDispatchOptions);
    if (receipt.status !== "applied") {
      return jsonResponse(receipt);
    }
    const authorization = this.transport.validateCurrentCommand(body);
    if (authorization.status !== "applied") {
      return jsonResponse(authorization);
    }
    const stream = await this.transport.openMjpegStream(
      body.spaceId,
      body.pageId,
      body.expectedRuntimeGeneration
    );
    if (stream === undefined) {
      return jsonResponse({
        errorCode: "INVALID_ARGUMENT",
        message: "Live streams require a real Chromium runtime"
      }, 501);
    }
    return new Response(leaseFencedStream(stream, body, this.transport), {
      status: 200,
      headers: {
        "content-type": "multipart/x-mixed-replace; boundary=cloud-chrome-frame",
        "cache-control": "no-store",
        "x-request-id": body.requestId
      }
    });
  }

  async handleViewerSession(
    request: Request,
    options: { socketPath: string; grantTtlMs: number; ticketTtlMs: number },
    resolveTransport?: (spaceId: string, pageId: string) => Promise<LocalCommandTransport>
  ): Promise<Response> {
    const body = await parseCommand(request);
    if (body instanceof Response) {
      return body;
    }
    if (body.method !== "page.stream" || body.pageId === undefined) {
      return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 400);
    }
    const requestedFrameProtocol = isRecord(body.params) ? body.params.frameProtocol : undefined;
    if (requestedFrameProtocol !== undefined && requestedFrameProtocol !== DOCUMENT_JPEG_PROTOCOL) {
      return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 400);
    }
    const tagged = requestedFrameProtocol === DOCUMENT_JPEG_PROTOCOL;
    let transport: LocalCommandTransport;
    try {
      transport = resolveTransport === undefined ? this.transport : await resolveTransport(body.spaceId, body.pageId);
    } catch {
      return jsonResponse({ errorCode: "NOT_AUTHORIZED" }, 403);
    }
    if (!transport.hasViewerFrameStream(tagged)) {
      return jsonResponse({
        errorCode: "INVALID_ARGUMENT",
        message: "WebSocket viewers require a generation-aware JPEG frame source"
      }, 501);
    }
    if (
      !Number.isInteger(options.grantTtlMs) ||
      options.grantTtlMs < 1_000 ||
      options.grantTtlMs > 15 * 60_000 ||
      !Number.isInteger(options.ticketTtlMs) ||
      options.ticketTtlMs < 1_000 ||
      options.ticketTtlMs > 60_000
    ) {
      return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 500);
    }

    this.pruneExpiredViewerTickets();
    if (this.viewerTickets.size >= 512) {
      return jsonResponse({ errorCode: "RUNTIME_UNAVAILABLE" }, 429);
    }

    const receipt = await transport.send(body, {
      signal: request.signal
    } satisfies LocalCommandDispatchOptions);
    const authority = receipt.status === "applied" ? transport.validateCurrentCommand(body) : receipt;
    if (authority.status !== "applied") {
      const conflict = authority.errorCode === "RUNTIME_REPLACED" || authority.errorCode === "LEASE_STALE";
      return jsonResponse(authority, conflict ? 409 : 200);
    }
    const runtimeGeneration = transport.runtimeGenerationFor(body.spaceId);
    if (runtimeGeneration === undefined || runtimeGeneration !== body.expectedRuntimeGeneration) {
      return jsonResponse({
        requestId: body.requestId,
        status: "failed",
        errorCode: "RUNTIME_REPLACED",
        runtimeGeneration: runtimeGeneration ?? 0
      } satisfies Receipt, 409);
    }

    const nowMs = transport.currentTimeMs();
    const grant: ViewerGrant = {
      viewerId: `viewer-${createOpaqueToken()}`,
      subjectId: transport.viewerSubjectId,
      spaceId: body.spaceId,
      pageId: body.pageId,
      runtimeGeneration,
      streamGeneration: ++this.streamGeneration,
      capabilities: ["observe", "view"],
      expiresAtMs: nowMs + options.grantTtlMs
    };
    const ticket = createOpaqueToken();
    const ticketExpiresAtMs = Math.min(
      grant.expiresAtMs,
      nowMs + options.ticketTtlMs
    );
    this.viewerTickets.set(ticket, {
      grant, ticketExpiresAtMs, transport,
      tagged,
      authority: resolveTransport === undefined ? undefined : body
    });
    return jsonResponse({
      grant,
      ticket,
      ticketExpiresAtMs,
      socketPath: options.socketPath,
      frameFormat: "image/jpeg",
      ...(tagged ? { frameProtocol: DOCUMENT_JPEG_PROTOCOL } : {}),
      binaryMessage: tagged ? "one document-tagged complete JPEG frame" : "one complete JPEG frame"
    }, 201, { "cache-control": "no-store" });
  }

  consumeViewerTicket(ticket: string): ViewerGrant | undefined {
    return this.consumeViewerStreamTicket(ticket)?.grant;
  }

  consumeViewerStreamTicket(ticket: string): PendingViewerTicket | undefined {
    const pending = this.viewerTickets.get(ticket);
    this.viewerTickets.delete(ticket);
    if (pending === undefined || pending.ticketExpiresAtMs <= this.transport.currentTimeMs()) {
      return undefined;
    }
    const validation = validateViewerGrant(pending.grant, {
      nowMs: this.transport.currentTimeMs(),
      requiredCapability: "view"
    });
    return validation.valid && this.isViewerGrantCurrent(pending.grant, pending)
      ? pending : undefined;
  }

  async openViewerFrameStream(
    grant: ViewerGrant,
    context?: PendingViewerTicket
  ): Promise<ReadableStream<Uint8Array> | undefined> {
    const transport = context?.transport ?? this.transport;
    if (!this.isViewerGrantCurrent(grant, context)) {
      return undefined;
    }
    return transport.openJpegFrameStream(
      grant.spaceId,
      grant.pageId,
      grant.runtimeGeneration,
      context?.tagged
    );
  }

  isViewerGrantCurrent(grant: ViewerGrant, context?: PendingViewerTicket): boolean {
    const transport = context?.transport ?? this.transport;
    const runtimeGeneration = transport.runtimeGenerationFor(grant.spaceId);
    if (runtimeGeneration === undefined) {
      return false;
    }
    if (context?.authority !== undefined && transport.isLeaseCurrent(context.authority).status !== "applied") {
      return false;
    }
    return validateViewerGrant(grant, {
      nowMs: transport.currentTimeMs(),
      requiredCapability: "view",
      runtimeGeneration
    }).valid;
  }

  viewerGrantRemainingMs(grant: ViewerGrant): number {
    return Math.max(0, grant.expiresAtMs - this.transport.currentTimeMs());
  }

  private pruneExpiredViewerTickets(): void {
    const nowMs = this.transport.currentTimeMs();
    for (const [ticket, pending] of this.viewerTickets) {
      if (
        pending.ticketExpiresAtMs <= nowMs ||
        pending.grant.expiresAtMs <= nowMs
      ) {
        this.viewerTickets.delete(ticket);
      }
    }
  }

  async handleRecordingStart(request: Request): Promise<Response> {
    const body = await parseCommand(request);
    if (body instanceof Response) {
      return body;
    }
    if (body.method !== "page.recording.start") {
      return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 400);
    }
    const receipt = await this.transport.send(body, {
      signal: request.signal
    } satisfies LocalCommandDispatchOptions);
    if (receipt.status !== "applied") {
      return jsonResponse(receipt);
    }
    const recording = this.transport.recordingFor(body.requestId, body.spaceId);
    if (recording === undefined) {
      return jsonResponse({
        errorCode: "INVALID_ARGUMENT",
        message: "Recordings require a real Chromium runtime"
      }, 501);
    }
    return jsonResponse({ ...receipt, recording });
  }

  async handleRecordingStop(request: Request): Promise<Response> {
    const body = await parseCommand(request);
    if (body instanceof Response) {
      return body;
    }
    if (body.method !== "page.recording.stop") {
      return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 400);
    }
    const receipt = await this.transport.send(body, {
      signal: request.signal
    } satisfies LocalCommandDispatchOptions);
    if (receipt.status !== "applied") {
      return jsonResponse(receipt);
    }
    const recording = this.transport.recordingFor(body.requestId, body.spaceId);
    if (recording === undefined) {
      return jsonResponse({
        errorCode: "INVALID_ARGUMENT",
        message: "Recording result is unavailable"
      }, 501);
    }
    return jsonResponse({ ...receipt, recording });
  }

  async handleArtifact(request: Request, artifactId: string): Promise<Response> {
    if (request.method !== "GET") {
      return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 405, {
        allow: "GET"
      });
    }
    const artifact = this.transport.artifactById(artifactId);
    if (artifact === undefined) {
      return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 404);
    }
    const artifactBody = new ArrayBuffer(artifact.data.byteLength);
    new Uint8Array(artifactBody).set(artifact.data);
    return new Response(artifactBody, {
      status: 200,
      headers: {
        "content-type": artifact.contentType,
        "content-disposition": `attachment; filename="${artifact.fileName}"`,
        "x-artifact-id": artifactId
      }
    });
  }
}

export interface BunCommandServerOptions {
  /** Records use so a launcher can stop an idle sandbox. */
  activity?: WorkerActivity;
  /** Optional fixed token for the bounded standalone fixture server. */
  authentication?: {
    token: string;
  };
  healthPath?: string;
  /**
   * Sent as `x-cloud-chrome-principal` on health checks, so the launcher can
   * tell which owner a worker runs under (see `principalProof`).
   */
  healthPrincipalProof?: string;
  hostname?: string;
  path?: string;
  port?: number;
  screenshotPath?: string;
  streamPath?: string;
  viewerSessionPath?: string;
  viewerSocketPath?: string;
  viewerGrantTtlMs?: number;
  viewerTicketTtlMs?: number;
  recordingStartPath?: string;
  recordingStopPath?: string;
  artifactPath?: string;
  skillPath?: string;
  skillDocument?: string;
  spaceControl?: {
    list(): unknown | Promise<unknown>;
    create(): unknown | Promise<unknown>;
    setRuntime(spaceId: string, action: "open" | "stop"): unknown | Promise<unknown>;
    onStateChanged?(): void | Promise<void>;
  };
  spacesPath?: string;
  productGateway?: ProductGateway;
  /** Serve over TLS. Only the paired mode listens off `127.0.0.1`, and only with this. */
  tls?: { key: string; cert: string };
  /**
   * Decides before anything is routed: a response ends the request, undefined
   * passes it on. `peerAddress` is the address the connection came from.
   */
  beforeRouting?: (request: Request, peerAddress: string | undefined) => Promise<Response | undefined>;
  /** Seconds without a byte allowed on `/product/*` and `/viewer/command`; Bun's default is 10. */
  longRequestTimeoutSeconds?: number;
  maxRequestBodyBytes?: number;
  /** Product sign-in pages and account API, served under one path prefix. */
  productAuthRoutes?: {
    readonly prefix: string;
    handle(request: Request): Promise<Response>;
  };
  transferControl?: {
    submit(input: unknown, resolveAuthority?: ProductTransferAuthority): Promise<unknown>;
    read(id: string, resolveAuthority?: ProductTransferAuthority): unknown | Promise<unknown>;
  };
}

type ProductTransferAuthority = (spaceId: string) => Promise<{
  actor: AuthorizationActor;
  assertSessionActive: () => void;
}>;

export interface CommandServerHandle {
  readonly url: URL;
  stop(): Promise<void>;
}

interface PendingViewerTicket {
  grant: ViewerGrant;
  ticketExpiresAtMs: number;
  transport: LocalCommandTransport;
  tagged: boolean;
  authority?: CommandEnvelope;
}

interface BunServer {
  url: URL;
  timeout(request: Request, seconds: number): void;
  requestIP(request: Request): { address: string } | null;
  upgrade?(
    request: Request,
    options: { data: BunViewerSocketData; headers?: HeadersInit }
  ): boolean;
  stop(force?: boolean): void | Promise<void>;
}

interface BunViewerSocketData {
  grant: ViewerGrant;
  releaseActivity?: () => void;
  context?: PendingViewerTicket;
  reader?: ReadableStreamDefaultReader<Uint8Array>;
  expirationTimer?: ReturnType<typeof setTimeout>;
  drainWaiter?: () => void;
  timingConnectionSequence?: number;
  timingConnectionId?: string;
  timingProbeSequence?: number;
  timingProbeNonce?: Uint8Array;
  timingProbeStartedAt?: number;
  timingProbeSendStatus?: number;
  timingProbeTimer?: ReturnType<typeof setTimeout>;
  timingProbeTimeout?: ReturnType<typeof setTimeout>;
  closed?: boolean;
}

interface BunViewerSocket {
  data: BunViewerSocketData;
  send(data: string | Uint8Array): number;
  ping(data?: string | Uint8Array): number;
  close(code?: number, reason?: string): void;
}

const VIEWER_PROTOCOL_PREFIX = "cloud-chrome.viewer.";
const NATIVE_VIEWER_ORIGIN = "chrome://cloud-chrome-remote";
const VIEWER_RTT_PROBE_INTERVAL_MS = 1_000;
const VIEWER_RTT_PROBE_TIMEOUT_MS = 5_000;
const VIEWER_RTT_NONCE_BYTES = 16;
export const HTTP_TRANSFER_ID_PATTERN = /^[A-Za-z0-9_-]{1,128}$/;
const NATIVE_VIEWER_CORS = {
  "access-control-allow-origin": NATIVE_VIEWER_ORIGIN,
  "cache-control": "no-store",
  vary: "Origin"
};

function nativeViewerResponse(response: Response, allow: boolean): Response {
  if (allow) {
    for (const [key, value] of Object.entries(NATIVE_VIEWER_CORS)) {
      response.headers.set(key, value);
    }
  }
  return response;
}

function nativeViewerPreflight(request: Request, method: "GET" | "POST"): Response {
  if (request.headers.get("access-control-request-method") !== method) {
    return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 405, { allow: method });
  }
  return new Response(null, {
    status: 204,
    headers: {
      ...NATIVE_VIEWER_CORS,
      "access-control-allow-methods": method,
      "access-control-allow-headers": "authorization, content-type"
    }
  });
}

function parseViewerProtocol(
  header: string | null
): { protocol: string; ticket: string } | undefined {
  const protocols = header?.split(",").map((protocol) => protocol.trim()) ?? [];
  if (protocols.length !== 1 || !protocols[0]?.startsWith(VIEWER_PROTOCOL_PREFIX)) {
    return undefined;
  }
  const protocol = protocols[0];
  const ticket = protocol.slice(VIEWER_PROTOCOL_PREFIX.length);
  if (!/^[A-Za-z0-9_-]{40,}$/.test(ticket)) {
    return undefined;
  }
  return { protocol, ticket };
}

function createOpaqueToken(): string {
  const bytes = globalThis.crypto.getRandomValues(new Uint8Array(32));
  let binary = "";
  for (const byte of bytes) {
    binary += String.fromCharCode(byte);
  }
  return btoa(binary).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/g, "");
}

function createViewerTimingConnectionId(): string {
  const bytes = crypto.getRandomValues(new Uint8Array(8));
  return Array.from(bytes, (byte) => byte.toString(16).padStart(2, "0")).join("");
}

export async function sendViewerMessage(
  socket: BunViewerSocket,
  message: string | Uint8Array,
  isCurrent: () => boolean
): Promise<boolean> {
  if (socket.data.closed || !isCurrent()) {
    return false;
  }
  const result = socket.send(message);
  if (result === 0) {
    return false;
  }
  if (result !== -1) {
    return true;
  }
  while (!socket.data.closed && isCurrent()) {
    const drained = await new Promise<boolean>((resolve) => {
      let timeout: ReturnType<typeof setTimeout>;
      const finish = (wasDrained: boolean): void => {
        clearTimeout(timeout);
        if (socket.data.drainWaiter === onDrain) {
          socket.data.drainWaiter = undefined;
        }
        resolve(wasDrained);
      };
      const onDrain = (): void => finish(true);
      socket.data.drainWaiter = onDrain;
      timeout = setTimeout(() => finish(false), 100);
    });
    if (drained) {
      return !socket.data.closed && isCurrent();
    }
  }
  return false;
}

function viewerFrameRevision(frame: Uint8Array): { documentGeneration: number; surfaceRevision: number } | undefined {
  if (frame.byteLength < 12) return undefined;
  const header = new DataView(frame.buffer, frame.byteOffset, 12);
  if (header.getUint32(0) !== 0x43434631) return undefined;
  return { documentGeneration: header.getUint32(4), surfaceRevision: header.getUint32(8) };
}

async function readFrameOrPoll(
  pendingRead: ReturnType<ReadableStreamDefaultReader<Uint8Array>["read"]>
) {
  let timer: ReturnType<typeof setTimeout> | undefined;
  try {
    return await Promise.race([
      pendingRead,
      new Promise<undefined>((resolve) => {
        timer = setTimeout(() => resolve(undefined), 250);
      })
    ]);
  } finally {
    if (timer !== undefined) {
      clearTimeout(timer);
    }
  }
}

interface BunRuntime {
  serve(options: {
    fetch(
      request: Request,
      server: BunServer
    ): Response | Promise<Response | undefined | void> | undefined | void;
    websocket: {
      data: BunViewerSocketData;
      maxPayloadLength?: number;
      open(socket: BunViewerSocket): void;
      message(socket: BunViewerSocket, message: unknown): void;
      close(socket: BunViewerSocket, code: number, reason: string): void;
      drain(socket: BunViewerSocket): void;
      pong(socket: BunViewerSocket, data: Uint8Array): void;
    };
    hostname?: string;
    port?: number;
    tls?: { key: string; cert: string };
    maxRequestBodySize?: number;
    development?: boolean;
  }): BunServer;
}

/** Starts a real local Bun HTTP listener around the endpoint. */
export class BunCommandServer {
  private server: BunServer | undefined;
  private readonly viewerSockets = new Set<BunViewerSocket>();
  private viewerSocketReservations = 0;
  private viewerSocketSequence = 0;

  constructor(
    private readonly endpoint: HttpCommandEndpoint,
    private readonly options: BunCommandServerOptions = {}
  ) {}

  start(): CommandServerHandle {
    if (this.server !== undefined) {
      throw new Error("command_server_already_started");
    }
    const bun = getBun();
    const path = normalizePath(this.options.path ?? "/commands");
    const healthPath = normalizePath(this.options.healthPath ?? "/healthz");
    const screenshotPath = normalizePath(this.options.screenshotPath ?? "/screenshot");
    const streamPath = normalizePath(this.options.streamPath ?? "/stream");
    const viewerSessionPath = normalizePath(
      this.options.viewerSessionPath ?? "/viewer/session"
    );
    const viewerSocketPath = normalizePath(this.options.viewerSocketPath ?? "/viewer/ws");
    const viewerCommandPath = "/viewer/command";
    const recordingStartPath = normalizePath(
      this.options.recordingStartPath ?? "/recording/start"
    );
    const recordingStopPath = normalizePath(
      this.options.recordingStopPath ?? "/recording/stop"
    );
    const artifactPath = normalizePath(this.options.artifactPath ?? "/artifacts");
    const spacesPath = this.options.spaceControl === undefined
      ? undefined
      : normalizePath(this.options.spacesPath ?? "/spaces");
    const skillPath = this.options.skillDocument === undefined
      ? undefined
      : normalizePath(this.options.skillPath ?? "/SKILL.md");
    const transferPath = this.options.transferControl === undefined ? undefined : "/transfers";
    const exactPaths = [
      path,
      healthPath,
      screenshotPath,
      streamPath,
      viewerSessionPath,
      viewerSocketPath,
      viewerCommandPath,
      recordingStartPath,
      recordingStopPath,
      artifactPath,
      ...(transferPath === undefined ? [] : [transferPath]),
      ...(spacesPath === undefined ? [] : [spacesPath]),
      ...(skillPath === undefined ? [] : [skillPath])
    ];
    const productRoutes = this.options.productGateway?.routes;
    if (productRoutes !== undefined) {
      exactPaths.push(...productRoutes.keys());
    }
    if (new Set(exactPaths).size !== exactPaths.length) {
      throw new Error("command_server_paths_conflict");
    }
    const authPrefix = this.options.productAuthRoutes === undefined
      ? undefined : normalizePath(this.options.productAuthRoutes.prefix);
    if (authPrefix !== undefined && (this.options.productGateway === undefined ||
      exactPaths.some((entry) => entry === authPrefix || entry.startsWith(authPrefix + "/")))) {
      throw new Error("command_server_paths_conflict");
    }
    if (transferPath !== undefined && exactPaths.some((entry) => entry.startsWith(transferPath + "/"))) {
      throw new Error("command_server_paths_conflict");
    }
    const token = this.options.authentication?.token;
    if (token !== undefined && token.trim().length === 0) {
      throw new Error("command_server_authentication_token_invalid");
    }
    const route = this.touchingActivity(healthPath, async (request, websocketServer) => {
        const requestPath = new URL(request.url).pathname;
        if (authPrefix !== undefined &&
          (requestPath === authPrefix || requestPath.startsWith(authPrefix + "/"))) {
          try {
            return await this.options.productAuthRoutes!.handle(request);
          } catch {
            return jsonResponse({ errorCode: "RUNTIME_UNAVAILABLE" }, 503);
          }
        }
        const nativeOrigin = request.headers.get("origin") === NATIVE_VIEWER_ORIGIN;
        const productMethod = productRoutes?.get(requestPath);
        if (productMethod !== undefined) {
          const nativeSpaces = nativeOrigin && requestPath === "/product/spaces";
          if (nativeSpaces && request.method === "OPTIONS") {
            return nativeViewerPreflight(request, "GET");
          }
          if (request.method !== productMethod) {
            return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 405, { allow: productMethod });
          }
          if (this.options.longRequestTimeoutSeconds !== undefined) {
            // Opening a slow page or starting a browser outlasts Bun's default.
            websocketServer.timeout(request, this.options.longRequestTimeoutSeconds);
          }
          const body = requestPath === "/product/commands" || requestPath === "/product/worker-command"
            ? await parseCommand(request)
            : productMethod === "POST" && requestPath !== "/product/logout"
              ? await parseTransferBody(request) : undefined;
          const response = body instanceof Response ? body : await this.options.productGateway!.handle(requestPath, request, body);
          return nativeViewerResponse(response, nativeSpaces);
        }
        if (requestPath === healthPath) {
          if (request.method !== "GET") {
            return jsonResponse({
              errorCode: "INVALID_ARGUMENT",
              message: "Health endpoint only accepts GET"
            }, 405, { allow: "GET" });
          }
          return jsonResponse({ status: "ok" }, 200,
            this.options.healthPrincipalProof === undefined
              ? {} : { "x-cloud-chrome-principal": this.options.healthPrincipalProof });
        }
        const artifactId = requestPath.startsWith(artifactPath + "/")
          ? requestPath.slice(artifactPath.length + 1)
          : undefined;
        const spaceRuntimeMatch = spacesPath === undefined
          ? undefined
          : new RegExp("^" + escapeRegExp(spacesPath) + "/([^/]+)/runtime$")
            .exec(requestPath);
        const transferId = transferPath !== undefined && requestPath.startsWith(transferPath + "/")
          ? requestPath.slice(transferPath.length + 1)
          : undefined;
        const knownPath = requestPath === path ||
          requestPath === screenshotPath ||
          requestPath === streamPath ||
          requestPath === viewerSessionPath ||
          (token !== undefined && requestPath === viewerCommandPath) ||
          requestPath === viewerSocketPath ||
          requestPath === recordingStartPath ||
          requestPath === recordingStopPath ||
          requestPath === transferPath ||
          transferId !== undefined ||
          (skillPath !== undefined && requestPath === skillPath) ||
          (spacesPath !== undefined && requestPath === spacesPath) ||
          spaceRuntimeMatch !== null && spaceRuntimeMatch !== undefined ||
          artifactId !== undefined;
        if (!knownPath) {
          return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 404);
        }
        if (skillPath !== undefined && requestPath === skillPath) {
          if (request.method !== "GET") {
            return jsonResponse({
              errorCode: "INVALID_ARGUMENT",
              message: "Skill document only accepts GET"
            }, 405, { allow: "GET" });
          }
          return new Response(this.options.skillDocument, {
            status: 200,
            headers: {
              "cache-control": "no-store",
              "content-type": "text/markdown; charset=utf-8",
              "x-content-type-options": "nosniff"
            }
          });
        }
        const isViewerSocket = requestPath === viewerSocketPath;
        const presentedBearer = request.headers.get("authorization");
        const isTransfer = transferPath !== undefined && (requestPath === transferPath || transferId !== undefined);
        const productTransfer = isTransfer && this.options.productGateway !== undefined &&
          presentedBearer?.startsWith("Bearer ") && presentedBearer !== `Bearer ${token}`
          ? (spaceId: string) => this.options.productGateway!.transferAuthority(request, spaceId)
          : undefined;
        const nativeTransfer = isTransfer && nativeOrigin && this.options.productGateway !== undefined;
        const productViewer = this.options.productGateway !== undefined &&
          (requestPath === viewerSessionPath || requestPath === viewerCommandPath) &&
          presentedBearer?.startsWith("Bearer ") &&
          presentedBearer !== `Bearer ${token}`
          ? (spaceId: string, pageId: string) => this.options.productGateway!.viewerTransport(request, spaceId, pageId)
          : undefined;
        const isNativeViewerSession = token !== undefined &&
          (requestPath === viewerSessionPath || requestPath === viewerCommandPath) &&
          nativeOrigin;
        if ((isNativeViewerSession || nativeTransfer) && request.method === "OPTIONS") {
          return nativeViewerPreflight(request, transferId === undefined ? "POST" : "GET");
        }
        if (
          token !== undefined &&
          !isViewerSocket &&
          productViewer === undefined &&
          productTransfer === undefined &&
          presentedBearer !== `Bearer ${token}`
        ) {
          return jsonResponse({
            errorCode: "NOT_AUTHORIZED",
            message: "A valid Bearer token is required"
          }, 401, {
            "www-authenticate": "Bearer",
            ...(isNativeViewerSession || nativeTransfer ? NATIVE_VIEWER_CORS : {})
          });
        }
        if (transferPath !== undefined && requestPath === transferPath) {
          if (request.method !== "POST") {
            return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 405, { allow: "POST" });
          }
          const body = await parseTransferBody(request);
          if (body instanceof Response) {
            return nativeViewerResponse(body, nativeTransfer);
          }
          // Waiting for destination navigation can outlive Bun's default timeout.
          websocketServer.timeout(request, 0);
          return nativeViewerResponse(await runTransferControl(() =>
            this.options.transferControl!.submit(body, productTransfer)), nativeTransfer);
        }
        if (transferId !== undefined) {
          if (request.method !== "GET") {
            return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 405, { allow: "GET" });
          }
          let id: string;
          try {
            id = decodeURIComponent(transferId);
          } catch {
            return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 400);
          }
          if (!HTTP_TRANSFER_ID_PATTERN.test(id)) {
            return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 400);
          }
          return nativeViewerResponse(await runTransferControl(() =>
            this.options.transferControl!.read(id, productTransfer)), nativeTransfer);
        }
        if (spacesPath !== undefined && requestPath === spacesPath) {
          if (request.method === "GET") {
            return runSpaceControl(() => this.options.spaceControl!.list());
          }
          if (request.method === "POST") {
            return runSpaceControl(async () => {
              const created = await this.options.spaceControl!.create();
              await this.options.spaceControl!.onStateChanged?.();
              return created;
            }, 201);
          }
          return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 405, {
            allow: "GET, POST"
          });
        }
        if (spaceRuntimeMatch !== null && spaceRuntimeMatch !== undefined) {
          if (request.method !== "POST") {
            return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 405, {
              allow: "POST"
            });
          }
          let body: unknown;
          try {
            body = await request.json();
          } catch {
            return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 400);
          }
          const action = isRecord(body) ? body.action : undefined;
          if (action !== "open" && action !== "stop") {
            return jsonResponse({
              errorCode: "INVALID_ARGUMENT",
              message: "action must be open or stop"
            }, 400);
          }
          let spaceId: string;
          try {
            spaceId = decodeURIComponent(spaceRuntimeMatch[1]!);
          } catch {
            return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 400);
          }
          return runSpaceControl(async () => {
            const result = await this.options.spaceControl!.setRuntime(spaceId, action);
            await this.options.spaceControl!.onStateChanged?.();
            return result;
          });
        }
        if (requestPath === screenshotPath) {
          return this.endpoint.handleScreenshot(request);
        }
        if (requestPath === streamPath) {
          websocketServer.timeout(request, 0);
          const response = await this.endpoint.handleStream(request);
          return this.options.activity === undefined || !response.ok
            ? response : holdUntilBodyEnds(response, this.options.activity.hold());
        }
        if (requestPath === viewerSessionPath) {
          const response = await this.endpoint.handleViewerSession(request, {
            socketPath: viewerSocketPath,
            grantTtlMs: this.options.viewerGrantTtlMs ?? 5 * 60_000,
            ticketTtlMs: this.options.viewerTicketTtlMs ?? 30_000
          }, productViewer);
          return nativeViewerResponse(response, isNativeViewerSession);
        }
        if (requestPath === viewerCommandPath) {
          const origin = request.headers.get("origin");
          if (origin !== null && !isNativeViewerSession) {
            return jsonResponse({ errorCode: "NOT_AUTHORIZED" }, 403);
          }
          // A viewer_state long poll outlasts Bun's default idle timeout.
          websocketServer.timeout(request, this.options.longRequestTimeoutSeconds ?? 30);
          const response = await this.endpoint.handleViewerCommand(request, productViewer);
          return nativeViewerResponse(response, isNativeViewerSession);
        }
        if (isViewerSocket) {
          if (request.method !== "GET") {
            return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 405, { allow: "GET" });
          }
          if (this.viewerSockets.size + this.viewerSocketReservations >= 64) {
            return jsonResponse({ errorCode: "RUNTIME_UNAVAILABLE" }, 429);
          }
          const parsedTicket = parseViewerProtocol(
            request.headers.get("sec-websocket-protocol")
          );
          if (parsedTicket === undefined) {
            return jsonResponse({
              errorCode: "NOT_AUTHORIZED",
              message: "A valid, unused viewer ticket is required"
            }, 401);
          }
          const context = this.endpoint.consumeViewerStreamTicket(parsedTicket.ticket);
          if (context === undefined) {
            return jsonResponse({
              errorCode: "NOT_AUTHORIZED",
              message: "A valid, unused viewer ticket is required"
            }, 401);
          }
          if (websocketServer.upgrade === undefined) {
            return jsonResponse({ errorCode: "RUNTIME_UNAVAILABLE" }, 501);
          }
          this.viewerSocketReservations += 1;
          const upgraded = websocketServer.upgrade(request, {
            data: { grant: context.grant, context },
            headers: { "sec-websocket-protocol": parsedTicket.protocol }
          });
          if (!upgraded) {
            this.viewerSocketReservations -= 1;
          }
          return upgraded
            ? undefined
            : jsonResponse({ errorCode: "RUNTIME_UNAVAILABLE" }, 400);
        }
        if (requestPath === recordingStartPath) {
          return this.endpoint.handleRecordingStart(request);
        }
        if (requestPath === recordingStopPath) {
          return this.endpoint.handleRecordingStop(request);
        }
        if (artifactId !== undefined) {
          return this.endpoint.handleArtifact(request, artifactId);
        }
        return this.endpoint.handle(request);
      });
    const beforeRouting = this.options.beforeRouting;
    this.server = bun.serve({
      hostname: this.options.hostname,
      port: this.options.port ?? 0,
      ...(this.options.tls === undefined ? {} : { tls: this.options.tls, development: false }),
      ...(this.options.maxRequestBodyBytes === undefined
        ? {} : { maxRequestBodySize: this.options.maxRequestBodyBytes }),
      fetch: beforeRouting === undefined ? route : async (request: Request, server: BunServer) => {
        try {
          return await beforeRouting(request, server.requestIP(request)?.address) ??
            await route(request, server);
        } catch {
          // Off the loopback address, nothing about a failure is sent back.
          return jsonResponse({ errorCode: "RUNTIME_UNAVAILABLE" }, 503);
        }
      },
      websocket: {
        data: {} as BunViewerSocketData,
        maxPayloadLength: 1_024,
        open: (socket) => {
          this.viewerSocketReservations = Math.max(0, this.viewerSocketReservations - 1);
          this.viewerSockets.add(socket);
          socket.data.releaseActivity = this.options.activity?.hold();
          socket.data.timingConnectionSequence = ++this.viewerSocketSequence;
          socket.data.timingConnectionId = createViewerTimingConnectionId();
          socket.data.expirationTimer = setTimeout(() => {
            this.closeViewerSocket(socket, 4001, "viewer_grant_expired");
          }, this.endpoint.viewerGrantRemainingMs(socket.data.grant));
          void this.startViewerSocket(socket);
        },
        message: (socket) => {
          this.closeViewerSocket(socket, 1008, "viewer_is_observe_only");
        },
        close: (socket) => {
          this.disposeViewerSocket(socket);
        },
        drain: (socket) => {
          const wake = socket.data.drainWaiter;
          socket.data.drainWaiter = undefined;
          wake?.();
        },
        pong: (socket, data) => {
          this.handleViewerRttPong(socket, data);
        }
      }
    });

    const server = this.server;
    return {
      url: new URL(path, server.url),
      stop: async () => {
        if (this.server === server) {
          this.server = undefined;
          this.closeViewerSockets();
          await server.stop(true);
        }
      }
    };
  }

  async stop(): Promise<void> {
    const server = this.server;
    this.server = undefined;
    if (server !== undefined) {
      this.closeViewerSockets();
      await server.stop(true);
    }
  }

  /**
   * Requests count as use of the worker, except refused ones: strangers, and a
   * browser that keeps polling after its session ended, must not keep it running.
   */
  private touchingActivity(
    healthPath: string,
    handle: (request: Request, server: BunServer) => Promise<Response | undefined>
  ): (request: Request, server: BunServer) => Promise<Response | undefined> {
    return async (request, server) => {
      const response = await handle(request, server);
      if (new URL(request.url).pathname !== healthPath &&
          (response === undefined || ![401, 403, 404].includes(response.status))) {
        this.options.activity?.touch();
      }
      return response;
    };
  }

  private async startViewerSocket(socket: BunViewerSocket): Promise<void> {
    const { grant, context } = socket.data;
    const current = () => this.endpoint.isViewerGrantCurrent(grant, context);
    const stream = await this.endpoint.openViewerFrameStream(grant, context).catch(() => undefined);
    if (socket.data.closed) {
      await stream?.cancel().catch(() => undefined);
      return;
    }
    if (stream === undefined) {
      this.closeViewerSocket(socket, 1012, "viewer_runtime_replaced");
      return;
    }
    const surfaceId =
      `${grant.spaceId}/${grant.pageId}/${grant.runtimeGeneration}/${grant.streamGeneration}`;
    const readyEvent: SurfaceReadyEvent = {
      type: "surface_ready",
      surfaceId,
      runtimeGeneration: grant.runtimeGeneration,
      streamGeneration: grant.streamGeneration,
      descriptor: {
        surfaceId,
        spaceId: grant.spaceId,
        pageId: grant.pageId,
        runtimeGeneration: grant.runtimeGeneration,
        streamGeneration: grant.streamGeneration,
        codec: "jpeg",
        capabilities: grant.capabilities
      }
    };
    if (!await sendViewerMessage(socket, JSON.stringify(readyEvent), current)) {
      const stillCurrent = current();
      this.closeViewerSocket(socket, stillCurrent ? 1001 : 1012,
        stillCurrent ? "viewer_disconnected" : "runtime_replaced_or_grant_expired");
      await stream.cancel().catch(() => undefined);
      return;
    }

    this.scheduleViewerRttProbe(socket, current);

    const reader = stream.getReader();
    socket.data.reader = reader;
    try {
      let pendingRead = reader.read();
      while (!socket.data.closed && current()) {
        const frame = await readFrameOrPoll(pendingRead);
        if (frame === undefined) {
          continue;
        }
        if (frame.done || !current()) {
          break;
        }
        const phaseTiming = framePhaseTimingEnabled();
        const revision = phaseTiming ? viewerFrameRevision(frame.value) : undefined;
        const sendStartedAt = phaseTiming ? performance.now() : 0;
        const sendStartedAtEpochMs = phaseTiming ? Date.now() : 0;
        if (!await sendViewerMessage(socket, frame.value, current)) {
          if (!current()) {
            this.closeViewerSocket(socket, 1012, "runtime_replaced_or_grant_expired");
            return;
          }
          break;
        }
        if (revision !== undefined) {
          recordFramePhaseEvent({
            phase: "server-websocket-send-accepted",
            ...revision,
            sendStartedAtEpochMs,
            sendAcceptedAtEpochMs: Date.now(),
            sendWaitMs: Number((performance.now() - sendStartedAt).toFixed(3)),
            packetBytes: frame.value.byteLength,
          });
        }
        pendingRead = reader.read();
      }
      if (!socket.data.closed) {
        const endedEvent = {
          type: "runtime_ended",
          surfaceId: readyEvent.surfaceId,
          runtimeGeneration: grant.runtimeGeneration,
          streamGeneration: grant.streamGeneration,
          reason: current()
            ? "frame_source_closed"
            : "runtime_replaced_or_grant_expired"
        };
        // The end marker is best-effort. Do not let a full socket buffer delay
        // closing a stream whose frame source or authority has ended.
        socket.send(JSON.stringify(endedEvent));
        this.closeViewerSocket(socket, 1012, endedEvent.reason);
      }
    } catch {
      if (!socket.data.closed) {
        this.closeViewerSocket(socket, 1011, "viewer_stream_failed");
      }
    } finally {
      await reader.cancel().catch(() => undefined);
      if (socket.data.reader === reader) {
        socket.data.reader = undefined;
      }
    }
  }

  private closeViewerSocket(socket: BunViewerSocket, code: number, reason: string): void {
    if (socket.data.closed) {
      return;
    }
    this.disposeViewerSocket(socket);
    socket.close(code, reason);
  }

  private disposeViewerSocket(socket: BunViewerSocket): void {
    if (socket.data.closed) {
      return;
    }
    socket.data.closed = true;
    this.viewerSockets.delete(socket);
    socket.data.releaseActivity?.();
    if (socket.data.expirationTimer !== undefined) {
      clearTimeout(socket.data.expirationTimer);
      socket.data.expirationTimer = undefined;
    }
    if (socket.data.timingProbeTimer !== undefined) {
      clearTimeout(socket.data.timingProbeTimer);
      socket.data.timingProbeTimer = undefined;
    }
    if (socket.data.timingProbeTimeout !== undefined) {
      clearTimeout(socket.data.timingProbeTimeout);
      socket.data.timingProbeTimeout = undefined;
    }
    socket.data.timingProbeNonce = undefined;
    socket.data.timingProbeStartedAt = undefined;
    const wake = socket.data.drainWaiter;
    socket.data.drainWaiter = undefined;
    wake?.();
    void socket.data.reader?.cancel().catch(() => undefined);
  }

  private closeViewerSockets(): void {
    for (const socket of this.viewerSockets) {
      this.closeViewerSocket(socket, 1001, "server_stopping");
    }
  }

  private scheduleViewerRttProbe(socket: BunViewerSocket, isCurrent: () => boolean): void {
    if (!framePhaseTimingEnabled() || socket.data.closed ||
        socket.data.timingProbeTimer !== undefined || socket.data.timingProbeNonce !== undefined) {
      return;
    }
    socket.data.timingProbeTimer = setTimeout(() => {
      socket.data.timingProbeTimer = undefined;
      if (socket.data.closed) return;
      if (!isCurrent()) {
        this.closeViewerSocket(socket, 1012, "runtime_replaced_or_grant_expired");
        return;
      }

      const nonce = crypto.getRandomValues(new Uint8Array(VIEWER_RTT_NONCE_BYTES));
      const probeSequence = (socket.data.timingProbeSequence ?? 0) + 1;
      socket.data.timingProbeSequence = probeSequence;
      socket.data.timingProbeNonce = nonce;
      socket.data.timingProbeStartedAt = performance.now();
      let sendStatus: number;
      try {
        sendStatus = socket.ping(nonce);
      } catch {
        this.finishViewerRttProbe(socket, "send_error");
        this.scheduleViewerRttProbe(socket, isCurrent);
        return;
      }
      if (sendStatus === 0) {
        this.finishViewerRttProbe(socket, "dropped");
        this.scheduleViewerRttProbe(socket, isCurrent);
        return;
      }
      socket.data.timingProbeTimeout = setTimeout(() => {
        if (socket.data.timingProbeNonce !== nonce) return;
        this.finishViewerRttProbe(socket, "timeout");
        this.scheduleViewerRttProbe(socket, isCurrent);
      }, VIEWER_RTT_PROBE_TIMEOUT_MS);
      socket.data.timingProbeSendStatus = sendStatus;
    }, VIEWER_RTT_PROBE_INTERVAL_MS);
  }

  private handleViewerRttPong(socket: BunViewerSocket, data: Uint8Array): void {
    const expected = socket.data.timingProbeNonce;
    const startedAt = socket.data.timingProbeStartedAt;
    if (socket.data.closed || expected === undefined || startedAt === undefined ||
        data.byteLength !== expected.byteLength) {
      return;
    }
    for (let index = 0; index < expected.byteLength; index++) {
      if (data[index] !== expected[index]) return;
    }

    const context = socket.data.context;
    if (!this.endpoint.isViewerGrantCurrent(socket.data.grant, context)) {
      this.closeViewerSocket(socket, 1012, "runtime_replaced_or_grant_expired");
      return;
    }
    const elapsedMs = performance.now() - startedAt;
    const probeSequence = socket.data.timingProbeSequence ?? 0;
    const sendStatus = socket.data.timingProbeSendStatus ?? 0;
    this.finishViewerRttProbe(socket, "pong");
    recordFramePhaseEvent({
      phase: "viewer-websocket-control-rtt",
      outcome: "pong",
      connectionId: socket.data.timingConnectionId ?? "unknown",
      connectionSequence: socket.data.timingConnectionSequence ?? 0,
      probeSequence,
      applicationRttMs: Number(elapsedMs.toFixed(3)),
      pingSendState: sendStatus === -1 ? "queued-under-backpressure" : "direct",
      pingPayloadBytes: VIEWER_RTT_NONCE_BYTES,
    });
    this.scheduleViewerRttProbe(socket, () =>
      this.endpoint.isViewerGrantCurrent(socket.data.grant, socket.data.context));
  }

  private finishViewerRttProbe(socket: BunViewerSocket, outcome: string): void {
    if (socket.data.timingProbeTimeout !== undefined) {
      clearTimeout(socket.data.timingProbeTimeout);
      socket.data.timingProbeTimeout = undefined;
    }
    if (socket.data.timingProbeNonce !== undefined && outcome !== "pong") {
      recordFramePhaseEvent({
        phase: "viewer-websocket-control-rtt",
        outcome,
        connectionId: socket.data.timingConnectionId ?? "unknown",
        connectionSequence: socket.data.timingConnectionSequence ?? 0,
        probeSequence: socket.data.timingProbeSequence ?? 0,
        pingPayloadBytes: VIEWER_RTT_NONCE_BYTES,
      });
    }
    socket.data.timingProbeNonce = undefined;
    socket.data.timingProbeStartedAt = undefined;
    socket.data.timingProbeSendStatus = undefined;
  }
}

function isCommandCandidate(value: unknown): value is CommandEnvelope {
  if (typeof value !== "object" || value === null || Array.isArray(value)) {
    return false;
  }
  const candidate = value as {
    requestId?: unknown;
    expectedRuntimeGeneration?: unknown;
  };
  return (
    typeof candidate.requestId === "string" &&
    candidate.requestId.trim().length > 0 &&
    Number.isInteger(candidate.expectedRuntimeGeneration) &&
    (candidate.expectedRuntimeGeneration as number) >= 0
  );
}

function isRecord(value: unknown): value is Record<string, unknown> {
  return typeof value === "object" && value !== null && !Array.isArray(value);
}

function escapeRegExp(value: string): string {
  return value.replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
}

async function runSpaceControl(
  operation: () => unknown | Promise<unknown>,
  successStatus = 200
): Promise<Response> {
  try {
    return jsonResponse(await operation(), successStatus);
  } catch (error) {
    if (error instanceof ContractErrorException) {
      const status = error.code === "NOT_AUTHORIZED"
        ? 404
        : error.code === "INVALID_ARGUMENT"
          ? 400
          : 409;
      return jsonResponse({ errorCode: error.code, message: error.message }, status);
    }
    console.error("standalone_space_runtime_operation_failed", error);
    return jsonResponse({
      errorCode: "RUNTIME_UNAVAILABLE",
      message: "The Space runtime could not be started or stopped"
    }, 502);
  }
}

async function parseTransferBody(request: Request): Promise<unknown> {
  if (request.headers.get("content-type")?.split(";")[0]?.trim().toLowerCase() !== "application/json") {
    return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 415);
  }
  return readBoundedJson(request, 16_384);
}

async function readBoundedJson(request: Request, limit: number): Promise<unknown> {
  const reader = request.body?.getReader();
  if (reader === undefined) {
    return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 400);
  }
  const decoder = new TextDecoder("utf-8", { fatal: true });
  let size = 0;
  let text = "";
  try {
    for (;;) {
      const chunk = await reader.read();
      if (chunk.done) {
        break;
      }
      size += chunk.value.byteLength;
      if (size > limit) {
        void reader.cancel().catch(() => undefined);
        return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 413);
      }
      text += decoder.decode(chunk.value, { stream: true });
    }
    return JSON.parse(text + decoder.decode()) as unknown;
  } catch {
    return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 400);
  } finally {
    reader.releaseLock();
  }
}

async function runTransferControl(operation: () => unknown | Promise<unknown>): Promise<Response> {
  const headers = { "cache-control": "no-store" };
  try {
    const result = await operation();
    return result === undefined
      ? jsonResponse({ errorCode: "NOT_AUTHORIZED" }, 404, headers)
      : jsonResponse(result, 200, headers);
  } catch (error) {
    if (error instanceof TransferIdempotencyConflictError) {
      return jsonResponse({ errorCode: error.code }, 409, headers);
    }
    if (error instanceof ContractErrorException) {
      const status = error.code === "NOT_AUTHORIZED" ? 404
        : error.code === "INVALID_ARGUMENT" ? 400 : 409;
      return jsonResponse({ errorCode: error.code, message: error.message }, status, headers);
    }
    return jsonResponse({ errorCode: "OUTCOME_UNKNOWN", message: "Retry with the same transfer ID" }, 502, headers);
  }
}

async function parseCommand(request: Request): Promise<CommandEnvelope | Response> {
  if (request.method !== "POST") {
    return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 405, {
      allow: "POST"
    });
  }

  const contentType = request.headers.get("content-type") ?? "";
  if (!contentType.toLowerCase().includes("application/json")) {
    return jsonResponse({ errorCode: "INVALID_ARGUMENT" }, 415);
  }

  const body = await readBoundedJson(request, 1_048_576);
  if (body instanceof Response) {
    return body;
  }

  if (!isCommandCandidate(body)) {
    return jsonResponse({
      requestId: typeof body === "object" && body !== null && "requestId" in body
        ? String((body as { requestId?: unknown }).requestId)
        : "invalid-request",
      status: "failed",
      errorCode: "INVALID_ARGUMENT",
      runtimeGeneration: 0
    } satisfies Receipt, 400);
  }
  return body;
}

function leaseFencedStream(
  source: ReadableStream<Uint8Array>,
  command: CommandEnvelope,
  transport: LocalCommandTransport
): ReadableStream<Uint8Array> {
  const reader = source.getReader();
  let closed = false;
  let authorizationTimer: ReturnType<typeof setInterval> | undefined;

  const finish = (controller?: ReadableStreamDefaultController<Uint8Array>): void => {
    if (closed) {
      return;
    }
    closed = true;
    if (authorizationTimer !== undefined) {
      clearInterval(authorizationTimer);
      authorizationTimer = undefined;
    }
    void reader.cancel().catch(() => undefined);
    try {
      controller?.close();
    } catch {
      // The client may have disconnected while the lease was being checked.
    }
  };

  return new ReadableStream<Uint8Array>({
    start(controller) {
      authorizationTimer = setInterval(() => {
        if (transport.isLeaseCurrent(command).status !== "applied") {
          finish(controller);
        }
      }, 1_000);
    },
    async pull(controller) {
      if (closed) {
        return;
      }
      try {
        const next = await reader.read();
        if (closed) {
          return;
        }
        if (next.done) {
          finish();
          controller.close();
          return;
        }
        if (transport.isLeaseCurrent(command).status !== "applied") {
          finish(controller);
          return;
        }
        controller.enqueue(next.value);
      } catch (error) {
        if (!closed) {
          closed = true;
          if (authorizationTimer !== undefined) {
            clearInterval(authorizationTimer);
            authorizationTimer = undefined;
          }
          controller.error(error);
        }
      }
    },
    async cancel() {
      finish();
    }
  });
}

function normalizePath(path: string): string {
  const normalized = path.trim();
  if (normalized.length === 0 || !normalized.startsWith("/")) {
    throw new Error("command_server_path_invalid");
  }
  return normalized.length > 1 && normalized.endsWith("/")
    ? normalized.slice(0, -1)
    : normalized;
}

function jsonResponse(
  value: unknown,
  status = 200,
  extraHeaders: Record<string, string> = {}
): Response {
  return new Response(JSON.stringify(value), {
    status,
    headers: {
      "content-type": "application/json",
      ...extraHeaders
    }
  });
}

function getBun(): BunRuntime {
  const runtime = (globalThis as unknown as { Bun?: BunRuntime }).Bun;
  if (runtime === undefined) {
    throw new Error("bun_runtime_required");
  }
  return runtime;
}
