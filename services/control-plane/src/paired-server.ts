/**
 * The worker of a computer the person owns (design section 3). It listens on the
 * Tailscale address only, with TLS from the machine's own key, answers paired
 * browsers, and runs their Spaces without a window.
 *
 * There is no default Space: a Space is made for a browser profile when a
 * browser first asks for it.
 */
import { randomBytes } from "node:crypto";
import { existsSync } from "node:fs";
import { hostname } from "node:os";
import { join, resolve } from "node:path";
import process from "node:process";
import {
  formatPairingCode, formatPairingLink, MACHINE_DEFAULT_PORT, MACHINE_PROTOCOL, MACHINE_VIEWER_PROTOCOL,
  sanitizeMachineName
} from "@cloud-chrome/contracts";
import {
  generateMachineIdentity, readMachineIdentity, writeMachineIdentity, type MachineIdentity
} from "./auth/machine-identity";
import { pairedBrowserArguments } from "./paired-browser";
import { PairedSessionProvider } from "./auth/paired-session-provider";
import { PairingStore, type PairedDevice } from "./auth/pairing-store";
import { ProductGateway } from "./auth/product-gateway";
import { SpaceAclService } from "./auth/space_acl";
import { SpaceAuthorizationService } from "./authorization";
import { ChromiumRuntime } from "./chromium-runtime";
import { ControlViewService } from "./control-view";
import { BunCommandServer, HttpCommandEndpoint, type CommandServerHandle } from "./http-command-endpoint";
import { LeaseService } from "./leases";
import { LocalCommandTransport } from "./local-command-transport";
import { LocalControlPlaneStateFile } from "./local-state-file";
import { createPairedFront } from "./paired-front";
import { ensurePrivateDirectory } from "./private-files";
import { ChromiumSpaceRuntimeManager, type ChromiumRuntimeFactory } from "./space-runtime-manager";
import { SpaceRegistry } from "./spaces";
import { StandaloneSpaceControl } from "./standalone-space-control";
import { fenceRestoredSpaces } from "./standalone-server";
import { InMemoryStore } from "./store";
import {
  isOwnAddress, tailscaleAddress, tailscaleWhois, type TailscaleCaller
} from "./tailscale";
import { TaskRegistry } from "./tasks";

const TEAM_ID = "own-team";
const LEASE_TTL_MS = 24 * 60 * 60 * 1_000;
/** How many ports after the first are tried when the machine has none yet. */
const PORT_ATTEMPTS = 20;
/** Opening a slow page or starting a browser outlasts Bun's 10 seconds. */
const LONG_REQUEST_SECONDS = 75;
/** How long a shutdown waits for the last save of a Space's tabs. */
const SHUTDOWN_SAVE_TIMEOUT_MS = 3_000;

/** Where the machine stands with its address, as of one check. */
export type MachineAddressState =
  | { status: "listening"; host: string; port: number }
  | { status: "waiting_for_address" }
  | { status: "address_check_failed" }
  | { status: "port_in_use"; port: number };

export interface PairedControlPlaneConfig {
  /** For example `~/.local/state/cloudchromium-machine`; made private to this user. */
  stateDirectory: string;
  /** The installed CloudChromium. */
  chromeBinary: string;
  /** Program version, shown by `GET /machine`. */
  version?: string;
  /** Whether that version is no longer safe to use; `GET /machine` then says so. */
  updateRequired?: () => boolean;
  /** `codeId` is the one `createPairingCode` gave for the code that was used. */
  onPaired?: (device: PairedDevice, codeId: number) => void;
  onRemoved?: (deviceId: string) => void;
  /** After every check of the address; the log gets a line only when the state changes. */
  onAddressChecked?: (state: MachineAddressState) => void;
  log?: (entry: Record<string, unknown>) => void;
  /** What a compiled program runs as the browser's guardian. */
  guardianCommand?: readonly string[];
  startupTimeoutMs?: number;

  // For tests only. These are arguments and never environment variables, so
  // that no setting of a running service can turn the checks off.
  machineName?: string;
  /** First port tried while the machine has none; 0 picks any free one. */
  port?: number;
  listenAddress?: () => string | undefined | Promise<string | undefined>;
  addressCheckMs?: number;
  lookupCaller?: (address: string) => Promise<TailscaleCaller | undefined>;
  isOwnAddress?: (address: string) => boolean;
  operatorToken?: string;
  nowMs?: () => number;
  runtimeFactory?: ChromiumRuntimeFactory;
  noSandbox?: boolean;
  shutdownSaveTimeoutMs?: number;
}

