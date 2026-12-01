import {
  ContractErrorException, type CommandEnvelope
} from "@cloud-chrome/contracts";
import { IdentityProviderError, type LoginProvider } from "@cloud-chrome/identity";
import type { LeaseService } from "../leases";
import { LocalCommandTransport, type NativeCommandRuntime } from "../local-command-transport";
import type { AuthorizationActor, SpaceAuthorizationService } from "../authorization";
import type { TaskRegistry } from "../tasks";
import { SpaceAclService } from "./space_acl";
import { WorkerTokenService } from "./worker_tokens";
import {
  assertSubjectSessionActive, authenticateProductSession, type AuthenticatedSubject
} from "./session";

export const PRODUCT_ROUTES = new Map<string, "GET" | "POST">([
  ["/product/login/start", "POST"],
  ["/product/login/complete", "POST"],
  ["/product/logout", "POST"],
  ["/product/spaces", "GET"],
  ["/product/spaces/create", "POST"],
  ["/product/runtime", "POST"],
  ["/product/membership", "POST"],
  ["/product/control", "POST"],
  ["/product/commands", "POST"],
  ["/product/worker-tokens", "POST"],
  ["/product/worker-command", "POST"]
]);

const PRODUCT_PAGE_METHODS: ReadonlySet<string> = new Set([
  "pages.list", "pages.create", "page.goto", "page.activate", "page.close",
  "page.fill", "page.click", "page.key_press", "page.mouse_click", "page.snapshot", "page.wait_for"
]);
const PRODUCT_TASK_METHODS: ReadonlySet<string> = new Set([
  "task.create", "task.list", "task.get", "task.interrupt", "task.resume",
  "task.page.bind", "task.page.keep", "task.page.release", "task.finish", "task.cancel"
]);
const PRODUCT_BROWSER_METHODS: ReadonlySet<string> = new Set([
  "browser.events.read", "page.dialog.accept", "page.dialog.dismiss", "page.file_upload", "page.file_download",
  "page.frame_snapshot", "page.frame_click", "page.frame_fill"
]);
const WORKER_AUDIENCE = "cloud-chromium-local-worker";

interface ActiveDispatch {
  session: AuthenticatedSubject;
  transports: Map<string, LocalCommandTransport>;
  revoked: boolean;
}

/** The fixed-token development surface remains separate from product identity. */
export class ProductGateway {
  private readonly active = new Map<string, ActiveDispatch>();
  private readonly workerTokens = new WorkerTokenService();
  private readonly workerDispatch = new Map<string, { expiresAtMs: number; transport: LocalCommandTransport }>();

  constructor(
    private readonly provider: LoginProvider,
    private readonly acl: SpaceAclService,
    private readonly leases: LeaseService,
    private readonly runtime: NativeCommandRuntime | undefined,
    private readonly now: () => number = Date.now,
    private readonly management?: {
      memberships: SpaceAuthorizationService;
      leaseTtlMs: number;
      tasks: TaskRegistry;
      owner: AuthorizationActor;
      createSpace?: () => unknown;
      setRuntime?: (
        spaceId: string, action: "open" | "stop", assertAuthority: () => void,
        actor: AuthorizationActor
      ) => Promise<unknown>;
      persist?: () => Promise<void>;
    }
  ) {}

