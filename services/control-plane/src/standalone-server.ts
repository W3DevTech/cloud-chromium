import { createHash } from "node:crypto";
import type { WorkerActivity } from "./activity";
import {
  BunCommandServer,
  HttpCommandEndpoint,
  type CommandServerHandle
} from "./http-command-endpoint";
import { SpaceAuthorizationService } from "./authorization";
import { LeaseService } from "./leases";
import { ControlViewService } from "./control-view";
import {
  ChromiumSpaceRuntimeManager,
  type ChromiumRuntimeFactory,
  type ManagedChromiumRuntime
} from "./space-runtime-manager";
import { StandaloneSpaceControl } from "./standalone-space-control";
import { LocalControlPlaneStateFile } from "./local-state-file";
import type { ControlPlaneState } from "./persistence";
import {
  LocalCommandTransport,
  type NativeCommandRuntime
} from "./local-command-transport";
import { LocalNativeFixture } from "./local-native-fixture";
import { InMemoryStore } from "./store";
import { SpaceRegistry, type SpaceRecord } from "./spaces";
import { TaskRegistry } from "./tasks";
import { ChromiumTransferCoordinator, type TransferRuntimeCoordinator } from "./chromium-transfer";
import { createStandaloneTransferControl } from "./standalone-transfer-control";
import {
  HttpRemoteTransferTabs,
  LocalSourceRemoteDestinationCoordinator,
} from "./remote-transfer-runtime";
import { TransferService } from "./transfers";
import { NativeTabTransfers } from "./native-tab-transfers";
import type { LoginProvider } from "@cloud-chrome/identity";
import type { SpaceLocation } from "@cloud-chrome/contracts";
import { ProductGateway } from "./auth/product-gateway";
import { SpaceAclService } from "./auth/space_acl";
import { emptyTabCheckpointFile, type TabCheckpointFile } from "./tab-checkpoints";
import { NativeControlAckRegistry } from "./native-control-ack";
import { readNativeBridgeSecretFile } from "./native-bridge-secret";

export interface StandaloneControlPlaneConfig {
  authToken: string;
  runtime?: "fixture" | "chromium";
  hostname?: string;
  port?: number;
  path?: string;
  healthPath?: string;
  screenshotPath?: string;
  principalId?: string;
  teamId?: string;
  spaceId?: string;
  pageId?: string;
  fixtureUrl?: string;
  leaseTtlMs?: number;
  chromeBinary?: string;
  userDataDir?: string;
  userDataRoot?: string;
  profileRef?: string;
  profileDirectory?: string;
  workerLocation?: SpaceLocation;
  headless?: boolean;
  noSandbox?: boolean;
  viewportWidth?: number;
  viewportHeight?: number;
  startupTimeoutMs?: number;
  statePath?: string;
  runtimeFactory?: ChromiumRuntimeFactory;
  remoteDestination?: {
    endpoint: string;
    bearerToken: string;
    spaceId: string;
    leaseEpoch: number;
    runtimeGeneration: number;
    /** Optional transport override for embedding and verified custom trust roots. */
    fetch?: (input: RequestInfo | URL, init?: RequestInit) => Promise<Response>;
  };
  spacesPath?: string;
  skillPath?: string;
  skillDocument?: string;
  nowMs?: () => number;
  productIdentityProvider?: LoginProvider;
  /** Sign-in pages for an account-backed provider; requires productIdentityProvider. */
  productAuthRoutes?: { readonly prefix: string; handle(request: Request): Promise<Response> };
  /** Use tracking for a launcher-managed sandbox. */
  activity?: WorkerActivity;
  nativeBridgeToken?: string;
  /**
   * The owner this worker's saved state may still belong to, when its account
   * changed (an install signed in). Only a saved owner equal to this value is
   * moved to `principalId`; any other owner mismatch still refuses to start.
   */
  previousPrincipalId?: string;
}

export interface StandaloneControlPlane {
  readonly commandUrl: URL;
  readonly healthUrl: URL;
  readonly screenshotUrl: URL;
  readonly viewerSessionUrl: URL;
  readonly viewerWebSocketUrl: URL;
  readonly spacesUrl?: URL;
  readonly transfersUrl?: URL;
  readonly skillUrl?: URL;
  readonly authToken: string;
  readonly principalId: string;
  readonly teamId: string;
  readonly spaceId: string;
  readonly pageId: string;
  readonly epoch: number;
  readonly runtimeGeneration: number;
  readonly fixture: LocalNativeFixture;
  readonly runtime?: ManagedChromiumRuntime;
  readonly runtimeManager?: ChromiumSpaceRuntimeManager;
  readonly statePath?: string;
  readonly server: CommandServerHandle;
  stop(): Promise<void>;
}