export interface PairedControlPlane {
  readonly machineId: string;
  readonly name: string;
  /** Where browsers reach the machine now; undefined while there is no address. */
  address(): { host: string; port: number } | undefined;
  /** The port the machine keeps; undefined until it first listened. */
  keptPort(): number | undefined;
  /** Follows an address change without waiting for the next regular check. */
  checkAddress(): Promise<void>;
  /** A code for one new browser, with the link to paste. */
  createPairingCode(): { id: number; code: string; link: string; expiresAtMs: number };
  cancelPairingCode(code: string): boolean;
  devices(): PairedDevice[];
  removeDevice(deviceId: string): { removed: boolean; persisted: boolean };
  stop(): Promise<void>;
}

export async function createPairedControlPlane(config: PairedControlPlaneConfig): Promise<PairedControlPlane> {
  const directory = resolve(config.stateDirectory);
  ensurePrivateDirectory(directory);
  const statePath = join(directory, "state.json");
  // One writer for the whole folder: the key, the paired browsers and the state.
  const stateFile = await LocalControlPlaneStateFile.acquire(statePath);
  let runtimeManager: ChromiumSpaceRuntimeManager | undefined;
  try {
    return await start(config, directory, stateFile, (manager) => { runtimeManager = manager; });
  } catch (error) {
    await runtimeManager?.stop().catch(() => undefined);
    await stateFile.close();
    throw error;
  }
}

