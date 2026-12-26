import {
  ContractErrorException, ELEMENT_METHODS, type CommandEnvelope
} from "@cloud-chrome/contracts";
import { IdentityProviderError, type LoginProvider } from "@cloud-chrome/identity";
import type { LeaseService } from "../leases";
import { ElementFailureError, LocalCommandTransport, type NativeCommandRuntime } from "../local-command-transport";
import type { AuthorizationActor, SpaceAuthorizationService } from "../authorization";
import type { TaskRegistry } from "../tasks";
import { SpaceAclService } from "./space_acl";
import { WorkerTokenService } from "./worker_tokens";
import {
  assertSubjectSessionActive, authenticateProductSession, type AuthenticatedSubject
} from "./session";
import type { NativeControlAckRegistry } from "../native-control-ack";
import type { NativeTabTransfers } from "../native-tab-transfers";
import { NativeCommandBridge } from "../native-command-bridge";
import { ControlViewService } from "../control-view";

export const PRODUCT_ROUTES = new Map<string, "GET" | "POST">([
  ["/product/login/start", "POST"],
  ["/product/login/complete", "POST"],
  ["/product/logout", "POST"],
  ["/product/spaces", "GET"],
  ["/product/spaces/create", "POST"],
  ["/product/runtime", "POST"],
  ["/product/membership", "POST"],
  ["/product/control", "POST"],
  ["/product/control/view", "POST"],
  ["/product/commands", "POST"],
  ["/product/worker-tokens", "POST"],
  ["/product/worker-command", "POST"],
  ["/product/native-spaces/create", "POST"],
  ["/product/native-spaces/bind", "POST"],
  ["/product/native-spaces/transfers", "POST"],
  ["/product/native-spaces/pending", "POST"],
  ["/product/native-spaces/ack", "POST"],
  ["/product/native-spaces/commands/next", "POST"],
  ["/product/native-spaces/commands/result", "POST"]
]);

/** A paired machine makes its Spaces from the browser's profiles; no other mode serves this. */
const PROFILES_ROUTE = "/product/profiles";

const PRODUCT_PAGE_METHODS: ReadonlySet<string> = new Set([
  "pages.list", "pages.create", "page.goto", "page.activate", "page.close",
  "page.fill", "page.click", "page.key_press", "page.mouse_click", "page.snapshot", "page.wait_for",
  // Typed element commands: the caller sends a ref or a CSS selector as data, never script (see contracts/element.ts).
  ...ELEMENT_METHODS
]);
const PRODUCT_TASK_METHODS: ReadonlySet<string> = new Set([
  "task.create", "task.list", "task.get", "task.interrupt", "task.resume",
  "task.page.bind", "task.page.keep", "task.page.release", "task.finish", "task.cancel"
]);
const PRODUCT_BROWSER_METHODS: ReadonlySet<string> = new Set([
  "browser.events.read", "page.dialog.accept", "page.dialog.dismiss", "page.file_upload", "page.file_download",
  "page.frame_snapshot", "page.frame_click", "page.frame_fill"
]);

/**
 * A caller may open web pages only, as in a paired browser. A `javascript:` address would run the caller's
 * script in the open page, and `data:`, `file:` or `chrome:` reach what this endpoint does not offer.
 */