/**
 * What a worker shows on /healthz to prove which owner it runs under: the
 * first 32 hex characters of SHA-256(principal id). The launcher computes the
 * same value (packages/launcher/src/secret.ts) to check a handover finished.
 */
export function principalProof(principalId: string): string {
  return createHash("sha256").update(principalId).digest("hex").slice(0, 32);
}

const DEFAULTS = {
  chromeBinary: "deps/chromium/out/Default/CloudChromium",
  headless: true,
  healthPath: "/healthz",
  hostname: "0.0.0.0",
  noSandbox: false,
  pageId: "page-1",
  path: "/commands",
  screenshotPath: "/screenshot",
  principalId: "manual-user",
  startupTimeoutMs: 15_000,
  spaceId: "manual-space",
  teamId: "manual-team",
  fixtureUrl: "about:blank",
  leaseTtlMs: 24 * 60 * 60 * 1_000,
  viewportHeight: 800,
  viewportWidth: 1_280
} as const;

/**
 * Creates the bounded in-memory control-plane process used for remote smoke
 * tests. The token is intentionally fixed by configuration; this is not a
 * production authentication implementation.
 */
export function createStandaloneControlPlane(
  config: StandaloneControlPlaneConfig
): StandaloneControlPlane {
  if (config.statePath !== undefined) {
    throw new Error("persistent_state_requires_async_factory");
  }
  if (config.runtime === "chromium") {
    throw new Error("real_chromium_runtime_requires_async_factory");
  }
  if (config.remoteDestination !== undefined) {
    throw new Error("remote_destination_requires_chromium_runtime");
  }
  return createStandaloneControlPlaneWithRuntime(createStandaloneServices(config), config);
}

export async function createStandaloneControlPlaneAsync(
  config: StandaloneControlPlaneConfig
): Promise<StandaloneControlPlane> {
  if (config.remoteDestination !== undefined && config.runtime !== "chromium") {
    throw new Error("remote_destination_requires_chromium_runtime");
  }
  if (config.statePath !== undefined && config.runtime !== "chromium") {
    throw new Error("persistent_state_requires_chromium_runtime");
  }
  const services = createStandaloneServices(config);
  const state = await prepareLocalState(config, services);
  if (config.runtime !== "chromium") {
    return createStandaloneControlPlaneWithRuntime(services, config);
  }

  let runtimeManager: ChromiumSpaceRuntimeManager | undefined;
  try {
    if (config.remoteDestination !== undefined) {
      registerRemoteDestination(services, config.remoteDestination);
      delete state.tabCheckpoints.spaces[config.remoteDestination.spaceId];
    }
    runtimeManager = new ChromiumSpaceRuntimeManager(chromiumRuntimeManagerConfig(
      config,
      services.space.profileRef,
      state.tabCheckpoints,
      state.file === undefined ? undefined : async (checkpoint) => {
        state.tabCheckpoints.spaces[checkpoint.spaceId] = checkpoint;
        await state.file!.saveTabCheckpoints(state.tabCheckpoints);
      }
    ), config.runtimeFactory);
    const manager = runtimeManager;
    const spaceControl = new StandaloneSpaceControl(
      services.spaces,
      services.authorization,
      services.leases,
      manager,
      services.principal,
      {
        nowMs: services.nowMs,
        leaseTtlMs: services.leaseTtlMs,
        workerLocation: config.workerLocation ?? "local",
        allowSpaceCreation: config.userDataRoot !== undefined,
        onRuntimeInterrupted: (spaceId) => { services.tasks.interruptForRestart(spaceId); },
        ...(state.file === undefined
          ? {}
          : { onStateChanged: () => saveStandaloneState(services, state.file!) })
      }
    );
    const runtime = state.restored
      ? undefined
      : await spaceControl.setRuntime(services.space.id, "open").then(() =>
        manager.get(services.space.id)
      );
    if (state.file !== undefined) {
      await saveStandaloneState(services, state.file);
    }
    const transferRuntimes: TransferRuntimeCoordinator | undefined = config.remoteDestination === undefined
      ? undefined
      : new LocalSourceRemoteDestinationCoordinator(manager, {
        spaceId: config.remoteDestination.spaceId,
        runtimeGeneration: config.remoteDestination.runtimeGeneration,
        tabs: new HttpRemoteTransferTabs(config.remoteDestination)
      });
    return createStandaloneControlPlaneWithRuntime(services, config, {
      nativeRuntime: runtimeManager,
      runtime,
      runtimeManager: manager,
      spaceControl,
      stateFile: state.file,
      ...(transferRuntimes === undefined ? {} : { transferRuntimes })
    });
  } catch (error) {
    await runtimeManager?.stop().catch(() => undefined);
    await state.file?.close();
    throw error;
  }
}