async function start(
  config: PairedControlPlaneConfig,
  directory: string,
  stateFile: LocalControlPlaneStateFile,
  started: (manager: ChromiumSpaceRuntimeManager) => void
): Promise<PairedControlPlane> {
  const nowMs = config.nowMs ?? Date.now;
  const log = config.log ?? ((entry: Record<string, unknown>) => console.log(JSON.stringify(entry)));
  const identityPath = join(directory, "machine.json");
  let identity = loadIdentity(identityPath, join(directory, "state.json"), config.machineName ?? hostname());
  const { machineId, name } = identity;
  const pairing = PairingStore.open({ path: join(directory, "devices.json"), machineId, nowMs });
  const provider = new PairedSessionProvider(pairing, machineId, nowMs);

  const principal = { subjectId: provider.subjectId, teamId: TEAM_ID };
  const store = new InMemoryStore();
  const spaces = new SpaceRegistry();
  const authorization = new SpaceAuthorizationService(spaces);
  const tasks = new TaskRegistry(store);
  const leases = new LeaseService(store, authorization);
  const tabCheckpoints = await stateFile.loadTabCheckpoints();
  if ((await stateFile.persistence.load()).spaces.length > 0) {
    await stateFile.persistence.restoreInto(spaces, authorization, store);
    if (spaces.snapshot().some((space) => space.ownerId !== principal.subjectId || space.teamId !== TEAM_ID)) {
      throw new Error("paired_state_belongs_to_another_machine");
    }
    fenceRestoredSpaces({ spaces, store, tasks }, LEASE_TTL_MS, nowMs());
  }
  const save = async () => { await stateFile.saveFrom(spaces, authorization, store); };
  await save();

  const extraArguments = await pairedBrowserArguments(config.chromeBinary);
  const manager = new ChromiumSpaceRuntimeManager({
    runtime: {
      executablePath: config.chromeBinary,
      headless: true,
      noSandbox: config.noSandbox ?? false,
      viewportWidth: 1_280,
      viewportHeight: 800,
      startupTimeoutMs: config.startupTimeoutMs ?? 30_000,
      initialPageId: "page-1",
      // Never a port: another account on this computer could take over the browser.
      devToolsPipe: true,
      clearProfileSingletons: true,
      ownProcessGroup: true,
      // A page must not write into this person's home folder.
      denyDownloads: true,
      extraArguments,
      ...(config.guardianCommand === undefined ? {} : { guardianCommand: config.guardianCommand })
    },
    userDataRoot: join(directory, "profiles"),
    defaultProfileRef: "profile-none",
    restoredTabCheckpoints: tabCheckpoints.spaces,
    onTabCheckpointChanged: async (checkpoint) => {
      tabCheckpoints.spaces[checkpoint.spaceId] = checkpoint;
      await stateFile.saveTabCheckpoints(tabCheckpoints);
    }
  }, loggedLaunch(config.runtimeFactory ?? ((runtime) => ChromiumRuntime.launch(runtime)), log));
  started(manager);
  leases.onChange((lease) => manager.releaseViewerInput(
    lease.spaceId, lease.expiresAtMs > nowMs() ? lease.epoch : undefined));

  const spaceControl = new StandaloneSpaceControl(spaces, authorization, leases, manager, principal, {
    nowMs,
    leaseTtlMs: LEASE_TTL_MS,
    workerLocation: "cloud",
    allowSpaceCreation: true,
    onRuntimeInterrupted: (spaceId) => { tasks.interruptForRestart(spaceId); },
    onRuntimeExited: (spaceId, exitCode) => {
      log({ service: "cloudchromium-machine", status: "browser_exited", spaceId, exitCode });
    },
    onStateChanged: save
  });
  const profileSpace = (profileId: string): { spaceId: string } => {
    const profileRef = "profile-" + profileId;
    const existing = spaces.snapshot().find((space) =>
      space.profileRef === profileRef && space.deletionState === "active");
    return { spaceId: existing?.id ?? spaceControl.create(undefined, profileRef).spaceId };
  };

  const gateway = new ProductGateway(provider, new SpaceAclService(authorization), leases, manager, nowMs, {
    memberships: authorization,
    leaseTtlMs: LEASE_TTL_MS,
    tasks,
    owner: principal,
    persist: save,
    controlViews: new ControlViewService({ leases, views: store.controlViews, tasks, nowMs }),
    setRuntime: (id, action, assertAuthority, actor) => spaceControl.setRuntime(id, action, assertAuthority, actor),
    profileSpace,
    boundedMemory: true
  });
  provider.bind(gateway);

  // The server asks for no token when it has none, so it gets one that nobody else has.
  const operatorToken = config.operatorToken ?? randomBytes(32).toString("base64url");
  const endpoint = new HttpCommandEndpoint(new LocalCommandTransport(leases, principal, {
    tasks, nativeRuntime: manager, nowMs, boundedMemory: true
  }));

  let listener: { host: string; port: number; handle: CommandServerHandle } | undefined;
  let servedHost = "";
  const front = createPairedFront({
    info: () => ({
      machineId, name, version: config.version ?? "0.0.0",
      protocol: MACHINE_PROTOCOL, viewerProtocol: MACHINE_VIEWER_PROTOCOL,
      ...(config.updateRequired?.() ? { updateRequired: true } : {})
    }),
    servedHost: () => servedHost,
    store: pairing,
    provider,
    operatorToken,
    lookupCaller: config.lookupCaller ?? tailscaleWhois,
    isOwnAddress: config.isOwnAddress ?? isOwnAddress,
    nowMs,
    onPaired: config.onPaired,
    onRemoved: config.onRemoved
  });

  const listen = (host: string): void => {
    // Never every address: that would include the home network and the internet.
    if (!/^\d{1,3}(\.\d{1,3}){3}$/.test(host) || host === "0.0.0.0") {
      throw new Error("paired_listen_address_invalid");
    }
    const first = config.port ?? MACHINE_DEFAULT_PORT;
    // Once a port was used it is kept: browsers remember it.
    const ports = identity.port !== undefined ? [identity.port]
      : first === 0 ? [0] : Array.from({ length: PORT_ATTEMPTS }, (_, index) => first + index);
    for (const port of ports) {
      let handle: CommandServerHandle;
      try {
        handle = new BunCommandServer(endpoint, {
          authentication: { token: operatorToken },
          hostname: host,
          port,
          productGateway: gateway,
          tls: { key: identity.privateKey, cert: identity.certificate },
          beforeRouting: front,
          longRequestTimeoutSeconds: LONG_REQUEST_SECONDS,
          maxRequestBodyBytes: 2 * 1_048_576
        }).start();
      } catch (error) {
        if ((error as { code?: unknown }).code === "EADDRINUSE") continue;
        throw error;
      }
      const actual = Number(handle.url.port || 443);
      servedHost = host + ":" + actual;
      listener = { host, port: actual, handle };
      if (identity.port === undefined) {
        identity = { ...identity, port: actual };
        writeMachineIdentity(identityPath, identity);
      }
      return report({ status: "listening", host, port: actual });
    }
    report({ status: "port_in_use", port: ports[0]! });
  };

  // The check repeats every few seconds; only a change is worth a line in the log.
  let reported = "";
  const report = (state: MachineAddressState): void => {
    const line = JSON.stringify(state);
    if (line !== reported) {
      reported = line;
      log({ service: "cloudchromium-machine", ...state });
    }
    try {
      config.onAddressChecked?.(state);
    } catch {
      console.error("paired_listener_failed");
    }
  };

  let stopped = false;
  let checking: Promise<void> = Promise.resolve();
  /** Only the listener is closed and opened again; Spaces, sessions and pages go on. */
  const checkAddress = (): Promise<void> => {
    checking = checking.then(async () => {
      if (stopped) return;
      const host = await (config.listenAddress ?? tailscaleAddress)();
      if (stopped) return;
      if (listener !== undefined && listener.host === host) {
        return report({ status: "listening", host: listener.host, port: listener.port });
      }
      if (listener !== undefined) {
        const old = listener;
        listener = undefined;
        await old.handle.stop();
        log({ service: "cloudchromium-machine", status: "address_gone", host: old.host });
      }
      if (host !== undefined) listen(host);
      else report({ status: "waiting_for_address" });
    }).catch(() => {
      // Tailscale did not answer, or the address cannot be used yet. The next check tries again.
      report({ status: "address_check_failed" });
    });
    return checking;
  };
  await checkAddress();
  const timer = setInterval(() => void checkAddress(), config.addressCheckMs ?? 5_000);

  return {
    machineId,
    name,
    address: () => listener === undefined ? undefined : { host: listener.host, port: listener.port },
    keptPort: () => identity.port,
    checkAddress,
    createPairingCode: () => {
      if (listener === undefined) throw new Error("machine_not_listening");
      const { id, code, expiresAtMs } = pairing.createCode();
      return {
        id,
        code: formatPairingCode(code),
        link: formatPairingLink({ host: listener.host, port: listener.port, code, machineId }),
        expiresAtMs
      };
    },
    cancelPairingCode: (code) => pairing.cancelCode(code),
    devices: () => pairing.devices(),
    removeDevice: (deviceId) => {
      const result = provider.removeDevice(deviceId);
      if (result.removed) config.onRemoved?.(deviceId);
      return result;
    },
    stop: async () => {
      if (stopped) return;
      stopped = true;
      clearInterval(timer);
      await checking;
      const failures: unknown[] = [];
      const attempt = async (step: () => unknown) => {
        try {
          await step();
        } catch (error) {
          failures.push(error);
        }
      };
      await attempt(() => listener?.handle.stop());
      listener = undefined;
      // Nobody can receive a result any more, so no command is worth waiting for.
      manager.abandonCommands(config.shutdownSaveTimeoutMs ?? SHUTDOWN_SAVE_TIMEOUT_MS);
      await Promise.all(spaceControl.list().filter((entry) => entry.runtimeState === "running")
        .map((space) => attempt(() => spaceControl.setRuntime(space.spaceId, "stop"))));
      await attempt(() => manager.stop());
      await attempt(save);
      await attempt(() => stateFile.close());
      if (failures.length > 0) throw new AggregateError(failures, "Paired machine shutdown was incomplete");
    }
  };
}