  async handle(path: string, request: Request, input: unknown): Promise<Response> {
    try {
      if (path === "/product/login/start") {
        const body = object(input);
        return json(await this.provider.beginLogin({ redirectUri: string(body, "redirectUri") }), 201);
      }
      if (path === "/product/login/complete") {
        const body = object(input);
        const issuer = body.authorizationResponseIssuer;
        return json(await this.provider.completeLogin({
          flowId: string(body, "flowId"),
          state: string(body, "state"),
          redirectUri: string(body, "redirectUri"),
          code: string(body, "code"),
          ...(issuer === undefined ? {} : { authorizationResponseIssuer: string(body, "authorizationResponseIssuer") })
        }), 201);
      }

      if (path === "/product/worker-command") {
        return await this.dispatchWorker(request, this.command(input, true));
      }
      const session = await this.authenticate(request);
      if (path === "/product/logout") {
        session.revoked = true;
        await this.provider.revokeSession({ sessionId: session.session.sessionId });
        return json({ status: "revoked" });
      }
      this.assertActive(session);
      if (path === "/product/spaces") {
        return json(this.acl.listSpaces(session.session, this.now()).map((space) => {
          const lease = this.leases.get(space.id);
          return {
            ...space,
            lease: lease === undefined ? undefined : {
              holder: lease.holder, epoch: lease.epoch, runtimeGeneration: lease.runtimeGeneration,
              expiresAtMs: lease.expiresAtMs, heldByYou: lease.principalId === session.session.subjectId
            }
          };
        }));
      }
      if (path === "/product/membership" || path === "/product/control") {
        return await this.manage(path, session, object(input));
      }
      if (path === "/product/spaces/create" || path === "/product/runtime") {
        return await this.manageRuntime(path, session, object(input));
      }
      if (path === "/product/commands") {
        const command = this.command(input);
        const actor = this.acl.requireActor(session.session, {
          spaceId: command.spaceId, nowMs: this.now(), capability: "control"
        });
        const transport = this.transport(session, actor);
        const authority = transport.validateCurrentCommand(command);
        return json(authority.status === "applied" ? await transport.send(command, { signal: request.signal }) : authority);
      }
      if (path === "/product/worker-tokens") {
        return this.issueWorker(session, object(input));
      }
      return json({ errorCode: "INVALID_ARGUMENT" }, 404);
    } catch (error) {
      if (error instanceof ContractErrorException) {
        return json({ errorCode: error.code }, error.code === "NOT_AUTHORIZED" ? 403
          : error.code === "LEASE_STALE" || error.code === "RUNTIME_REPLACED" ? 409 : 400);
      }
      if (error instanceof IdentityProviderError) {
        return json({ errorCode: error.code }, 400);
      }
      return json({ errorCode: "RUNTIME_UNAVAILABLE" }, 503);
    }
  }