interface StandaloneServices {
  authToken: string;
  principalId: string;
  teamId: string;
  spaceId: string;
  pageId: string;
  leaseTtlMs: number;
  nowMs: () => number;
  principal: { subjectId: string; teamId: string };
  space: ReturnType<SpaceRegistry["create"]>;
  spaces: SpaceRegistry;
  authorization: SpaceAuthorizationService;
  store: InMemoryStore;
  tasks: TaskRegistry;
  leases: LeaseService;
  lease: ReturnType<LeaseService["grant"]>;
  fixture: LocalNativeFixture;
  nativeControl: NativeControlAckRegistry;
}

interface StandaloneRuntimeServices {
  nativeRuntime?: NativeCommandRuntime;
  runtime?: ManagedChromiumRuntime;
  runtimeManager?: ChromiumSpaceRuntimeManager;
  spaceControl?: StandaloneSpaceControl;
  stateFile?: LocalControlPlaneStateFile;
  transferRuntimes?: TransferRuntimeCoordinator;
}

function createStandaloneServices(config: StandaloneControlPlaneConfig): StandaloneServices {
  if (config.productIdentityProvider !== undefined && config.hostname !== "127.0.0.1") {
    throw new Error("standalone_product_identity_requires_ipv4_loopback");
  }
  const authToken = requireNonEmpty(config.authToken, "authToken");
  const principalId = requireNonEmpty(config.principalId ?? DEFAULTS.principalId, "principalId");
  const teamId = requireNonEmpty(config.teamId ?? DEFAULTS.teamId, "teamId");
  const spaceId = requireNonEmpty(config.spaceId ?? DEFAULTS.spaceId, "spaceId");
  const pageId = requireNonEmpty(config.pageId ?? DEFAULTS.pageId, "pageId");
  const fixtureUrl = requireNonEmpty(config.fixtureUrl ?? DEFAULTS.fixtureUrl, "fixtureUrl");
  const leaseTtlMs = config.leaseTtlMs ?? DEFAULTS.leaseTtlMs;
  if (!Number.isInteger(leaseTtlMs) || leaseTtlMs <= 0) {
    throw new Error("standalone_lease_ttl_invalid");
  }

  const nowMs = config.nowMs ?? (() => Date.now());
  const store = new InMemoryStore();
  const spaces = new SpaceRegistry();
  const space = spaces.create({
    id: spaceId,
    teamId,
    ownerId: principalId,
    profileRef: config.profileRef ?? "profile-" + spaceId,
    location: config.workerLocation ?? "local"
  });
  const authorization = new SpaceAuthorizationService(spaces);
  const createdAtMs = nowMs();
  const principal = { subjectId: principalId, teamId };
  authorization.grantOwner(space, createdAtMs);
  const leases = new LeaseService(store, authorization);
  const lease = leases.grant({
    spaceId,
    principalId,
    holder: "human",
    runtimeGeneration: space.runtimeGeneration,
    nowMs: createdAtMs,
    ttlMs: leaseTtlMs
  }, principal);

  const fixture = new LocalNativeFixture(nowMs);
  fixture.seedPage({
    spaceId,
    pageId,
    url: fixtureUrl,
    title: fixtureUrl
  });
  return {
    authToken,
    principalId,
    teamId,
    spaceId,
    pageId,
    leaseTtlMs,
    nowMs,
    principal,
    space,
    spaces,
    authorization,
    store,
    tasks: new TaskRegistry(store),
    leases,
    lease,
    fixture,
    nativeControl: new NativeControlAckRegistry()
  };
}

