import {
  BunCommandServer,
  HttpCommandEndpoint,
  type CommandServerHandle
} from "./http-command-endpoint";
import { SpaceAuthorizationService } from "./authorization";
import { LeaseService } from "./leases";
import {
  ChromiumSpaceRuntimeManager,
  type ChromiumRuntimeFactory,
  type ManagedChromiumRuntime
} from "./space-runtime-manager";
import { StandaloneSpaceControl } from "./standalone-space-control";
import { LocalControlPlaneStateFile } from "./local-state-file";
import {
  LocalCommandTransport,
  type NativeCommandRuntime
} from "./local-command-transport";
import { LocalNativeFixture } from "./local-native-fixture";
import { InMemoryStore } from "./store";
import { SpaceRegistry } from "./spaces";
import { TaskRegistry } from "./tasks";
import { ChromiumTransferCoordinator } from "./chromium-transfer";
import { createStandaloneTransferControl } from "./standalone-transfer-control";
import { TransferService } from "./transfers";
import type { LoginProvider } from "@cloud-chrome/identity";
import type { SpaceLocation } from "@cloud-chrome/contracts";
import { ProductGateway } from "./auth/product-gateway";
import { SpaceAclService } from "./auth/space_acl";
import { emptyTabCheckpointFile, type TabCheckpointFile } from "./tab-checkpoints";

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
  spacesPath?: string;
  skillPath?: string;
  skillDocument?: string;
  nowMs?: () => number;
  productIdentityProvider?: LoginProvider;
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

const DEFAULTS = {
  chromeBinary: "deps/chromium/out/Default/chrome",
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
  return createStandaloneControlPlaneWithRuntime(createStandaloneServices(config), config);
}

export async function createStandaloneControlPlaneAsync(
  config: StandaloneControlPlaneConfig
): Promise<StandaloneControlPlane> {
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
    return createStandaloneControlPlaneWithRuntime(services, config, {
      nativeRuntime: runtimeManager,
      runtime,
      runtimeManager: manager,
      spaceControl,
      stateFile: state.file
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
}

interface StandaloneRuntimeServices {
  nativeRuntime?: NativeCommandRuntime;
  runtime?: ManagedChromiumRuntime;
  runtimeManager?: ChromiumSpaceRuntimeManager;
  spaceControl?: StandaloneSpaceControl;
  stateFile?: LocalControlPlaneStateFile;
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
    fixture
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
    leases,
    principal,
    nowMs
  } = services;
  const { nativeRuntime, runtime, runtimeManager, spaceControl, stateFile } = runtimeServices;
  const persistState = stateFile === undefined
    ? undefined
    : () => saveStandaloneState(services, stateFile);
  const transferControl = runtimeManager === undefined ? undefined
    : createStandaloneTransferControl(new ChromiumTransferCoordinator(
      new TransferService(services.store, services.spaces, services.authorization),
      services.spaces,
      services.authorization,
      leases,
      runtimeManager,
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
    hostname: config.hostname ?? DEFAULTS.hostname,
    path: config.path ?? DEFAULTS.path,
    port: config.port ?? 8787,
    screenshotPath: config.screenshotPath ?? DEFAULTS.screenshotPath,
    skillDocument: config.skillDocument,
    skillPath: config.skillPath,
    spacesPath: config.spacesPath,
    transferControl,
    productGateway: config.productIdentityProvider === undefined
      ? undefined : new ProductGateway(config.productIdentityProvider,
        new SpaceAclService(services.authorization), leases, nativeRuntime, nowMs, {
          memberships: services.authorization, leaseTtlMs: services.leaseTtlMs, tasks: services.tasks,
          owner: principal, persist: persistState,
          ...(spaceControl === undefined ? {} : {
            createSpace: () => spaceControl.create(),
            setRuntime: (id: string, action: "open" | "stop", assertAuthority: () => void) =>
              spaceControl.setRuntime(id, action, assertAuthority)
          })
        }),
    ...(spaceControl === undefined
      ? {}
      : {
        spaceControl: {
          list: () => spaceControl.list(),
          create: () => spaceControl.create(),
          setRuntime: (id: string, action: "open" | "stop") =>
            spaceControl.setRuntime(id, action),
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
    const state = await file.persistence.load();
    const tabCheckpoints = await file.loadTabCheckpoints();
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

    const nowMs = services.nowMs();
    for (const previousSpace of services.spaces.snapshot()) {
      const nextGeneration = previousSpace.runtimeGeneration + 1;
      const fencedSpace = services.spaces.advanceRuntimeGeneration(
        previousSpace.id,
        nextGeneration
      );
      services.spaces.transitionLifecycle(previousSpace.id, "stopped");
      const previousLease = services.store.leases.get(previousSpace.id);
      services.store.leases.set(previousSpace.id, {
        spaceId: previousSpace.id,
        principalId: previousSpace.ownerId,
        holder: "human",
        epoch: (previousLease?.epoch ?? 0) + 1,
        expiresAtMs: nowMs + services.leaseTtlMs,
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

async function saveStandaloneState(
  services: StandaloneServices,
  file: LocalControlPlaneStateFile
): Promise<void> {
  await file.saveFrom(services.spaces, services.authorization, services.store);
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
    spacesPath: environment.CLOUD_CHROME_SPACES_PATH
  };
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