/** Says on this computer why a browser did not start; the paired browser only hears that it did not. */
function loggedLaunch(
  launch: ChromiumRuntimeFactory, log: (entry: Record<string, unknown>) => void
): ChromiumRuntimeFactory {
  return async (runtime) => {
    try {
      return await launch(runtime);
    } catch (error) {
      log({
        service: "cloudchromium-machine", status: "browser_start_failed",
        spaceId: runtime.eventScope?.spaceId, reason: startFailureReason(error)
      });
      throw error;
    }
  };
}

/** Only the worker's own codes: another message could name a page or a path. */
function startFailureReason(error: unknown): string {
  const { message, code } = (error ?? {}) as { message?: unknown; code?: unknown };
  if (typeof message === "string" && /^chromium_[a-z0-9_]+$/.test(message)) return message;
  if (code === "DEADLINE_EXCEEDED") return "chromium_devtools_timeout";
  return typeof code === "string" && /^E[A-Z]+$/.test(code) ? code : "unknown";
}

/** `devices.json` and what goes with it, for a computer whose service is not running. */
export interface StoppedMachine {
  readonly machineId: string;
  readonly name: string;
  readonly pairing: PairingStore;
}

/**
 * Lists or removes browsers while the service is stopped, so that a lost laptop
 * can be removed at any time. Holds the folder's lock, so it fails while a
 * service runs. Undefined when this computer was never set up.
 */