function createStandaloneControlPlaneWithRuntime(
  services: StandaloneServices,
  config: StandaloneControlPlaneConfig,
  runtimeServices: StandaloneRuntimeServices = {}
): StandaloneControlPlane {
  const {
    authToken,
    principalId,
    teamId,
    spaceId,
    pageId,
    lease,
    fixture,
    nativeControl,
    leases,
    principal,
    nowMs
  } = services;
  const { nativeRuntime, runtime, runtimeManager, spaceControl, stateFile, transferRuntimes } = runtimeServices;
  const persistState = stateFile === undefined
    ? undefined
    : () => saveStandaloneState(services, stateFile);
  if (runtimeManager !== undefined) {
    leases.onChange((lease) => runtimeManager.releaseViewerInput(
      lease.spaceId, lease.expiresAtMs > nowMs() ? lease.epoch : undefined));
  }
  const transferRuntime = transferRuntimes ?? runtimeManager;
  const transfers = new TransferService(services.store, services.spaces, services.authorization);
  const transferControl = transferRuntime === undefined ? undefined
    : createStandaloneTransferControl(new ChromiumTransferCoordinator(
      transfers,
      services.spaces,
      services.authorization,
      leases,
      transferRuntime,
      nowMs,
      persistState
    ), principal, nowMs);
  const transport = new LocalCommandTransport(leases, principal, {
    tasks: services.tasks,
    nativeFixture: fixture,
    nativeRuntime,
    nowMs,
    onTaskChanged: persistState
  });
  const server = new BunCommandServer(new HttpCommandEndpoint(transport), {
    authentication: { token: authToken },
    healthPath: config.healthPath ?? DEFAULTS.healthPath,
    healthPrincipalProof: principalProof(principalId),
    hostname: config.hostname ?? DEFAULTS.hostname,
    path: config.path ?? DEFAULTS.path,
    port: config.port ?? 8787,
    screenshotPath: config.screenshotPath ?? DEFAULTS.screenshotPath,
    skillDocument: config.skillDocument,
    skillPath: config.skillPath,
    spacesPath: config.spacesPath,
    transferControl,
    productAuthRoutes: config.productAuthRoutes,
    activity: config.activity,
    productGateway: config.productIdentityProvider === undefined
      ? undefined : new ProductGateway(config.productIdentityProvider,
        new SpaceAclService(services.authorization), leases, nativeRuntime, nowMs, {
          memberships: services.authorization, leaseTtlMs: services.leaseTtlMs, tasks: services.tasks,
          owner: principal, persist: persistState, defaultSpaceId: spaceId,
          controlViews: new ControlViewService({
            leases, views: services.store.controlViews, tasks: services.tasks, nowMs
          }),
          nativeControl,
          ...(transferRuntime && nativeControl ? {
            nativeTransfers: new NativeTabTransfers(transfers, services.spaces, services.authorization,
              leases, transferRuntime, nowMs, persistState)
          } : {}),
          nativeBridgeToken: config.nativeBridgeToken,
          ...(spaceControl === undefined ? {} : {
            createSpace: (runtimeHost) => spaceControl.create(runtimeHost),
            setRuntime: (id: string, action: "open" | "stop", assertAuthority: () => void,
              actor: { subjectId: string; teamId: string }) =>
              id === config.remoteDestination?.spaceId
                ? Promise.reject(new Error("remote_destination_runtime_is_managed_by_its_host"))
                : spaceControl.setRuntime(id, action, assertAuthority, actor)
          })
        }),
    ...(spaceControl === undefined
      ? {}
      : {
        spaceControl: {
          list: () => spaceControl.list().filter((space) =>
            space.spaceId !== config.remoteDestination?.spaceId),
          create: () => spaceControl.create(),
          setRuntime: (id: string, action: "open" | "stop") =>
            id === config.remoteDestination?.spaceId
              ? Promise.reject(new Error("remote_destination_runtime_is_managed_by_its_host"))
              : spaceControl.setRuntime(id, action),
          onStateChanged: persistState
        }
      })
  }).start();
  const viewerWebSocketUrl = new URL("/viewer/ws", server.url);
  viewerWebSocketUrl.protocol = server.url.protocol === "https:" ? "wss:" : "ws:";

  return {
    commandUrl: server.url,
    healthUrl: new URL(config.healthPath ?? DEFAULTS.healthPath, server.url),
    screenshotUrl: new URL(config.screenshotPath ?? DEFAULTS.screenshotPath, server.url),
    viewerSessionUrl: new URL("/viewer/session", server.url),
    viewerWebSocketUrl,
    spacesUrl: spaceControl === undefined
      ? undefined
      : new URL(config.spacesPath ?? "/spaces", server.url),
    transfersUrl: transferControl === undefined ? undefined : new URL("/transfers", server.url),
    skillUrl: config.skillDocument === undefined
      ? undefined
      : new URL(config.skillPath ?? "/SKILL.md", server.url),
    statePath: stateFile?.path,
    authToken,
    principalId,
    teamId,
    spaceId,
    pageId,
    epoch: lease.epoch,
    runtimeGeneration: lease.runtimeGeneration,
    fixture,
    runtime,
    runtimeManager,
    server,
    stop: async () => {
      const failures: unknown[] = [];
      try {
        await server.stop();
      } catch (error) {
        failures.push(error);
      }
      if (stateFile !== undefined && spaceControl !== undefined) {
        try {
          const runningSpaces = spaceControl.list()
            .filter(({ runtimeState }) => runtimeState === "running");
          for (const space of runningSpaces) {
            try {
              await spaceControl.setRuntime(space.spaceId, "stop");
            } catch (error) {
              failures.push(error);
            }
          }
        } catch (error) {
          failures.push(error);
        }
      }
      try {
        if (runtimeManager !== undefined) {
          await runtimeManager.stop();
        } else {
          await runtime?.stop?.();
        }
      } catch (error) {
        failures.push(error);
      }
      try {
        await persistState?.();
      } catch (error) {
        failures.push(error);
      }
      try {
        await stateFile?.close();
      } catch (error) {
        failures.push(error);
      }
      if (failures.length > 0) {
        throw new AggregateError(failures, "Standalone control-plane shutdown was incomplete");
      }
    }
  };
}