  private async manageRuntime(
    path: string, session: ActiveDispatch, body: Record<string, unknown>
  ): Promise<Response> {
    const management = this.management;
    if (management === undefined) {
      throw new ContractErrorException("NOT_AUTHORIZED", "This test team has no provisioned runtime owner");
    }
    if (path === "/product/spaces/create") {
      if (management.createSpace === undefined || session.session.subjectId !== management.owner.subjectId) {
        throw new ContractErrorException("NOT_AUTHORIZED", "Space creation requires the configured owner");
      }
      const space = management.createSpace();
      await management.persist?.();
      return json(space, 201);
    }
    const spaceId = string(body, "spaceId");
    const action = string(body, "action");
    if ((action !== "open" && action !== "stop") || management.setRuntime === undefined) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Unknown runtime action");
    }
    const actor = this.acl.requireActor(session.session, { spaceId, nowMs: this.now(), capability: "manage" });
    const space = await management.setRuntime(spaceId, action, () => this.assertActive(session), actor);
    await management.persist?.();
    return json(space);
  }

  private async manage(path: string, session: ActiveDispatch, body: Record<string, unknown>): Promise<Response> {
    if (this.management === undefined) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Space management is unavailable");
    }
    const { memberships, leaseTtlMs, tasks, persist } = this.management;
    const spaceId = string(body, "spaceId");
    const nowMs = this.now();
    const actor = this.acl.requireActor(session.session, { spaceId, nowMs, capability: "manage" });
    if (path === "/product/membership") {
      const subjectId = string(body, "subjectId");
      const operation = string(body, "operation");
      if (subjectId === actor.subjectId || !subjectId.startsWith(this.provider.capabilities.issuer + "#")) {
        throw new ContractErrorException("INVALID_ARGUMENT", "Choose another subject from the configured issuer");
      }
      let result: unknown;
      if (operation === "grant-agent") {
        result = memberships.grant({ spaceId, subjectId, teamId: actor.teamId, role: "agent", nowMs }, actor);
      } else if (operation === "revoke") {
        memberships.revoke(spaceId, subjectId, actor);
        if (this.leases.expireForSubject(spaceId, subjectId, nowMs)) {
          tasks.interruptActive(spaceId);
        }
        this.workerTokens.revokeSpaceSubject(spaceId, subjectId);
        result = { status: "revoked" };
      } else {
        throw new ContractErrorException("INVALID_ARGUMENT", "Unknown membership operation");
      }
      await persist?.();
      return json(result);
    }

    const operation = string(body, "operation");
    if (operation !== "takeover" && operation !== "delegate") {
      throw new ContractErrorException("INVALID_ARGUMENT", "Unknown control operation");
    }
    const generation = body.expectedRuntimeGeneration;
    const current = this.leases.get(spaceId);
    if (typeof generation !== "number" || !Number.isSafeInteger(generation) || generation < 1 ||
      typeof body.expectedEpoch !== "number" || !Number.isSafeInteger(body.expectedEpoch) || body.expectedEpoch < 1) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Invalid runtime or lease fence");
    }
    if (current?.runtimeGeneration !== generation || this.runtime?.runtimeGenerationFor?.(spaceId) !== generation) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Space runtime generation changed");
    }
    if (current.epoch !== body.expectedEpoch) {
      throw new ContractErrorException("LEASE_STALE", "Space lease epoch changed");
    }
    const holder = operation === "delegate" ? "agent" : "human";
    const principalId = holder === "agent" ? string(body, "subjectId") : actor.subjectId;
    if (holder === "agent" && (current.holder !== "human" || current.principalId !== actor.subjectId ||
      current.expiresAtMs <= nowMs || memberships.get(spaceId, principalId)?.role !== "agent")) {
      throw new ContractErrorException("NOT_AUTHORIZED", "Delegation requires a current human lease and a registered agent");
    }
    const lease = this.leases.grant({
      spaceId, principalId, holder, runtimeGeneration: generation, nowMs,
      ttlMs: holder === "agent" ? Math.min(300_000, leaseTtlMs) : leaseTtlMs
    }, actor);
    tasks.interruptActive(spaceId);
    this.workerTokens.revokeSpaceSubject(spaceId, current.principalId);
    await persist?.();
    return json({ ...lease, heldByYou: principalId === actor.subjectId });
  }

  async viewerTransport(request: Request, spaceId: string): Promise<LocalCommandTransport> {
    const session = await this.authenticate(request);
    const actor = this.acl.requireActor(session.session, { spaceId, nowMs: this.now(), capability: "control" });
    return this.transport(session, actor);
  }

  async transferAuthority(request: Request, spaceId: string) {
    const session = await this.authenticate(request);
    const actor = this.acl.requireActor(session.session, { spaceId, nowMs: this.now(), capability: "control" });
    return { actor, assertSessionActive: () => this.assertActive(session) };
  }

  private transport(session: ActiveDispatch, actor: AuthorizationActor): LocalCommandTransport {
    let transport = session.transports.get(actor.teamId);
    if (transport === undefined) {
      transport = new LocalCommandTransport(this.leases, actor, {
        nativeRuntime: this.runtime,
        tasks: this.management?.tasks,
        onTaskChanged: this.management?.persist,
        nowMs: this.now,
        assertSessionActive: () => this.assertActive(session)
      });
      session.transports.set(actor.teamId, transport);
    }
    return transport;
  }

  private command(input: unknown, worker = false): CommandEnvelope {
    const body = object(input);
    const method = string(body, "method");
    const taskMethod = !worker && this.management !== undefined && PRODUCT_TASK_METHODS.has(method);
    const browserMethod = !worker && PRODUCT_BROWSER_METHODS.has(method);
    if ((!PRODUCT_PAGE_METHODS.has(method) && !taskMethod && !browserMethod) ||
      (worker && body.taskId !== undefined) || this.runtime === undefined) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Unsupported product command");
    }
    string(body, "spaceId");
    return body as unknown as CommandEnvelope;
  }

  private issueWorker(session: ActiveDispatch, body: Record<string, unknown>): Response {
    const spaceId = string(body, "spaceId");
    const operation = string(body, "operation");
    const runtimeGeneration = body.runtimeGeneration;
    if (!PRODUCT_PAGE_METHODS.has(operation) || typeof runtimeGeneration !== "number" ||
      !Number.isSafeInteger(runtimeGeneration) || runtimeGeneration <= 0) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Invalid worker command scope");
    }
    const nowMs = this.now();
    this.acl.requireMembership(session.session, { spaceId, nowMs, capability: "control" });
    const lease = this.leases.get(spaceId);
    if (lease?.principalId !== session.session.subjectId || lease.expiresAtMs <= nowMs ||
      lease.runtimeGeneration !== runtimeGeneration ||
      this.runtime?.runtimeGenerationFor?.(spaceId) !== runtimeGeneration) {
      throw new ContractErrorException("NOT_AUTHORIZED", "The worker lease is unavailable");
    }
    const { token, claims } = this.workerTokens.issueForSubject(this.acl, session.session, {
      audience: WORKER_AUDIENCE,
      spaceId, runtimeGeneration, operation, nowMs, capability: "control",
      ttlMs: Math.min(60_000, session.session.expiresAtMs - nowMs, lease.expiresAtMs - nowMs)
    });
    // The issuing product session is a bearer credential. Keep that revocation link server-side.
    const { tokenId, subjectId, audience, issuedAtMs, expiresAtMs } = claims;
    return json({ token, claims: { tokenId, subjectId, audience, spaceId, runtimeGeneration,
      operation, issuedAtMs, expiresAtMs } }, 201);
  }

  private async dispatchWorker(request: Request, command: CommandEnvelope): Promise<Response> {
    const token = requireBearer(request);
    const authorization = () => ({
      token, audience: WORKER_AUDIENCE,
      spaceId: command.spaceId, runtimeGeneration: command.expectedRuntimeGeneration,
      operation: command.method, nowMs: this.now(), capability: "control" as const
    });
    const claims = this.workerTokens.check(authorization());
    const session = claims.sessionId === undefined ? undefined : this.active.get(claims.sessionId);
    if (session === undefined) {
      throw new ContractErrorException("NOT_AUTHORIZED", "Worker session is unavailable");
    }
    this.assertActive(session);
    const actor = this.acl.requireActor(session.session, {
      spaceId: command.spaceId, nowMs: this.now(), capability: "control"
    });
    for (const [key, dispatch] of this.workerDispatch) {
      if (dispatch.expiresAtMs <= this.now()) {
        this.workerDispatch.delete(key);
      }
    }
    let dispatch = this.workerDispatch.get(token);
    if (dispatch === undefined) {
      dispatch = {
        expiresAtMs: claims.expiresAtMs,
        transport: new LocalCommandTransport(this.leases, actor, {
          nativeRuntime: this.runtime,
          nowMs: this.now,
          assertSessionActive: () => {
            this.assertActive(session);
            this.workerTokens.checkForSubject(this.acl, session.session, authorization());
          }
        })
      };
      this.workerDispatch.set(token, dispatch);
    }
    return json(await dispatch.transport.send(command, { signal: request.signal }));
  }

  private async authenticate(request: Request): Promise<ActiveDispatch> {
    const bearer = requireBearer(request);
    const now = this.now();
    const subject = await authenticateProductSession(this.provider, { sessionId: bearer, nowMs: now });
    for (const [key, current] of this.active) {
      if (current.session.expiresAtMs <= now) {
        this.active.delete(key);
      }
    }
    let session = this.active.get(bearer);
    if (session === undefined) {
      if (this.active.size >= 2048) {
        throw new Error("product_session_dispatch_limit");
      }
      session = { session: subject, transports: new Map(), revoked: false };
      this.active.set(bearer, session);
    }
    if (session.session.subjectId !== subject.subjectId) {
      throw new ContractErrorException("NOT_AUTHORIZED", "Product session subject changed");
    }
    this.assertActive(session);
    return session;
  }

  private assertActive(session: ActiveDispatch): void {
    if (session.revoked) {
      throw new ContractErrorException("NOT_AUTHORIZED", "Product session is revoked");
    }
    assertSubjectSessionActive(session.session, this.now());
  }
}

function requireBearer(request: Request): string {
  const bearer = request.headers.get("authorization")?.match(/^Bearer ([A-Za-z0-9_-]{1,128})$/i)?.[1];
  if (bearer === undefined) {
    throw new ContractErrorException("NOT_AUTHORIZED", "Bearer credential is required");
  }
  return bearer;
}

function object(input: unknown): Record<string, unknown> {
  if (input === null || typeof input !== "object" || Array.isArray(input)) {
    throw new ContractErrorException("INVALID_ARGUMENT", "Expected a JSON object");
  }
  return input as Record<string, unknown>;
}

function string(object: Record<string, unknown>, key: string): string {
  const value = object[key];
  if (typeof value !== "string" || !value.trim() || value.length > 4096) {
    throw new ContractErrorException("INVALID_ARGUMENT", "Invalid " + key);
  }
  return value;
}

function json(value: unknown, status = 200): Response {
  return Response.json(value, { status, headers: { "cache-control": "no-store" } });
}