function requireWebAddress(params: unknown): void {
  const url = typeof params === "object" && params !== null ? (params as Record<string, unknown>).url : undefined;
  if (url === undefined) return;
  const parsed = typeof url === "string" ? URL.parse(url) : null;
  if (parsed?.protocol !== "http:" && parsed?.protocol !== "https:" && parsed?.href !== "about:blank") {
    throw new ContractErrorException("INVALID_ARGUMENT", "Only http and https addresses can be opened");
  }
}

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
  private readonly nativeCommands = new NativeCommandBridge(() => this.now());
  private readonly workerDispatch = new Map<string, { expiresAtMs: number; transport: LocalCommandTransport }>();
  /** What a person sees while an agent works, and who may act (see control-view.ts). */
  readonly controlViews: ControlViewService;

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
      /** The worker's own Space, which `/product/spaces` marks `isDefault`. */
      defaultSpaceId?: string;
      createSpace?: (runtimeHost?: "native-client") => unknown;
      setRuntime?: (
        spaceId: string, action: "open" | "stop", assertAuthority: () => void,
        actor: AuthorizationActor
      ) => Promise<unknown>;
      persist?: () => Promise<void>;
      nativeControl?: NativeControlAckRegistry;
      nativeTransfers?: NativeTabTransfers;
      nativeBridgeToken?: string;
      /** Control views kept with the persisted state; the gateway makes its own when absent. */
      controlViews?: ControlViewService;
      /** How long a takeover waits for an agent action under way before answering "pending". */
      takeoverDrainWaitMs?: number;
      /** A paired machine: the Space of a browser profile, made on the first call. */
      profileSpace?: (profileId: string) => { spaceId: string };
      /** Sessions that can last for weeks, so their transports must not grow with every command. */
      boundedMemory?: boolean;
    }
  ) {
    this.controlViews = management?.controlViews ??
      new ControlViewService({ leases, tasks: management?.tasks, nowMs: now });
  }

  get routes(): ReadonlyMap<string, "GET" | "POST"> {
    return this.management?.profileSpace === undefined
      ? PRODUCT_ROUTES : new Map([...PRODUCT_ROUTES, [PROFILES_ROUTE, "POST" as const]]);
  }

  /** A renewed session keeps its transports and open pictures. Only the paired provider calls this. */
  extendSession(sessionId: string, expiresAtMs: number): void {
    const session = this.active.get(sessionId);
    if (session !== undefined && !session.revoked) session.session.expiresAtMs = expiresAtMs;
  }

  /**
   * Ends sessions from outside a request: open pictures, unused viewer tickets and
   * queued commands check this flag. Leases stay, since other sessions of the same
   * subject share them. Only the paired provider calls this.
   */
  revokeSessions(matches: (sessionId: string) => boolean): void {
    for (const [sessionId, session] of this.active) {
      if (!matches(sessionId)) continue;
      session.revoked = true;
      session.transports.clear();
      this.active.delete(sessionId);
    }
  }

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
        if (!await this.fenceAgentLeasesForLogout(session)) {
          return json({ errorCode: "NATIVE_ACK_PENDING" }, 503);
        }
        session.revoked = true;
        await this.provider.revokeSession({ sessionId: session.session.sessionId });
        return json({ status: "revoked" });
      }
      this.assertActive(session);
      if (path === "/product/native-spaces/transfers") {
        this.assertNativeBridge(request);
        const registry = this.management?.nativeControl;
        const transfers = this.management?.nativeTransfers;
        if (!registry || !transfers) throw new ContractErrorException("INVALID_ARGUMENT", "Native transfer unavailable");
        const body = object(input);
        const spaceId = string(body, "spaceId");
        const actor = this.acl.requireActor(session.session, { spaceId, nowMs: this.now(), capability: "manage" });
        const binding = registry.binding(spaceId);
        if (!binding?.channelToken || !binding.nativeInstanceId ||
            binding.localSpaceId !== string(body, "localSpaceId") ||
            binding.nativeInstanceId !== string(body, "nativeInstanceId") ||
            binding.channelToken !== string(body, "channelToken")) {
          throw new ContractErrorException("NOT_AUTHORIZED", "Native source binding is invalid");
        }
        const action = string(body, "action");
        const transferId = string(body, "transferId");
        const sourceHandle = string(body, "sourceHandle");
        if ((action !== "start" && action !== "retry" && action !== "cancel" && action !== "status") ||
            !/^[A-Za-z0-9_-]{1,128}$/.test(transferId) || sourceHandle.length > 256) {
          throw new ContractErrorException("INVALID_ARGUMENT", "Invalid native transfer action or selection");
        }
        return json(await transfers.handle({
          transferId, sourceHandle, action, destinationSpaceId: string(body, "destinationSpaceId")
        }, { binding, registry, commands: this.nativeCommands, actor,
          assertSessionActive: () => this.assertActive(session) }));
      }
      if (path === "/product/native-spaces/bind") {
        this.assertNativeBridge(request);
        if (!this.management?.nativeControl) {
          throw new ContractErrorException("INVALID_ARGUMENT", "Native control is unavailable");
        }
        const body = object(input);
        const spaceId = string(body, "spaceId");
        const actor = this.acl.requireActor(session.session, {
          spaceId, nowMs: this.now(), capability: "manage"
        });
        if (this.management?.memberships.space(spaceId).location !== "local") {
          throw new ContractErrorException("NOT_AUTHORIZED", "Only a native local Space can be paired");
        }
        const space = this.management.memberships.space(spaceId);
        const runtimeGeneration = positiveInteger(body, "runtimeGeneration");
        const previousBinding = this.management?.nativeControl?.binding(spaceId);
        const localSpaceId = string(body, "localSpaceId");
        const profileRef = string(body, "profileRef");
        const nativeInstanceId = string(body, "nativeInstanceId");
        if (nativeInstanceId.length > 128 || !/^[A-Za-z0-9._:-]+$/.test(nativeInstanceId)) {
          throw new ContractErrorException("INVALID_ARGUMENT", "Native instance ID is invalid");
        }
        // A newly paired native profile sends an empty prior-channel value.
        const expectedChannelToken = body.expectedChannelToken === undefined || body.expectedChannelToken === ""
          ? undefined : string(body, "expectedChannelToken");
        if (previousBinding && (previousBinding.localSpaceId !== localSpaceId ||
            previousBinding.profileRef !== profileRef)) {
          throw new ContractErrorException("INVALID_ARGUMENT", "Native profile is already paired");
        }
        if (this.management?.nativeControl?.snapshot().bindings.some((candidate) =>
            candidate.spaceId !== spaceId &&
            (candidate.localSpaceId === localSpaceId || candidate.profileRef === profileRef))) {
          throw new ContractErrorException("INVALID_ARGUMENT", "Native profile is already paired");
        }
        const currentLease = this.leases.get(spaceId);
        if (previousBinding?.nativeInstanceId === nativeInstanceId &&
            previousBinding.runtimeGeneration === space.runtimeGeneration &&
            currentLease?.runtimeGeneration === space.runtimeGeneration) {
          await this.management?.persist?.();
          return json(previousBinding, 200);
        }
        if (space.runtimeGeneration !== runtimeGeneration ||
            currentLease?.runtimeGeneration !== runtimeGeneration) {
          throw new ContractErrorException("RUNTIME_REPLACED", "Space runtime generation changed");
        }
        if (!previousBinding && expectedChannelToken !== undefined) {
          throw new ContractErrorException("LEASE_STALE", "Native binding compare-and-swap failed");
        }
        let nextRuntimeGeneration = runtimeGeneration;
        const instanceChanged = previousBinding !== undefined &&
          previousBinding.nativeInstanceId !== nativeInstanceId;
        const needsHumanReset = currentLease !== undefined &&
          (currentLease.holder !== "human" || currentLease.principalId !== space.ownerId);
        const replacesInstance = instanceChanged ||
          (previousBinding === undefined && needsHumanReset);
        if (instanceChanged && previousBinding?.channelToken !== expectedChannelToken) {
          throw new ContractErrorException("LEASE_STALE", "Native binding compare-and-swap failed");
        }
        if (replacesInstance) {
          const nextGeneration = runtimeGeneration + 1;
          if (!Number.isSafeInteger(nextGeneration)) {
            throw new ContractErrorException("OUTCOME_UNKNOWN", "Native runtime generation is exhausted");
          }
          this.management.memberships.advanceRuntimeGeneration(
            spaceId, runtimeGeneration, nextGeneration
          );
          const resetLease = this.leases.grant({
            spaceId, principalId: space.ownerId, holder: "human",
            runtimeGeneration: nextGeneration, nowMs: this.now(),
            ttlMs: this.management.leaseTtlMs
          }, actor);
          nextRuntimeGeneration = nextGeneration;
          this.management.tasks.interruptActive(spaceId);
          if (currentLease) {
            this.workerTokens.revokeSpaceSubject(spaceId, currentLease.principalId);
          }
          if (resetLease.runtimeGeneration !== nextGeneration) {
            throw new ContractErrorException("RUNTIME_REPLACED", "Native runtime replacement was superseded");
          }
        }
        let binding;
        try {
          binding = this.management?.nativeControl?.bind({
            spaceId, localSpaceId, profileRef,
            runtimeGeneration: nextRuntimeGeneration, nativeInstanceId
          });
        } catch (error) {
          if (error instanceof Error && (error.message === "native_space_binding_conflict" ||
              error.message === "native_local_space_already_bound")) {
            throw new ContractErrorException("INVALID_ARGUMENT", "Native profile is already paired");
          }
          throw error;
        }
        if (binding === undefined) {
          throw new ContractErrorException("INVALID_ARGUMENT", "Native control is unavailable");
        }
        if (previousBinding && (previousBinding.runtimeGeneration !== binding.runtimeGeneration ||
            previousBinding.channelToken !== binding.channelToken)) {
          this.nativeCommands.invalidateSpace(
            spaceId, "Native profile process was replaced"
          );
        }
        await this.management?.persist?.();
        return json(binding, 201);
      }
      if (path === "/product/native-spaces/pending") {
        this.assertNativeBridge(request);
        const body = object(input);
        const channelToken = string(body, "channelToken");
        const localSpaceId = string(body, "localSpaceId");
        const profileRef = string(body, "profileRef");
        const nativeInstanceId = string(body, "nativeInstanceId");
        const matches = this.management?.nativeControl?.snapshot().bindings.filter((binding) =>
          binding.localSpaceId === localSpaceId && binding.profileRef === profileRef &&
          binding.nativeInstanceId === nativeInstanceId) ?? [];
        if (matches.length !== 1) {
          throw new ContractErrorException("NOT_AUTHORIZED", "Native profile binding is invalid");
        }
        const binding = matches[0]!;
        this.acl.requireMembership(session.session, {
          spaceId: binding.spaceId, nowMs: this.now(), capability: "manage"
        });
        const lease = this.leases.get(binding.spaceId);
        if (!lease || binding.runtimeGeneration !== lease.runtimeGeneration) {
          throw new ContractErrorException("RUNTIME_REPLACED", "Space runtime generation changed");
        }
        if (binding.channelToken !== channelToken) {
          throw new ContractErrorException("NOT_AUTHORIZED", "Native profile binding is invalid");
        }
        const transitions = this.management?.nativeControl?.next(channelToken, localSpaceId, profileRef) ?? [];
        return json({
          lease: transitions.length === 0 ? lease : null, transitions,
          // Additive: a browser that knows the control view shows it; an older one ignores it.
          controlView: this.controlViews.get(binding.spaceId)
        });
      }
      if (path === "/product/native-spaces/ack") {
        this.assertNativeBridge(request);
        const body = object(input);
        const transitionId = string(body, "transitionId");
        const transition = this.management?.nativeControl?.pendingTransitionById(transitionId) ??
          this.management?.nativeControl?.completedTransition(transitionId);
        const binding = transition === undefined
          ? undefined : this.management?.nativeControl?.binding(transition.spaceId);
        if (transition === undefined || binding === undefined ||
            binding.localSpaceId !== string(body, "localSpaceId") ||
            binding.profileRef !== string(body, "profileRef") ||
            binding.nativeInstanceId !== string(body, "nativeInstanceId") ||
            binding.channelToken !== string(body, "channelToken") ||
            binding.runtimeGeneration !== transition.runtimeGeneration) {
          throw new ContractErrorException("LEASE_STALE", "Native transition acknowledgement is stale");
        }
        this.assertActive(session);
        this.acl.requireMembership(session.session, {
          spaceId: transition.spaceId, nowMs: this.now(), capability: "manage"
        });
        if (binding.runtimeGeneration !== this.leases.get(binding.spaceId)?.runtimeGeneration) {
          throw new ContractErrorException("RUNTIME_REPLACED", "Space runtime generation changed");
        }
        const result = this.management?.nativeControl?.acknowledge(
          string(body, "channelToken"), string(body, "localSpaceId"),
          string(body, "profileRef"), transitionId);
        if (result === undefined || result === "stale") {
          throw new ContractErrorException("LEASE_STALE", "Native transition acknowledgement is stale");
        }
        // The browser applied a person's lease: the agent has really stopped.
        if (transition.holder === "human") this.controlViews.completeTakeover(transition.spaceId);
        await this.management?.persist?.();
        return json({ status: result });
      }
      if (path === "/product/native-spaces/commands/next") {
        this.assertNativeBridge(request);
        const body = object(input);
        const channelToken = string(body, "channelToken");
        const localSpaceId = string(body, "localSpaceId");
        const profileRef = string(body, "profileRef");
        const nativeInstanceId = string(body, "nativeInstanceId");
        const matches = this.management?.nativeControl?.snapshot().bindings.filter((binding) =>
          binding.localSpaceId === localSpaceId && binding.profileRef === profileRef &&
          binding.nativeInstanceId === nativeInstanceId) ?? [];
        if (matches.length !== 1) {
          throw new ContractErrorException("NOT_AUTHORIZED", "Native profile binding is invalid");
        }
        const binding = matches[0]!;
        this.acl.requireMembership(session.session, {
          spaceId: binding.spaceId, nowMs: this.now(), capability: "manage"
        });
        if (binding.runtimeGeneration !== this.leases.get(binding.spaceId)?.runtimeGeneration) {
          throw new ContractErrorException("RUNTIME_REPLACED", "Space runtime generation changed");
        }
        if (binding.channelToken !== channelToken) {
          throw new ContractErrorException("NOT_AUTHORIZED", "Native profile binding is invalid");
        }
        const queued = this.nativeCommands.next(binding);
        if (queued) {
          const lease = this.leases.get(binding.spaceId);
          if (this.management?.nativeControl?.isPending(binding.spaceId) ||
              lease?.principalId !== queued.principalId ||
              lease.epoch !== queued.command.expectedEpoch ||
              lease.runtimeGeneration !== queued.command.expectedRuntimeGeneration) {
            this.nativeCommands.fail(
              queued.requestId, "LEASE_STALE",
              "Native command authority is changing or no longer current"
            );
            return json({ command: null });
          }
        }
        return json({ command: queued ?? null });
      }
      if (path === "/product/native-spaces/commands/result") {
        this.assertNativeBridge(request);
        const body = object(input);
        const requestId = string(body, "requestId");
        const queued = this.nativeCommands.command(requestId);
        const channelToken = string(body, "channelToken");
        const localSpaceId = string(body, "localSpaceId");
        const profileRef = string(body, "profileRef");
        const nativeInstanceId = string(body, "nativeInstanceId");
        if (!queued) {
          const completedBinding = this.management?.nativeControl?.snapshot().bindings.find((candidate) =>
            candidate.localSpaceId === localSpaceId && candidate.profileRef === profileRef &&
            candidate.channelToken === channelToken && candidate.nativeInstanceId === nativeInstanceId);
          if (completedBinding && this.nativeCommands.isCompleted(requestId, completedBinding)) {
            this.assertActive(session);
            this.acl.requireMembership(session.session, {
              spaceId: completedBinding.spaceId, nowMs: this.now(), capability: "manage"
            });
            return json({ status: "accepted" });
          }
          throw new ContractErrorException("LEASE_STALE", "Native command result is stale");
        }
        const binding = queued === undefined ? undefined :
          this.management?.nativeControl?.binding(queued.command.spaceId);
        if (!queued || !binding || binding.channelToken !== channelToken ||
            binding.localSpaceId !== localSpaceId || binding.profileRef !== profileRef ||
            binding.nativeInstanceId !== nativeInstanceId ||
            binding.runtimeGeneration !== queued.command.expectedRuntimeGeneration) {
          throw new ContractErrorException("LEASE_STALE", "Native command result is stale");
        }
        this.assertActive(session);
        this.acl.requireMembership(session.session, {
          spaceId: binding.spaceId, nowMs: this.now(), capability: "manage"
        });
        const lease = this.leases.get(binding.spaceId);
        if (lease?.runtimeGeneration !== queued.command.expectedRuntimeGeneration ||
            lease.epoch !== queued.command.expectedEpoch || lease.principalId !== queued.principalId) {
          this.nativeCommands.fail(requestId, "LEASE_STALE", "Native command lease changed");
          throw new ContractErrorException("LEASE_STALE", "Native command lease changed");
        }
        const result = body.result;
        const error = body.error;
        if ((result === undefined) === (error === undefined)) {
          throw new ContractErrorException("INVALID_ARGUMENT", "Return exactly one native command result or error");
        }
        if (result !== undefined && (typeof result !== "object" || result === null || Array.isArray(result))) {
          throw new ContractErrorException("INVALID_ARGUMENT", "Native command result is invalid");
        }
        if (error !== undefined && (typeof error !== "object" || error === null || Array.isArray(error) ||
            typeof (error as Record<string, unknown>).code !== "string")) {
          throw new ContractErrorException("INVALID_ARGUMENT", "Native command error is invalid");
        }
        if (result !== undefined && "eventCursor" in result &&
            (!Number.isSafeInteger(result.eventCursor) || Number(result.eventCursor) < 0)) {
          throw new ContractErrorException("INVALID_ARGUMENT", "Native event cursor is invalid");
        }
        if (error !== undefined && "message" in error && typeof error.message !== "string") {
          throw new ContractErrorException("INVALID_ARGUMENT", "Native error message is invalid");
        }
        const accepted = this.nativeCommands.complete(
          binding, requestId, withCleanTarget(result as { result?: unknown; eventCursor?: number } | undefined),
          error as { code: string; message?: string } | undefined
        );
        if (accepted === "stale") {
          throw new ContractErrorException("LEASE_STALE", "Native command result is stale");
        }
        return json({ status: accepted === "idempotent" ? "accepted" : accepted });
      }
      if (path === "/product/spaces") {
        return json(this.acl.listSpaces(session.session, this.now()).map((space) => {
          const lease = this.leases.get(space.id);
          return {
            ...space,
            // Space currently has no user-defined display label. Provide a
            // stable picker label without changing the identity field.
            name: space.id,
            ...(space.id === this.management?.defaultSpaceId ? { isDefault: true } : {}),
            lease: lease === undefined ? undefined : {
              holder: lease.holder, epoch: lease.epoch, runtimeGeneration: lease.runtimeGeneration,
              expiresAtMs: lease.expiresAtMs, heldByYou: lease.principalId === session.session.subjectId,
              controlPhase: this.controlViews.get(space.id).phase
            }
          };
        }));
      }
      if (path === "/product/control/view") {
        return await this.controlViewRoute(request, session, object(input));
      }
      if (path === "/product/membership" || path === "/product/control") {
        return await this.manage(path, session, object(input));
      }
      if (path === "/product/native-spaces/create") {
        this.assertNativeBridge(request);
        return await this.manageRuntime(path, session, object(input));
      }
      if (path === PROFILES_ROUTE && this.management?.profileSpace !== undefined) {
        const body = object(input);
        const profileId = string(body, "profileId");
        const name = body.name;
        if (!/^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/.test(profileId) ||
            typeof name !== "string" || name.length > 1024 ||
            !/^#[0-9A-Fa-f]{6}$/.test(string(body, "color"))) {
          throw new ContractErrorException("INVALID_ARGUMENT", "Invalid profile");
        }
        if (session.session.subjectId !== this.management.owner.subjectId) {
          throw new ContractErrorException("NOT_AUTHORIZED", "Space creation requires the configured owner");
        }
        const space = this.management.profileSpace(profileId);
        await this.management.persist?.();
        return json(space);
      }
      if (path === "/product/spaces/create" || path === "/product/runtime") {
        return await this.manageRuntime(path, session, object(input));
      }
      if (path === "/product/commands") {
        const command = this.command(input);
        if (this.management?.nativeControl?.isPending(command.spaceId)) {
          throw new ContractErrorException("LEASE_STALE", "Native profile has not acknowledged the control transition");
        }
        const actor = this.acl.requireActor(session.session, {
          spaceId: command.spaceId, nowMs: this.now(), capability: "control"
        });
        const transport = this.transport(session, actor);
        const authority = transport.validateCurrentCommand(command);
        const receipt = authority.status === "applied"
          ? await transport.send(command, { signal: request.signal }) : authority;
        // A removed browser gets no page content, also from a command that was already under way.
        if (this.management?.boundedMemory && session.revoked) this.assertActive(session);
        return json(receipt);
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
    if (path === "/product/spaces/create" || path === "/product/native-spaces/create") {
      if (management.createSpace === undefined || session.session.subjectId !== management.owner.subjectId) {
        throw new ContractErrorException("NOT_AUTHORIZED", "Space creation requires the configured owner");
      }
      const space = management.createSpace(path === "/product/native-spaces/create" ? "native-client" : undefined);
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
        const lease = this.leases.get(spaceId);
        const binding = this.management.nativeControl?.binding(spaceId);
        const pending = this.management.nativeControl?.pendingTransition(spaceId);
        const transitionId = binding && (pending ||
          (lease?.holder === "agent" && lease.principalId === subjectId))
          ? string(body, "transitionId") : undefined;
        const completed = transitionId === undefined
          ? undefined : this.management.nativeControl?.completedTransition(transitionId);
        if (binding && pending) {
          const currentLease = this.leases.get(spaceId);
          if (pending.transitionId !== transitionId || pending.holder !== "human" ||
              pending.principalId !== actor.subjectId || pending.revokedSubjectId !== subjectId ||
              pending.expectedEpoch !== body.expectedEpoch ||
              currentLease?.holder !== pending.holder || currentLease.principalId !== pending.principalId ||
              currentLease.epoch !== pending.epoch || currentLease.runtimeGeneration !== pending.runtimeGeneration ||
              currentLease.expiresAtMs !== pending.expiresAtMs) {
            throw new ContractErrorException("LEASE_STALE", "Paired native revocation retry does not match the pending transition");
          }
          memberships.revoke(spaceId, subjectId, actor);
          this.controlViews.forget(spaceId, subjectId);
          this.workerTokens.revokeSpaceSubject(spaceId, subjectId);
          await persist?.();
          if (!await this.waitForNativeAcknowledgement(spaceId, transitionId!)) {
            return json({ errorCode: "NATIVE_ACK_PENDING" }, 503);
          }
          this.assertActive(session);
          this.acl.requireActor(session.session, { spaceId, nowMs: this.now(), capability: "manage" });
          tasks.interruptActive(spaceId);
          await persist?.();
          return json({ status: "revoked", lease: this.leases.get(spaceId) });
        }
        if (binding && completed) {
          const current = this.leases.get(spaceId);
          if (completed.holder !== "human" || completed.principalId !== actor.subjectId ||
              completed.revokedSubjectId !== subjectId || completed.expectedEpoch !== body.expectedEpoch ||
              current?.holder !== completed.holder || current.principalId !== completed.principalId ||
              current.epoch !== completed.epoch || memberships.get(spaceId, subjectId) !== undefined) {
            throw new ContractErrorException("LEASE_STALE", "Paired native revocation receipt does not match current state");
          }
          return json({ status: "revoked", lease: current });
        }
        const pairedAgentLease = binding !== undefined && lease?.holder === "agent" &&
          lease.principalId === subjectId;
        if (pairedAgentLease && (body.expectedEpoch !== lease!.epoch ||
            lease!.runtimeGeneration !== binding!.runtimeGeneration)) {
          throw new ContractErrorException("LEASE_STALE", "Paired native agent lease changed before revocation");
        }
        if (pairedAgentLease) {
          const expectedEpoch = lease!.epoch;
          const expiresAtMs = this.now() + leaseTtlMs;
          this.management.nativeControl!.validate({
            transitionId: transitionId!, spaceId, holder: "human", principalId: actor.subjectId,
            expectedEpoch, epoch: expectedEpoch + 1, runtimeGeneration: lease!.runtimeGeneration,
            expiresAtMs, revokedSubjectId: subjectId, previousPrincipalId: subjectId
          });
        }
        memberships.revoke(spaceId, subjectId, actor);
          this.controlViews.forget(spaceId, subjectId);
        this.workerTokens.revokeSpaceSubject(spaceId, subjectId);
        if (pairedAgentLease) {
          const nextLease = this.leases.grant({
            spaceId, principalId: actor.subjectId, holder: "human",
            runtimeGeneration: lease!.runtimeGeneration, nowMs: this.now(), ttlMs: leaseTtlMs
          }, actor);
          const transition = {
            transitionId: transitionId!, spaceId, holder: "human" as const,
            principalId: actor.subjectId, expectedEpoch: lease!.epoch, epoch: nextLease.epoch,
            runtimeGeneration: nextLease.runtimeGeneration, expiresAtMs: nextLease.expiresAtMs,
            revokedSubjectId: subjectId, previousPrincipalId: subjectId
          };
          this.management.nativeControl!.prepare(transition);
          await persist?.();
          if (!await this.waitForNativeAcknowledgement(spaceId, transitionId!)) {
            return json({ errorCode: "NATIVE_ACK_PENDING" }, 503);
          }
          this.assertActive(session);
          this.acl.requireActor(session.session, { spaceId, nowMs: this.now(), capability: "manage" });
          tasks.interruptActive(spaceId);
          await persist?.();
          result = { status: "revoked", lease: this.leases.get(spaceId) };
        } else {
          if (this.leases.expireForSubject(spaceId, subjectId, nowMs)) tasks.interruptActive(spaceId);
          result = { status: "revoked" };
        }
      } else {
        throw new ContractErrorException("INVALID_ARGUMENT", "Unknown membership operation");
      }
      await persist?.();
      return json(result);
    }

    return await this.controlOperation(session, body, actor);
  }

  /**
   * Takeover, delegate, hand back and stop. Takeover and stop first stop the agent
   * (new actions are refused at once, an action under way finishes), then change
   * the lease as before. Hand back is a delegate to the agent that was taken over from.
   */
  private async controlOperation(
    session: ActiveDispatch, body: Record<string, unknown>, actor: AuthorizationActor
  ): Promise<Response> {
    const spaceId = string(body, "spaceId");
    const requested = string(body, "operation");
    if (requested !== "takeover" && requested !== "delegate" && requested !== "handback" && requested !== "stop") {
      throw new ContractErrorException("INVALID_ARGUMENT", "Unknown control operation");
    }
    const views = this.controlViews;
    const operation: "takeover" | "delegate" = requested === "delegate" ? "delegate" : requested === "handback" ? "delegate" : "takeover";
    let effective = body;
    if (requested === "handback") {
      const view = views.get(spaceId);
      const lease = this.leases.get(spaceId);
      if (view.agentPrincipalId === undefined || lease === undefined) {
        throw new ContractErrorException("INVALID_ARGUMENT", "There is no agent to hand back to");
      }
      if (lease.holder === "agent" && lease.principalId === view.agentPrincipalId &&
          view.phase === "handed_back" && !this.management?.nativeControl?.isPending(spaceId)) {
        // A repeated hand back after it went through.
        return json({ ...lease, heldByYou: false, controlView: view });
      }
      if (view.phase !== "person") {
        throw new ContractErrorException("LEASE_STALE", "Control can only be handed back while the person is in control");
      }
      effective = { ...body, operation: "delegate", subjectId: view.agentPrincipalId };
    }
    const stopsAgent = requested === "takeover" || requested === "stop";
    if (stopsAgent) {
      views.requestTakeover(spaceId);
      const drained = await views.waitForDrain(spaceId, this.management?.takeoverDrainWaitMs ?? 8_000);
      if (!drained) {
        return json({ status: "pending", reason: "agent_action_in_flight", controlView: views.get(spaceId) }, 202);
      }
    }
    let response: Response;
    try {
      response = await this.controlTransition(session, effective, actor, operation);
    } catch (error) {
      // The lease did not change: the agent was only asked to pause, so it carries on.
      if (stopsAgent && this.leases.get(spaceId)?.holder === "agent") views.cancelTakeover(spaceId);
      throw error;
    }
    if (response.status !== 200) {
      return response;
    }
    const payload = await response.clone().json() as Record<string, unknown>;
    if (stopsAgent) views.completeTakeover(spaceId);
    if (requested === "handback") await this.resumePausedTasks(spaceId);
    if (requested === "stop") await this.stopAgentSession(spaceId);
    return json({ ...payload, controlView: views.get(spaceId) });
  }

  private pauseTasks(spaceId: string, operation: "takeover" | "delegate"): void {
    const paused = this.management!.tasks.interruptActive(spaceId);
    if (operation === "takeover" && paused.length > 0) {
      const known = this.controlViews.get(spaceId).pausedTaskIds;
      this.controlViews.recordPausedTasks(spaceId, [...new Set([...known, ...paused.map((task) => task.id)])]);
    }
  }

  private async resumePausedTasks(spaceId: string): Promise<void> {
    const tasks = this.management!.tasks;
    for (const taskId of this.controlViews.get(spaceId).pausedTaskIds) {
      if (tasks.get(spaceId, taskId)?.state === "interrupted") tasks.resume(spaceId, taskId);
    }
    this.controlViews.recordPausedTasks(spaceId, []);
    await this.management?.persist?.();
  }

  /** Stop: the agent's paused Tasks are cancelled and the session ends. */
  private async stopAgentSession(spaceId: string): Promise<void> {
    const tasks = this.management!.tasks;
    for (const taskId of this.controlViews.get(spaceId).pausedTaskIds) {
      try {
        if (tasks.get(spaceId, taskId)?.state === "interrupted") tasks.cancel(spaceId, taskId);
      } catch {
        // A Task that already ended needs nothing more.
      }
    }
    this.controlViews.endSession(spaceId);
    await this.management?.persist?.();
  }

  private async controlTransition(
    session: ActiveDispatch, body: Record<string, unknown>, actor: AuthorizationActor,
    operation: "takeover" | "delegate"
  ): Promise<Response> {
    const management = this.management;
    if (management === undefined) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Space management is unavailable");
    }
    const { memberships, leaseTtlMs, tasks, persist } = management;
    const spaceId = string(body, "spaceId");
    const nowMs = this.now();
    const generation = body.expectedRuntimeGeneration;
    const current = this.leases.get(spaceId);
    const binding = management.nativeControl?.binding(spaceId);
    if (typeof generation !== "number" || !Number.isSafeInteger(generation) || generation < 1 ||
      typeof body.expectedEpoch !== "number" || !Number.isSafeInteger(body.expectedEpoch) || body.expectedEpoch < 1) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Invalid runtime or lease fence");
    }
    if (current?.runtimeGeneration !== generation || (binding
        ? binding.runtimeGeneration !== generation
        : this.runtime?.runtimeGenerationFor?.(spaceId) !== generation)) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Space runtime generation changed");
    }
    const holder: "agent" | "human" = operation === "delegate" ? "agent" : "human";
    const principalId = holder === "agent" ? string(body, "subjectId") : actor.subjectId;
    const transitionId = binding === undefined ? undefined : string(body, "transitionId");
    const pending = management.nativeControl?.pendingTransition(spaceId);
    const completed = transitionId === undefined
      ? undefined : management.nativeControl?.completedTransition(transitionId);
    const retry = pending ?? completed;
    if (binding && retry) {
      if (retry.transitionId !== transitionId || retry.expectedEpoch !== body.expectedEpoch ||
          retry.runtimeGeneration !== generation || retry.holder !== holder ||
          retry.principalId !== principalId) {
        throw new ContractErrorException("LEASE_STALE", "Paired native transition does not match this retry");
      }
      if (completed) {
        const latest = this.leases.get(spaceId);
        if (latest?.holder !== completed.holder || latest.principalId !== completed.principalId ||
            latest.epoch !== completed.epoch || latest.runtimeGeneration !== completed.runtimeGeneration ||
            latest.expiresAtMs !== completed.expiresAtMs) {
          throw new ContractErrorException("LEASE_STALE", "Completed native transition has been superseded");
        }
        return json({ ...completed, heldByYou: completed.principalId === actor.subjectId });
      }
      if (!await this.waitForNativeAcknowledgement(spaceId, transitionId!)) {
        return json({ errorCode: "NATIVE_ACK_PENDING" }, 503);
      }
      const committed = management.nativeControl!.completedTransition(transitionId!);
      this.assertActive(session);
      this.acl.requireActor(session.session, { spaceId, nowMs: this.now(), capability: "manage" });
      const latest = this.leases.get(spaceId);
      if (!committed || latest?.holder !== committed.holder || latest.principalId !== committed.principalId ||
          latest.epoch !== committed.epoch || latest.runtimeGeneration !== committed.runtimeGeneration ||
          latest.expiresAtMs !== committed.expiresAtMs) {
        throw new ContractErrorException("LEASE_STALE", "Acknowledged native transition has been superseded");
      }
      this.pauseTasks(spaceId, operation);
      this.workerTokens.revokeSpaceSubject(spaceId, committed.previousPrincipalId ?? current.principalId);
      await persist?.();
      return json({ ...committed, heldByYou: committed.principalId === actor.subjectId });
    }
    if (pending) {
      throw new ContractErrorException("LEASE_STALE", "Another paired native transition is pending");
    }
    if (current.epoch !== body.expectedEpoch) {
      throw new ContractErrorException("LEASE_STALE", "Space lease epoch changed");
    }
    if (holder === "agent" && (current.holder !== "human" || current.principalId !== actor.subjectId ||
      current.expiresAtMs <= nowMs || memberships.get(spaceId, principalId)?.role !== "agent")) {
      throw new ContractErrorException("NOT_AUTHORIZED", "Delegation requires a current human lease and a registered agent");
    }
    const proposed = binding ? {
      transitionId: transitionId!, spaceId, holder, principalId,
      expectedEpoch: current.epoch, epoch: current.epoch + 1,
      runtimeGeneration: generation,
      expiresAtMs: nowMs + (holder === "agent" ? Math.min(300_000, leaseTtlMs) : leaseTtlMs),
      previousPrincipalId: current.principalId
    } : undefined;
    if (proposed) management.nativeControl!.validate(proposed);
    const lease = this.leases.grant({
      spaceId, principalId, holder, runtimeGeneration: generation, nowMs,
      ttlMs: holder === "agent" ? Math.min(300_000, leaseTtlMs) : leaseTtlMs
    }, actor);
    if (binding) {
      management.nativeControl!.prepare({ ...proposed!, ...lease });
      await persist?.();
      if (!await this.waitForNativeAcknowledgement(spaceId, transitionId!)) {
        return json({ errorCode: "NATIVE_ACK_PENDING" }, 503);
      }
      this.assertActive(session);
      this.acl.requireActor(session.session, { spaceId, nowMs: this.now(), capability: "manage" });
      const latest = this.leases.get(spaceId);
      if (latest?.holder !== lease.holder || latest.principalId !== lease.principalId ||
          latest.epoch !== lease.epoch || latest.runtimeGeneration !== lease.runtimeGeneration ||
          latest.expiresAtMs !== lease.expiresAtMs) {
        throw new ContractErrorException("LEASE_STALE", "Acknowledged native transition has been superseded");
      }
    }
    this.pauseTasks(spaceId, operation);
    this.workerTokens.revokeSpaceSubject(spaceId, proposed?.previousPrincipalId ?? current.principalId);
    await persist?.();
    return json({ ...lease, heldByYou: principalId === actor.subjectId });
  }

  /**
   * What the browser shows while an agent works: the current control view, as a
   * long poll (`sinceSequence` + `waitMs`), plus what the window reports about
   * itself (visible and uncovered, reduced motion, the cursor reached its target).
   */
  private async controlViewRoute(
    request: Request, session: ActiveDispatch, body: Record<string, unknown>
  ): Promise<Response> {
    const spaceId = string(body, "spaceId");
    const nowMs = this.now();
    this.acl.requireMembership(session.session, { spaceId, nowMs, capability: "observe" });
    let watched = this.controlViews.isWatched(spaceId);
    const reports = body.watching !== undefined || body.reducedMotion !== undefined ||
      body.presentedActionId !== undefined;
    let mayReport = false;
    try {
      this.acl.requireMembership(session.session, { spaceId, nowMs, capability: "manage" });
      mayReport = true;
    } catch {
      // Observers read the view; only the people who manage the Space affect the agent's pace.
    }
    if (reports && mayReport) {
      const viewerId = typeof body.viewerId === "string" && body.viewerId.length <= 64 ? body.viewerId : "window";
      watched = this.controlViews.report(spaceId, {
        ...(typeof body.watching === "boolean" ? { watching: body.watching } : {}),
        ...(typeof body.reducedMotion === "boolean" ? { reducedMotion: body.reducedMotion } : {}),
        ...(typeof body.presentedActionId === "string" ? { presentedActionId: body.presentedActionId } : {})
      }, session.session.subjectId + ":" + viewerId);
    }
    const since = body.sinceSequence;
    const waitMs = body.waitMs;
    const view = typeof since === "number" && Number.isSafeInteger(since) && since >= 0 &&
      typeof waitMs === "number" && Number.isFinite(waitMs) && waitMs > 0
      ? await this.controlViews.waitForChange(spaceId, since, Math.min(waitMs, 25_000), request.signal)
      : this.controlViews.get(spaceId);
    this.assertActive(session);
    return json({ controlView: view, watched });
  }

  async viewerTransport(request: Request, spaceId: string, pageId: string): Promise<LocalCommandTransport> {
    this.assertNoPendingNativeTransition(spaceId);
    const session = await this.authenticate(request);
    const lease = this.leases.get(spaceId);
    if (lease?.holder === "agent" && lease.principalId !== session.session.subjectId) {
      const actor = this.acl.requireOwningHumanObserver(session.session, spaceId, this.now());
      return new LocalCommandTransport(this.leases, actor, {
        boundedMemory: this.management?.boundedMemory,
        nativeRuntime: this.runtime,
        nowMs: this.now,
        assertSessionActive: () => this.assertActive(session),
        viewerObserver: {
          spaceId,
          pageId,
          assertAuthority: (command) => this.assertViewerObserverAuthority(session, actor, spaceId, pageId, command)
        }
      });
    }
    const actor = this.acl.requireActor(session.session, { spaceId, nowMs: this.now(), capability: "control" });
    return this.transport(session, actor);
  }

  private assertViewerObserverAuthority(
    session: ActiveDispatch,
    owner: AuthorizationActor,
    expectedSpaceId: string,
    expectedPageId: string,
    command: CommandEnvelope
  ): void {
    this.assertActive(session);
    const { teamId } = this.acl.requireOwningHumanObserver(session.session, command.spaceId, this.now());
    if (command.spaceId !== expectedSpaceId || command.pageId !== expectedPageId || teamId !== owner.teamId) {
      throw new ContractErrorException("NOT_AUTHORIZED", "Owner viewer scope changed");
    }
    const lease = this.leases.get(command.spaceId);
    if (lease === undefined) {
      throw new ContractErrorException("NOT_AUTHORIZED", "Space lease is unavailable");
    }
    if (lease.runtimeGeneration !== command.expectedRuntimeGeneration) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Space runtime generation changed");
    }
    if (lease.epoch !== command.expectedEpoch) {
      throw new ContractErrorException("LEASE_STALE", "Space control lease changed");
    }
    if (lease.expiresAtMs <= this.now() || lease.holder !== "agent" ||
        lease.principalId === owner.subjectId) {
      throw new ContractErrorException("LEASE_STALE", "Agent observation lease is no longer active");
    }
    const agent = this.management?.memberships.get(command.spaceId, lease.principalId);
    if (!agent || agent.teamId !== owner.teamId || !agent.capabilities.includes("control")) {
      throw new ContractErrorException("NOT_AUTHORIZED", "Current agent membership is unavailable");
    }
  }

  async transferAuthority(request: Request, spaceId: string) {
    this.assertNoPendingNativeTransition(spaceId);
    const session = await this.authenticate(request);
    const actor = this.acl.requireActor(session.session, { spaceId, nowMs: this.now(), capability: "control" });
    return { actor, assertSessionActive: () => this.assertActive(session) };
  }

  private transport(session: ActiveDispatch, actor: AuthorizationActor): LocalCommandTransport {
    let transport = session.transports.get(actor.teamId);
    if (transport === undefined) {
      transport = new LocalCommandTransport(this.leases, actor, {
        boundedMemory: this.management?.boundedMemory,
        nativeRuntime: this.commandRuntimeForActor(session, actor),
        tasks: this.management?.tasks,
        onTaskChanged: this.management?.persist,
        nowMs: this.now,
        controlView: this.controlViews,
        assertSessionActive: () => this.assertActive(session)
      });
      session.transports.set(actor.teamId, transport);
    }
    return transport;
  }

  private command(input: unknown, worker = false): CommandEnvelope {
    const body = object(input);
    const method = string(body, "method");
    const spaceId = string(body, "spaceId");
    const taskMethod = !worker && this.management !== undefined && PRODUCT_TASK_METHODS.has(method);
    const browserMethod = !worker && PRODUCT_BROWSER_METHODS.has(method);
    if ((!PRODUCT_PAGE_METHODS.has(method) && !taskMethod && !browserMethod) ||
      (worker && body.taskId !== undefined) ||
      (this.runtime === undefined && !this.management?.nativeControl?.binding(spaceId))) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Unsupported product command");
    }
    if (method === "page.goto" || method === "pages.create") requireWebAddress(body.params);
    return body as unknown as CommandEnvelope;
  }

  private commandRuntimeForActor(
    session: ActiveDispatch, actor: AuthorizationActor
  ): NativeCommandRuntime | undefined {
    const fallback = this.runtime;
    const registry = this.management?.nativeControl;
    if (fallback === undefined && registry === undefined) return undefined;
    return {
      runtimeGenerationFor: (spaceId) =>
        registry?.binding(spaceId)?.runtimeGeneration ?? fallback?.runtimeGenerationFor?.(spaceId),
      apply: (command, assertAuthority, observer) => {
        const binding = registry?.binding(command.spaceId);
        if (binding) {
          // The paired browser's own dispatcher has no element commands: say so instead of queueing one.
          if ((ELEMENT_METHODS as readonly string[]).includes(command.method)) {
            throw new ElementFailureError({ reason: "unsupported_runtime" });
          }
          return this.nativeCommands.apply(binding, actor.subjectId, command, () => {
            this.assertActive(session);
            this.assertNoPendingNativeTransition(command.spaceId);
            assertAuthority?.();
          });
        }
        if (this.management?.memberships.space(command.spaceId).runtimeHost === "native-client") {
          throw new ContractErrorException("OUTCOME_UNKNOWN", "Native local profile is not paired");
        }
        if (!fallback) {
          throw new ContractErrorException("OUTCOME_UNKNOWN", "Space runtime is unavailable");
        }
        return fallback.apply(command, assertAuthority, observer);
      },
      artifactFor: (requestId, spaceId) => fallback?.artifactFor?.(requestId, spaceId),
      artifactById: (artifactId) => fallback?.artifactById?.(artifactId),
      recordingFor: (requestId, spaceId) => fallback?.recordingFor?.(requestId, spaceId),
      openMjpegStream: (spaceId, pageId, generation) =>
        registry?.binding(spaceId) || this.management?.memberships.space(spaceId).runtimeHost === "native-client"
          ? undefined : fallback?.openMjpegStream?.(spaceId, pageId, generation),
      openJpegFrameStream: (spaceId, pageId, generation) =>
        registry?.binding(spaceId) || this.management?.memberships.space(spaceId).runtimeHost === "native-client"
          ? undefined : fallback?.openJpegFrameStream?.(spaceId, pageId, generation),
      openTaggedJpegFrameStream: (spaceId, pageId, generation, schedule) =>
        registry?.binding(spaceId) || this.management?.memberships.space(spaceId).runtimeHost === "native-client"
          ? undefined : fallback?.openTaggedJpegFrameStream?.(spaceId, pageId, generation, schedule),
      stop: async () => undefined
    };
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
    if (this.management?.memberships.space(spaceId).runtimeHost === "native-client" ||
        this.management?.nativeControl?.binding(spaceId)) {
      throw new ContractErrorException("NOT_AUTHORIZED", "Worker credentials cannot address a paired or native client Space");
    }
    const lease = this.leases.get(spaceId);
    const binding = this.management?.nativeControl?.binding(spaceId);
    if (lease?.principalId !== session.session.subjectId || lease.expiresAtMs <= nowMs ||
      lease.runtimeGeneration !== runtimeGeneration ||
      (binding ? binding.runtimeGeneration !== runtimeGeneration
        : this.runtime?.runtimeGenerationFor?.(spaceId) !== runtimeGeneration)) {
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
    this.assertNoPendingNativeTransition(command.spaceId);
    if (this.management?.memberships.space(command.spaceId).runtimeHost === "native-client" ||
        this.management?.nativeControl?.binding(command.spaceId)) {
      throw new ContractErrorException("NOT_AUTHORIZED", "Worker commands cannot address a paired or native client Space");
    }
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
          controlView: this.controlViews,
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

  private assertNativeBridge(request: Request): void {
    const expected = this.management?.nativeBridgeToken;
    if (!expected || request.headers.get("x-cloud-chrome-native-bridge") !== expected) {
      throw new ContractErrorException("NOT_AUTHORIZED", "Native bridge authentication is required");
    }
  }

  private assertNoPendingNativeTransition(spaceId: string): void {
    if (this.management?.nativeControl?.isPending(spaceId)) {
      throw new ContractErrorException(
        "LEASE_STALE", "Native profile has not acknowledged the control transition"
      );
    }
  }

  private async waitForNativeAcknowledgement(spaceId: string, transitionId: string): Promise<boolean> {
    const registry = this.management?.nativeControl;
    if (!registry) return false;
    const acknowledged = await registry.waitForAcknowledgement(transitionId, 15_000);
    if (!acknowledged && registry.pendingTransition(spaceId)?.transitionId !== transitionId) {
      throw new ContractErrorException(
        "RUNTIME_REPLACED", "The native profile transition was retired during runtime replacement"
      );
    }
    return acknowledged;
  }

  private async fenceAgentLeasesForLogout(session: ActiveDispatch): Promise<boolean> {
    const registry = this.management?.nativeControl;
    if (registry === undefined) return true;
    const subjectId = session.session.subjectId;
    for (const binding of registry.snapshot().bindings) {
      const current = this.leases.get(binding.spaceId);
      const pending = registry.pendingTransition(binding.spaceId);
      if (pending?.revokedSubjectId === subjectId) {
        if (pending.holder !== "human" || current?.holder !== "human" ||
            current.principalId !== pending.principalId || current.epoch !== pending.epoch ||
            current.runtimeGeneration !== pending.runtimeGeneration || current.expiresAtMs !== pending.expiresAtMs) {
          return false;
        }
        if (!await registry.waitForAcknowledgement(pending.transitionId, 15_000)) return false;
        this.assertActive(session);
        const latest = this.leases.get(binding.spaceId);
        if (latest?.holder !== pending.holder || latest.principalId !== pending.principalId ||
            latest.epoch !== pending.epoch || latest.runtimeGeneration !== pending.runtimeGeneration ||
            latest.expiresAtMs !== pending.expiresAtMs) return false;
        this.workerTokens.revokeSpaceSubject(binding.spaceId, subjectId);
        this.management!.tasks.interruptActive(binding.spaceId);
        await this.management!.persist?.();
        continue;
      }
      if (current?.holder !== "agent" || current.principalId !== subjectId) continue;
      if (binding.runtimeGeneration !== current.runtimeGeneration) {
        throw new ContractErrorException("RUNTIME_REPLACED", "Paired Space runtime changed before logout");
      }
      const owner = this.management!.memberships.ownerActorForSpace(binding.spaceId);
      if (pending) {
        return false;
      }
      const transitionId = "logout-" + createHash("sha256")
        .update(`${session.session.sessionId}\n${binding.spaceId}\n${current.epoch}`)
        .digest("hex").slice(0, 40);
      const completed = registry.completedTransition(transitionId);
      if (completed) {
        const latest = this.leases.get(binding.spaceId);
        if (completed.revokedSubjectId !== subjectId || completed.holder !== "human" ||
            completed.principalId !== owner.subjectId || latest?.epoch !== completed.epoch ||
            latest.principalId !== completed.principalId) return false;
        continue;
      }
      const nowMs = this.now();
      const nextLease = this.leases.grant({
        spaceId: binding.spaceId, principalId: owner.subjectId, holder: "human",
        runtimeGeneration: current.runtimeGeneration, nowMs, ttlMs: this.management!.leaseTtlMs
      }, owner);
      registry.prepare({
        transitionId, spaceId: binding.spaceId, holder: "human", principalId: owner.subjectId,
        expectedEpoch: current.epoch, epoch: nextLease.epoch,
        runtimeGeneration: nextLease.runtimeGeneration, expiresAtMs: nextLease.expiresAtMs,
        revokedSubjectId: subjectId, previousPrincipalId: subjectId
      });
      this.workerTokens.revokeSpaceSubject(binding.spaceId, subjectId);
      await this.management!.persist?.();
      if (!await registry.waitForAcknowledgement(transitionId, 15_000)) return false;
      this.assertActive(session);
      const latest = this.leases.get(binding.spaceId);
      if (latest?.holder !== "human" || latest.principalId !== owner.subjectId ||
          latest.epoch !== nextLease.epoch || latest.runtimeGeneration !== nextLease.runtimeGeneration ||
          latest.expiresAtMs !== nextLease.expiresAtMs) return false;
      this.management!.tasks.interruptActive(binding.spaceId);
      await this.management!.persist?.();
    }
    return true;
  }

  private assertActive(session: ActiveDispatch): void {
    if (session.revoked) {
      throw new ContractErrorException("NOT_AUTHORIZED", "Product session is revoked");
    }
    assertSubjectSessionActive(session.session, this.now());
  }
}

/** A native result may say where an action landed; anything but two finite numbers is dropped. */
function withCleanTarget<T extends { result?: unknown; eventCursor?: number } | undefined>(result: T): T {
  if (result === undefined || !("target" in result)) return result;
  const { target, ...rest } = result as { target?: unknown };
  const point = typeof target === "object" && target !== null ? target as Record<string, unknown> : undefined;
  if (point !== undefined && typeof point.x === "number" && Number.isFinite(point.x) &&
      typeof point.y === "number" && Number.isFinite(point.y)) {
    return { ...rest, target: { x: point.x, y: point.y } } as unknown as T;
  }
  return rest as unknown as T;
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

function positiveInteger(object: Record<string, unknown>, key: string): number {
  const value = object[key];
  if (typeof value !== "number" || !Number.isSafeInteger(value) || value < 1) {
    throw new ContractErrorException("INVALID_ARGUMENT", `${key} must be a positive integer`);
  }
  return value;
}

function json(value: unknown, status = 200): Response {
  return Response.json(value, { status, headers: { "cache-control": "no-store" } });
}
import { createHash } from "node:crypto";