async function prepareLocalState(
  config: StandaloneControlPlaneConfig,
  services: StandaloneServices
): Promise<{ file?: LocalControlPlaneStateFile; restored: boolean; tabCheckpoints: TabCheckpointFile }> {
  if (config.statePath === undefined) {
    return { restored: false, tabCheckpoints: emptyTabCheckpointFile() };
  }

  const path = requireAbsolutePath(config.statePath, "statePath");
  const file = await LocalControlPlaneStateFile.acquire(path);
  try {
    let state = await file.persistence.load();
    if (config.previousPrincipalId !== undefined) {
      const migrated = migrateOwner(state, services, config.previousPrincipalId);
      if (migrated !== undefined) {
        await file.persistence.save(migrated);
        state = migrated;
      }
    }
    services.nativeControl = new NativeControlAckRegistry(state.nativeControl);
    const tabCheckpoints = await file.loadTabCheckpoints();
    if (config.remoteDestination !== undefined) {
      assertRemoteDestinationState(services, config.remoteDestination, state);
    }
    if (state.spaces.length === 0) {
      await saveStandaloneState(services, file);
      return { file, restored: false, tabCheckpoints };
    }

    await file.persistence.restoreInto(
      services.spaces,
      services.authorization,
      services.store
    );
    const initialSpace = services.spaces.get(services.spaceId);
    if (
      initialSpace === undefined ||
      initialSpace.ownerId !== services.principalId ||
      initialSpace.teamId !== services.teamId
    ) {
      throw new Error("standalone_state_identity_mismatch");
    }

    fenceRestoredSpaces(services, services.leaseTtlMs, services.nowMs());

    services.space = services.spaces.require(services.spaceId);
    const lease = services.leases.get(services.spaceId);
    if (lease === undefined) {
      throw new Error("standalone_state_lease_missing");
    }
    services.lease = lease;
    await saveStandaloneState(services, file);
    return { file, restored: true, tabCheckpoints };
  } catch (error) {
    await file.close();
    throw error;
  }
}

/**
 * After a restart nothing from before may act: every restored Space gets a new
 * runtime generation and lease, its runtime counts as stopped and its Tasks as
 * interrupted.
 */
export function fenceRestoredSpaces(
  services: { spaces: SpaceRegistry; store: InMemoryStore; tasks: TaskRegistry },
  leaseTtlMs: number,
  nowMs: number
): void {
  for (const previousSpace of services.spaces.snapshot()) {
    const nextGeneration = previousSpace.runtimeGeneration + 1;
    const fencedSpace = services.spaces.advanceRuntimeGeneration(
      previousSpace.id,
      nextGeneration
    );
    // Fencing the product lease does not stop a separately hosted client window.
    if (previousSpace.runtimeHost !== "native-client") {
      services.spaces.transitionLifecycle(previousSpace.id, "stopped");
    }
    const previousLease = services.store.leases.get(previousSpace.id);
    services.store.leases.set(previousSpace.id, {
      spaceId: previousSpace.id,
      principalId: previousSpace.ownerId,
      holder: "human",
      epoch: (previousLease?.epoch ?? 0) + 1,
      expiresAtMs: nowMs + leaseTtlMs,
      runtimeGeneration: fencedSpace.runtimeGeneration
    });
    services.tasks.interruptForRestart(previousSpace.id);
  }

  for (const [spaceId, runtime] of services.store.runtimes) {
    const space = services.spaces.get(spaceId);
    services.store.runtimes.set(spaceId, {
      ...runtime,
      state: "stopped",
      generation: Math.max(runtime.generation + 1, space?.runtimeGeneration ?? 0)
    });
  }
}

/**
 * Moves saved ownership from `previousPrincipalId` to the worker's configured
 * principal. Returns undefined (nothing to do) when the state is empty or its
 * owner is not the previous principal, so a no-op after migration and every
 * other mismatch fall through to the normal identity check.
 */
function migrateOwner(
  state: ControlPlaneState,
  services: StandaloneServices,
  previousPrincipalId: string
): ControlPlaneState | undefined {
  const next = services.principalId;
  if (previousPrincipalId === next) {
    return undefined;
  }
  const saved = state.spaces.find((space) => space.id === services.spaceId);
  if (saved === undefined || saved.ownerId !== previousPrincipalId) {
    return undefined;
  }
  const swap = (id: string) => (id === previousPrincipalId ? next : id);
  return {
    ...state,
    spaces: state.spaces.map((space) => ({ ...space, ownerId: swap(space.ownerId) })),
    memberships: state.memberships.map((membership) => ({ ...membership, subjectId: swap(membership.subjectId) })),
    leases: state.leases.map((lease) => ({ ...lease, principalId: swap(lease.principalId) }))
  };
}