export async function withStoppedMachine<T>(
  stateDirectory: string, run: (machine: StoppedMachine) => T
): Promise<T | undefined> {
  const directory = resolve(stateDirectory);
  if (!existsSync(join(directory, "machine.json"))) return undefined;
  ensurePrivateDirectory(directory);
  const stateFile = await LocalControlPlaneStateFile.acquire(join(directory, "state.json"));
  try {
    const identity = readMachineIdentity(join(directory, "machine.json"));
    if (identity === undefined) return undefined;
    const { machineId, name } = identity;
    return run({
      machineId, name, pairing: PairingStore.open({ path: join(directory, "devices.json"), machineId })
    });
  } finally {
    await stateFile.close();
  }
}

/** A new key would lock every paired browser out of the saved state, so it is never made silently. */
function loadIdentity(path: string, statePath: string, computerName: string): MachineIdentity {
  const name = sanitizeMachineName(computerName) || "Linux computer";
  const saved = readMachineIdentity(path);
  if (saved !== undefined) {
    // The machine is called what the computer is called now.
    if (saved.name === name) return saved;
    const renamed = { ...saved, name };
    writeMachineIdentity(path, renamed);
    return renamed;
  }
  if (existsSync(statePath)) {
    throw new Error(
      "machine_identity_missing: restore " + path + " from a copy, or reset this machine by moving " +
      statePath + " and the devices.json beside it away"
    );
  }
  const identity = generateMachineIdentity(name);
  writeMachineIdentity(path, identity);
  return identity;
}

/** Settings of the other modes. A paired machine has none of them and refuses to start with one. */
const REFUSED_SETTINGS = [
  "CLOUD_CHROME_LAUNCHER_ORIGIN", "CLOUD_CHROME_SANDBOX_ID", "CLOUD_CHROME_SANDBOX_SECRET",
  "CLOUD_CHROME_SANDBOX_SECRET_FILE",
  "CLOUD_CHROME_AUTH_DATABASE_URL", "CLOUD_CHROME_AUTH_SECRET", "CLOUD_CHROME_PUBLIC_ORIGIN",
  "CLOUD_CHROME_OIDC_ISSUER", "CLOUD_CHROME_OIDC_CLIENT_ID", "CLOUD_CHROME_OIDC_REDIRECT_URI",
  "CLOUD_CHROME_NATIVE_BRIDGE_TOKEN", "CLOUD_CHROME_NATIVE_BRIDGE_TOKEN_FILE",
  "CLOUD_CHROME_REMOTE_DESTINATION_ENDPOINT", "CLOUD_CHROME_REMOTE_DESTINATION_BEARER_TOKEN",
  "CLOUD_CHROME_REMOTE_DESTINATION_SPACE_ID", "CLOUD_CHROME_REMOTE_DESTINATION_EPOCH",
  "CLOUD_CHROME_REMOTE_DESTINATION_RUNTIME_GENERATION",
  "CLOUD_CHROME_NO_SANDBOX", "CLOUD_CHROME_AUTH_TOKEN", "CLOUD_CHROME_CONTROL_HOST",
  "CLOUD_CHROME_CONTROL_PORT", "CLOUD_CHROME_PRINCIPAL_ID", "CLOUD_CHROME_PREVIOUS_PRINCIPAL_ID"
] as const;

export function pairedConfigFromEnvironment(
  environment: Record<string, string | undefined>
): PairedControlPlaneConfig {
  const refused = REFUSED_SETTINGS.filter((setting) => environment[setting] !== undefined);
  if (refused.length > 0) {
    throw new Error("paired_mode_refuses_settings: " + refused.join(", "));
  }
  const chromeBinary = environment.CLOUD_CHROME_CHROME_BINARY;
  if (!chromeBinary) throw new Error("paired_mode_requires_CLOUD_CHROME_CHROME_BINARY");
  return { stateDirectory: pairedStateDirectory(environment), chromeBinary };
}

/** `~/.local/state/cloudchromium-machine`, or under `XDG_STATE_HOME`. */
export function pairedStateDirectory(environment: Record<string, string | undefined>): string {
  // The XDG rules say to ignore a relative path.
  const stateHome = environment.XDG_STATE_HOME?.startsWith("/") ? environment.XDG_STATE_HOME
    : environment.HOME ? join(environment.HOME, ".local", "state") : undefined;
  if (!stateHome) throw new Error("paired_mode_requires_HOME");
  return join(stateHome, "cloudchromium-machine");
}