async function saveStandaloneState(
  services: StandaloneServices,
  file: LocalControlPlaneStateFile
): Promise<void> {
  await file.saveFrom(services.spaces, services.authorization, services.store,
    services.nativeControl.snapshot());
}

function registerRemoteDestination(
  services: StandaloneServices,
  destination: NonNullable<StandaloneControlPlaneConfig["remoteDestination"]>
): void {
  if (destination.spaceId === services.spaceId || !destination.spaceId.trim() ||
      !Number.isSafeInteger(destination.leaseEpoch) || destination.leaseEpoch < 1 ||
      !Number.isSafeInteger(destination.runtimeGeneration) || destination.runtimeGeneration < 1) {
    throw new Error("standalone_remote_destination_authority_invalid");
  }
  // Validate endpoint origin and credential hygiene before publishing the
  // remote Space in local product APIs.
  new HttpRemoteTransferTabs(destination);
  const profileRef = remoteDestinationProfileRef(destination.endpoint, destination.spaceId);
  const existing = services.spaces.get(destination.spaceId);
  if (existing !== undefined && (
      existing.profileRef !== profileRef || existing.location !== "cloud" ||
      existing.teamId !== services.teamId || existing.ownerId !== services.principalId)) {
    throw new Error("standalone_remote_destination_space_binding_conflict");
  }
  if (services.store.runtimes.has(destination.spaceId)) {
    throw new Error("standalone_remote_destination_runtime_collision");
  }
  const existingLease = services.store.leases.get(destination.spaceId);
  const existingMembership = services.authorization.get(destination.spaceId, services.principalId);
  if (existing !== undefined && (
      existingLease === undefined || existingMembership === undefined ||
      existingLease.spaceId !== destination.spaceId ||
      existingLease.principalId !== services.principalId ||
      existingMembership.teamId !== services.teamId ||
      !existingMembership.capabilities.includes("control"))) {
    throw new Error("standalone_remote_destination_binding_state_invalid");
  }

  if (existing === undefined) {
    const remoteSpace: SpaceRecord = {
      id: destination.spaceId,
      teamId: services.teamId,
      ownerId: services.principalId,
      profileRef,
      location: "cloud",
      runtimeGeneration: destination.runtimeGeneration,
      lifecycleState: "active",
      deletionState: "active"
    };
    services.spaces.restore([...services.spaces.snapshot(), remoteSpace]);
    services.authorization.grantOwner(remoteSpace, services.nowMs());
    services.store.leases.set(destination.spaceId, {
      spaceId: destination.spaceId,
      principalId: services.principalId,
      holder: "human",
      epoch: destination.leaseEpoch,
      expiresAtMs: services.nowMs() + services.leaseTtlMs,
      runtimeGeneration: destination.runtimeGeneration
    });
  } else {
    // Rebind only an exact previously registered endpoint/Space pair. Keep
    // existing ACL and identity metadata intact while refreshing the remote
    // runtime and lease fence supplied by the host.
    services.spaces.restore(services.spaces.snapshot().map((space) =>
      space.id === destination.spaceId
        ? { ...space, runtimeGeneration: destination.runtimeGeneration,
          lifecycleState: "active", deletionState: "active" }
        : space));
    services.store.leases.set(destination.spaceId, {
      ...existingLease!,
      epoch: destination.leaseEpoch,
      expiresAtMs: services.nowMs() + services.leaseTtlMs,
      runtimeGeneration: destination.runtimeGeneration
    });
  }
  services.store.runtimes.delete(destination.spaceId);
}

function remoteDestinationProfileRef(endpoint: string, spaceId: string): string {
  const bindingId = createHash("sha256")
    .update(new URL(endpoint).href + "\0" + spaceId)
    .digest("hex");
  return "remote-destination:" + bindingId;
}

function assertRemoteDestinationState(
  services: StandaloneServices,
  destination: NonNullable<StandaloneControlPlaneConfig["remoteDestination"]>,
  state: ControlPlaneState
): void {
  if (destination.spaceId === services.spaceId) {
    throw new Error("standalone_remote_destination_space_binding_conflict");
  }
  const existing = state.spaces.find((space) => space.id === destination.spaceId);
  const profileRef = remoteDestinationProfileRef(destination.endpoint, destination.spaceId);
  if (existing !== undefined) {
    const ownerControl = state.memberships.some((membership) =>
      membership.spaceId === destination.spaceId && membership.subjectId === services.principalId &&
      membership.teamId === services.teamId && membership.capabilities.includes("control"));
    const hasLease = state.leases.some((lease) => lease.spaceId === destination.spaceId &&
      lease.principalId === services.principalId);
    if (existing.profileRef !== profileRef || existing.location !== "cloud" ||
        existing.teamId !== services.teamId || existing.ownerId !== services.principalId ||
        !ownerControl || !hasLease ||
        state.runtimes.some((runtime) => runtime.spaceId === destination.spaceId)) {
      throw new Error("standalone_remote_destination_space_binding_conflict");
    }
    return;
  }
  if (state.memberships.some((membership) => membership.spaceId === destination.spaceId) ||
      state.leases.some((lease) => lease.spaceId === destination.spaceId) ||
      state.runtimes.some((runtime) => runtime.spaceId === destination.spaceId)) {
    throw new Error("standalone_remote_destination_space_binding_conflict");
  }
}

export interface StandaloneEnvironment {
  [key: string]: string | undefined;
}

export function standaloneConfigFromEnvironment(
  environment: StandaloneEnvironment
): StandaloneControlPlaneConfig {
  if (environment.CLOUD_CHROME_CDP_PORT !== undefined) {
    throw new Error(
      "CLOUD_CHROME_CDP_PORT is not configurable; Chromium uses an assigned loopback port"
    );
  }
  const authToken = environment.CLOUD_CHROME_AUTH_TOKEN;
  if (authToken === undefined || authToken.trim().length === 0) {
    throw new Error("CLOUD_CHROME_AUTH_TOKEN is required");
  }
  if (environment.CLOUD_CHROME_NATIVE_BRIDGE_TOKEN !== undefined) {
    throw new Error("use a private token file for CLOUD_CHROME_NATIVE_BRIDGE_TOKEN_FILE");
  }
  const remoteDestination = remoteDestinationFromEnvironment(environment);
  return {
    authToken,
    workerLocation: parseWorkerLocation(environment.CLOUD_CHROME_WORKER_LOCATION),
    ...(environment.CLOUD_CHROME_RUNTIME === undefined
      ? {}
      : { runtime: parseRuntime(environment.CLOUD_CHROME_RUNTIME) }),
    hostname: environment.CLOUD_CHROME_CONTROL_HOST,
    port: optionalInteger(environment.CLOUD_CHROME_CONTROL_PORT, "CLOUD_CHROME_CONTROL_PORT"),
    path: environment.CLOUD_CHROME_CONTROL_PATH,
    healthPath: environment.CLOUD_CHROME_HEALTH_PATH,
    screenshotPath: environment.CLOUD_CHROME_SCREENSHOT_PATH,
    principalId: environment.CLOUD_CHROME_PRINCIPAL_ID,
    ...(environment.CLOUD_CHROME_PREVIOUS_PRINCIPAL_ID === undefined ||
      environment.CLOUD_CHROME_PREVIOUS_PRINCIPAL_ID.trim() === "" ? {} : {
      previousPrincipalId: environment.CLOUD_CHROME_PREVIOUS_PRINCIPAL_ID
    }),
    teamId: environment.CLOUD_CHROME_TEAM_ID,
    spaceId: environment.CLOUD_CHROME_SPACE_ID,
    pageId: environment.CLOUD_CHROME_PAGE_ID,
    fixtureUrl: environment.CLOUD_CHROME_FIXTURE_URL,
    leaseTtlMs: optionalInteger(environment.CLOUD_CHROME_LEASE_TTL_MS, "CLOUD_CHROME_LEASE_TTL_MS"),
    chromeBinary: environment.CLOUD_CHROME_CHROME_BINARY,
    userDataDir: environment.CLOUD_CHROME_USER_DATA_DIR,
    userDataRoot: environment.CLOUD_CHROME_USER_DATA_ROOT,
    profileRef: environment.CLOUD_CHROME_PROFILE_REF,
    profileDirectory: environment.CLOUD_CHROME_PROFILE_DIRECTORY,
    headless: optionalBoolean(environment.CLOUD_CHROME_HEADLESS, "CLOUD_CHROME_HEADLESS"),
    noSandbox: optionalBoolean(environment.CLOUD_CHROME_NO_SANDBOX, "CLOUD_CHROME_NO_SANDBOX"),
    viewportWidth: optionalInteger(environment.CLOUD_CHROME_VIEWPORT_WIDTH, "CLOUD_CHROME_VIEWPORT_WIDTH"),
    viewportHeight: optionalInteger(environment.CLOUD_CHROME_VIEWPORT_HEIGHT, "CLOUD_CHROME_VIEWPORT_HEIGHT"),
    startupTimeoutMs: optionalInteger(environment.CLOUD_CHROME_STARTUP_TIMEOUT_MS, "CLOUD_CHROME_STARTUP_TIMEOUT_MS"),
    statePath: environment.CLOUD_CHROME_STATE_PATH,
    ...(environment.CLOUD_CHROME_NATIVE_BRIDGE_TOKEN_FILE === undefined ? {} : {
      nativeBridgeToken: readNativeBridgeSecretFile(environment.CLOUD_CHROME_NATIVE_BRIDGE_TOKEN_FILE)
    }),
    spacesPath: environment.CLOUD_CHROME_SPACES_PATH,
    ...(remoteDestination === undefined ? {} : { remoteDestination })
  };
}

function remoteDestinationFromEnvironment(
  environment: StandaloneEnvironment
): StandaloneControlPlaneConfig["remoteDestination"] {
  const endpoint = environment.CLOUD_CHROME_REMOTE_DESTINATION_ENDPOINT;
  const bearerToken = environment.CLOUD_CHROME_REMOTE_DESTINATION_BEARER_TOKEN;
  const spaceId = environment.CLOUD_CHROME_REMOTE_DESTINATION_SPACE_ID;
  const leaseEpoch = optionalInteger(environment.CLOUD_CHROME_REMOTE_DESTINATION_EPOCH,
    "CLOUD_CHROME_REMOTE_DESTINATION_EPOCH");
  const runtimeGeneration = optionalInteger(environment.CLOUD_CHROME_REMOTE_DESTINATION_RUNTIME_GENERATION,
    "CLOUD_CHROME_REMOTE_DESTINATION_RUNTIME_GENERATION");
  const fields = [endpoint, bearerToken, spaceId];
  if (fields.every((value) => value === undefined) && leaseEpoch === undefined && runtimeGeneration === undefined) {
    return undefined;
  }
  if (endpoint === undefined || !endpoint.trim() || bearerToken === undefined || !bearerToken.trim() ||
      spaceId === undefined || !spaceId.trim() || leaseEpoch === undefined || leaseEpoch < 1 ||
      runtimeGeneration === undefined || runtimeGeneration < 1) {
    throw new Error("all remote destination endpoint, credential, Space, epoch, and generation settings are required");
  }
  return { endpoint, bearerToken, spaceId, leaseEpoch, runtimeGeneration };
}

function chromiumRuntimeManagerConfig(
  config: StandaloneControlPlaneConfig,
  defaultProfileRef: string,
  restoredTabCheckpoints: TabCheckpointFile,
  onTabCheckpointChanged?: ConstructorParameters<typeof ChromiumSpaceRuntimeManager>[0]["onTabCheckpointChanged"]
): ConstructorParameters<typeof ChromiumSpaceRuntimeManager>[0] {
  return {
    runtime: {
      executablePath: config.chromeBinary ?? DEFAULTS.chromeBinary,
      ...(config.profileDirectory === undefined
        ? {}
        : { profileDirectory: config.profileDirectory }),
      headless: config.headless ?? DEFAULTS.headless,
      noSandbox: config.noSandbox ?? DEFAULTS.noSandbox,
      viewportWidth: config.viewportWidth ?? DEFAULTS.viewportWidth,
      viewportHeight: config.viewportHeight ?? DEFAULTS.viewportHeight,
      startupTimeoutMs: config.startupTimeoutMs ?? DEFAULTS.startupTimeoutMs,
      initialPageId: config.pageId ?? DEFAULTS.pageId
    },
    userDataRoot: config.userDataRoot === undefined
      ? undefined
      : requireAbsolutePath(config.userDataRoot, "userDataRoot"),
    singleUserDataDir: config.userDataDir === undefined
      ? undefined
      : requireAbsolutePath(config.userDataDir, "userDataDir"),
    defaultProfileRef,
    restoredTabCheckpoints: restoredTabCheckpoints.spaces,
    ...(onTabCheckpointChanged === undefined ? {} : { onTabCheckpointChanged })
  };
}

function requireNonEmpty(value: string, field: string): string {
  if (value.trim().length === 0) {
    throw new Error("standalone_" + field + "_invalid");
  }
  return value;
}

function optionalInteger(value: string | undefined, field: string): number | undefined {
  if (value === undefined) {
    return undefined;
  }
  if (!/^\d+$/.test(value)) {
    throw new Error(field + " must be a non-negative integer");
  }
  return Number(value);
}

function optionalBoolean(value: string | undefined, field: string): boolean | undefined {
  if (value === undefined) {
    return undefined;
  }
  if (value === "true" || value === "1") {
    return true;
  }
  if (value === "false" || value === "0") {
    return false;
  }
  throw new Error(field + " must be true or false");
}

function requireAbsolutePath(value: string, field: string): string {
  const path = requireNonEmpty(value, field);
  if (!path.startsWith("/")) {
    throw new Error(field + " must be an absolute path");
  }
  return path;
}

function parseRuntime(value: string): "fixture" | "chromium" {
  if (value === "fixture" || value === "chromium") {
    return value;
  }
  throw new Error("CLOUD_CHROME_RUNTIME must be fixture or chromium");
}

function parseWorkerLocation(value: string | undefined): SpaceLocation {
  if (value === undefined || value === "local") {
    return "local";
  }
  if (value === "cloud") {
    return "cloud";
  }
  throw new Error("CLOUD_CHROME_WORKER_LOCATION must be local or cloud");
}
