import { bindProfileDirectory } from "./profile-binding";
import type { ChromiumTransferTabs } from "./chromium-transfer";
import { ContractErrorException, type CommandEnvelope } from "@cloud-chrome/contracts";
import { chmod, lstat, mkdir, realpath } from "node:fs/promises";
import { isAbsolute, relative, resolve, sep } from "node:path";
import {
  ChromiumRuntime,
  type ChromiumRuntimeConfig
} from "./chromium-runtime";
import type {
  ActionObserver,
  CommandArtifact,
  NativeCommandRuntime,
  NativeCommandResult,
  RecordingDescriptor
} from "./local-command-transport";
import type { SpaceRecord } from "./spaces";
import { sanitizeTabCheckpoint, type SpaceTabCheckpoint } from "./tab-checkpoints";

export interface ManagedChromiumRuntime extends NativeCommandRuntime {
  readonly userDataDir: string;
  /** Absent when DevTools runs over pipes. */
  readonly cdpPort?: number;
  readonly exited?: Promise<number>;
  captureTabCheckpoint?(
    spaceId: string, runtimeGeneration: number, profileRef: string
  ): Promise<SpaceTabCheckpoint>;
  onNavigation?(listener: () => void): () => void;
  releaseViewerInput?(leaseEpoch?: number): void;
}

/** Tabs are saved after navigations at most this often. */
const NAVIGATION_CHECKPOINT_INTERVAL_MS = 2_000;

export type ChromiumRuntimeFactory = (
  config: ChromiumRuntimeConfig
) => Promise<ManagedChromiumRuntime>;

export interface ChromiumSpaceRuntimeManagerConfig {
  runtime: Omit<ChromiumRuntimeConfig, "userDataDir" | "cdpPort" | "artifactNamespace" | "eventScope">;
  userDataRoot?: string;
  singleUserDataDir?: string;
  defaultProfileRef: string;
  restoredTabCheckpoints?: Readonly<Record<string, SpaceTabCheckpoint>>;
  onTabCheckpointChanged?(checkpoint: SpaceTabCheckpoint): Promise<void> | void;
}

export interface SpaceRuntimeStatus {
  state: "running" | "stopped";
  runtimeId?: string;
  generation: number;
  profileRef: string;
  cdpPort?: number;
}

interface RuntimeEntry {
  runtime: ManagedChromiumRuntime;
  generation: number;
  profileRef: string;
  checkpointTimer?: ReturnType<typeof setTimeout>;
  checkpointedAt?: number;
  /** The browser is gone by itself; there is nothing left to save. */
  exited?: boolean;
  /** The last save took too long: what it still reads comes from a closing browser. */
  sealed?: boolean;
}

interface PendingRuntime {
  generation: number;
  promise: Promise<ManagedChromiumRuntime>;
}

/** Owns one Chromium process and one exclusive profile directory per Space. */
export class ChromiumSpaceRuntimeManager implements NativeCommandRuntime {
  private readonly runtimes = new Map<string, RuntimeEntry>();
  private readonly starting = new Map<string, PendingRuntime>();
  private readonly profileOwners = new Map<string, string>();
  /**
   * Commands wait in lines. Each page has its own, so that a page that hangs
   * holds up only itself. What changes which tabs there are waits in the
   * Space's line. The tab list is read and changed by one at a time.
   */
  private readonly lineTails = new Map<string, Promise<void>>();
  /** Per Space, the transfer or stop that whatever arrives now waits for. */
  private readonly exclusiveTails = new Map<string, Promise<void>>();
  /** A save of the tabs that has not started reading them yet. */
  private readonly queuedSaves = new Map<RuntimeEntry, Promise<void>>();
  private readonly stoppingSpaces = new Set<string>();
  private readonly stopOperations = new Map<string, Promise<void>>();
  private readonly tabCheckpoints = new Map<string, SpaceTabCheckpoint>();
  private closed = false;
  private abandonSaveTimeoutMs: number | undefined;
  private shutdownPromise: Promise<void> | undefined;
  private unexpectedExitHandler:
    | ((spaceId: string, generation: number, exitCode: number) => void)
    | undefined;

  constructor(
    private readonly config: ChromiumSpaceRuntimeManagerConfig,
    private readonly launchRuntime: ChromiumRuntimeFactory = (runtimeConfig) =>
      ChromiumRuntime.launch(runtimeConfig)
  ) {
    for (const [spaceId, checkpoint] of Object.entries(config.restoredTabCheckpoints ?? {})) {
      this.tabCheckpoints.set(spaceId, checkpoint);
    }
    if (config.userDataRoot === undefined && config.singleUserDataDir === undefined) {
      throw new Error("chromium_user_data_root_required");
    }
    if (config.userDataRoot !== undefined && config.singleUserDataDir !== undefined) {
      throw new Error("chromium_user_data_root_and_dir_are_mutually_exclusive");
    }
    if (config.userDataRoot !== undefined && !isAbsolute(config.userDataRoot)) {
      throw new Error("chromium_user_data_root_must_be_absolute");
    }
    if (config.singleUserDataDir !== undefined && !isAbsolute(config.singleUserDataDir)) {
      throw new Error("chromium_user_data_dir_must_be_absolute");
    }
  }

  setUnexpectedExitHandler(
    handler: (spaceId: string, generation: number, exitCode: number) => void
  ): void {
    this.unexpectedExitHandler = handler;
  }

  async open(space: SpaceRecord): Promise<ManagedChromiumRuntime> {
    if (space.runtimeHost === "native-client") {
      throw new ContractErrorException("NOT_AUTHORIZED", "The local browser owns this Space profile");
    }
    if (this.closed) {
      throw new ContractErrorException("RUNTIME_REPLACED", "The runtime manager is stopping");
    }
    if (this.stoppingSpaces.has(space.id)) {
      throw new ContractErrorException("RUNTIME_REPLACED", "The Space runtime is stopping");
    }

    const active = this.runtimes.get(space.id);
    if (active !== undefined) {
      if (active.generation === space.runtimeGeneration) {
        return active.runtime;
      }
      await this.stopSpace(space.id);
      return this.open(space);
    }

    const pending = this.starting.get(space.id);
    if (pending !== undefined) {
      if (pending.generation === space.runtimeGeneration) {
        return pending.promise;
      }
      await pending.promise.catch(() => undefined);
      return this.open(space);
    }

    const owner = this.profileOwners.get(space.profileRef);
    if (owner !== undefined && owner !== space.id) {
      throw new ContractErrorException(
        "RUNTIME_REPLACED",
        "A profile directory is already assigned to another Space"
      );
    }
    const checkpoint = this.tabCheckpoints.get(space.id);
    if (checkpoint !== undefined && (checkpoint.profileRef !== space.profileRef ||
      checkpoint.runtimeGeneration > space.runtimeGeneration)) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Tab checkpoint is bound to another profile or future runtime");
    }
    this.profileOwners.set(space.profileRef, space.id);
    const launch = this.launchSpace(space).then((runtime) => {
      const entry = { runtime, generation: space.runtimeGeneration, profileRef: space.profileRef };
      this.runtimes.set(space.id, entry);
      this.observeExit(space.id, entry);
      this.observeNavigation(space.id, entry);
      return runtime;
    }).finally(() => {
      const current = this.starting.get(space.id);
      if (current?.promise === launch) {
        this.starting.delete(space.id);
      }
    });
    this.starting.set(space.id, {
      generation: space.runtimeGeneration,
      promise: launch
    });
    return launch;
  }

  /**
   * For a shutdown where nobody is left to hear an answer: from now on a stop
   * does not wait for the commands under way, which end with the browser, and
   * gives the save of the tabs this long.
   */
  abandonCommands(saveTimeoutMs: number): void {
    this.abandonSaveTimeoutMs = saveTimeoutMs;
  }

  async stopSpace(spaceId: string): Promise<void> {
    const existing = this.stopOperations.get(spaceId);
    if (existing !== undefined) {
      return existing;
    }
    this.stoppingSpaces.add(spaceId);
    const operation = Promise.resolve()
      .then(() => this.stopSpaceAfterStart(spaceId))
      .finally(() => {
        this.stoppingSpaces.delete(spaceId);
        this.stopOperations.delete(spaceId);
      });
    this.stopOperations.set(spaceId, operation);
    return operation;
  }

  async stop(): Promise<void> {
    if (this.shutdownPromise !== undefined) {
      return this.shutdownPromise;
    }
    this.closed = true;
    this.shutdownPromise = Promise.resolve().then(async () => {
      await Promise.allSettled(
        [...this.starting.values()].map(({ promise }) => promise)
      );
      const spaceIds = new Set([
        ...this.runtimes.keys(),
        ...this.starting.keys(),
        ...this.stopOperations.keys()
      ]);
      const results = await Promise.allSettled(
        [...spaceIds].map((spaceId) => this.stopSpace(spaceId))
      );
      const failures = results.flatMap((result) =>
        result.status === "rejected" ? [result.reason] : []
      );
      if (failures.length > 0) {
        throw new AggregateError(failures, "One or more Chromium processes failed to stop");
      }
    });
    return this.shutdownPromise;
  }

  get(spaceId: string): ManagedChromiumRuntime | undefined {
    return this.runtimes.get(spaceId)?.runtime;
  }

  status(space: SpaceRecord): SpaceRuntimeStatus {
    const entry = this.runtimes.get(space.id);
    if (
      entry === undefined ||
      entry.generation !== space.runtimeGeneration ||
      this.stoppingSpaces.has(space.id)
    ) {
      return {
        state: "stopped",
        generation: space.runtimeGeneration,
        profileRef: space.profileRef
      };
    }
    return {
      state: "running",
      runtimeId: space.id + ":" + entry.generation,
      generation: entry.generation,
      profileRef: space.profileRef,
      cdpPort: entry.runtime.cdpPort
    };
  }

  async apply(
    command: CommandEnvelope,
    assertAuthority?: () => void,
    observer?: ActionObserver
  ): Promise<NativeCommandResult> {
    const applyToCurrentRuntime = async (save: (entry: RuntimeEntry) => Promise<void>) => {
      if (this.stoppingSpaces.has(command.spaceId)) {
        throw new ContractErrorException("RUNTIME_REPLACED", "The Space runtime is stopping");
      }
      const entry = this.runtimes.get(command.spaceId);
      if (entry === undefined || entry.generation !== command.expectedRuntimeGeneration) {
        throw new ContractErrorException(
          "RUNTIME_REPLACED",
          "The Space has no runtime for this generation"
        );
      }
      const fence = () => {
        if (this.stoppingSpaces.has(command.spaceId) || this.runtimes.get(command.spaceId) !== entry) {
          throw new ContractErrorException("RUNTIME_REPLACED", "The Space runtime changed");
        }
        assertAuthority?.();
      };
      fence();
      const result = await entry.runtime.apply(
        command, assertAuthority === undefined ? undefined : fence, observer);
      if (!skipsCheckpoint(command) && this.config.onTabCheckpointChanged !== undefined &&
        entry.runtime.captureTabCheckpoint !== undefined) {
        try {
          await save(entry);
        } catch {
          console.error("standalone_tab_checkpoint_save_failed");
          if (!isReadOnlyCommand(command.method)) {
            throw new ContractErrorException(
              "OUTCOME_UNKNOWN",
              "The command may have applied, but its tab checkpoint was not saved"
            );
          }
        }
      }
      return result;
    };
    const { spaceId, pageId } = command;
    const persist = (entry: RuntimeEntry) => this.persistTabCheckpoint(spaceId, entry);
    // A modal can block the action that triggered it. Only the fenced event
    // read and dialog responses may bypass that in-flight action's line, with
    // the viewer's own traffic: state long polls, input (ordered per page),
    // sizing, and stopping a load that is what holds the line.
    if (command.method === "browser.events.read" || command.method === "page.dialog.accept" ||
      command.method === "page.dialog.dismiss" || skipsCheckpoint(command)) {
      return applyToCurrentRuntime(persist);
    }
    // Closing a page does not wait behind what hangs on it.
    if (pageId === undefined || command.method === "page.close" || command.method === "page.activate") {
      return this.onTabs(spaceId, () => applyToCurrentRuntime(persist));
    }
    return this.onPage(spaceId, pageId, () =>
      applyToCurrentRuntime((entry) => this.saveTabs(spaceId, entry)));
  }

  async withTransferRuntime<T>(
    spaceId: string,
    generation: number,
    operation: (tabs: ChromiumTransferTabs) => Promise<T>
  ): Promise<T> {
    return this.withSpaceOperation(spaceId, async () => {
      const entry = this.runtimes.get(spaceId);
      if (this.stoppingSpaces.has(spaceId) || entry?.generation !== generation) {
        throw new ContractErrorException("RUNTIME_REPLACED", "Transfer runtime is unavailable");
      }
      const tabs = entry.runtime as ManagedChromiumRuntime & Partial<ChromiumTransferTabs>;
      if (!tabs.allocateTransferTab || !tabs.openTransferTab ||
        !tabs.transferSourceTab || !tabs.closeTransferSource) {
        throw new ContractErrorException("INVALID_ARGUMENT", "Runtime has no transfer tab adapter");
      }
      return operation(tabs as ManagedChromiumRuntime & ChromiumTransferTabs);
    });
  }

  async withTransferRuntimes<T>(
    source: { spaceId: string; generation: number },
    destination: { spaceId: string; generation: number },
    operation: (source: ChromiumTransferTabs, destination: ChromiumTransferTabs) => Promise<T>
  ): Promise<T> {
    if (source.spaceId === destination.spaceId) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Transfer requires two different Spaces");
    }
    // Opposite-direction moves acquire the queues in the same order.
    if (source.spaceId < destination.spaceId) {
      return this.withTransferRuntime(source.spaceId, source.generation, (sourceTabs) =>
        this.withTransferRuntime(destination.spaceId, destination.generation, (destinationTabs) =>
          this.runTransferAndCheckpoint(source, destination, sourceTabs, destinationTabs, operation)));
    }
    return this.withTransferRuntime(destination.spaceId, destination.generation, (destinationTabs) =>
      this.withTransferRuntime(source.spaceId, source.generation, (sourceTabs) =>
        this.runTransferAndCheckpoint(source, destination, sourceTabs, destinationTabs, operation)));
  }

  artifactFor(requestId: string, spaceId?: string): CommandArtifact | undefined {
    if (spaceId !== undefined) {
      return this.runtimes.get(spaceId)?.runtime.artifactFor?.(requestId);
    }
    for (const { runtime } of this.runtimes.values()) {
      const artifact = runtime.artifactFor?.(requestId);
      if (artifact !== undefined) {
        return artifact;
      }
    }
    return undefined;
  }

  artifactById(artifactId: string): CommandArtifact | undefined {
    for (const { runtime } of this.runtimes.values()) {
      const artifact = runtime.artifactById?.(artifactId);
      if (artifact !== undefined) {
        return artifact;
      }
    }
    return undefined;
  }

  recordingFor(requestId: string, spaceId?: string): RecordingDescriptor | undefined {
    if (spaceId !== undefined) {
      return this.runtimes.get(spaceId)?.runtime.recordingFor?.(requestId);
    }
    for (const { runtime } of this.runtimes.values()) {
      const recording = runtime.recordingFor?.(requestId);
      if (recording !== undefined) {
        return recording;
      }
    }
    return undefined;
  }

  async openMjpegStream(
    spaceId: string,
    pageId: string,
    expectedRuntimeGeneration: number
  ): Promise<ReadableStream<Uint8Array> | undefined> {
    return this.onPage(spaceId, pageId, async () => {
      const entry = this.runtimes.get(spaceId);
      if (
        entry === undefined ||
        this.stoppingSpaces.has(spaceId) ||
        entry.generation !== expectedRuntimeGeneration
      ) {
        return undefined;
      }
      return entry.runtime.openMjpegStream?.(spaceId, pageId, expectedRuntimeGeneration);
    });
  }

  async openJpegFrameStream(
    spaceId: string,
    pageId: string,
    expectedRuntimeGeneration: number
  ): Promise<ReadableStream<Uint8Array> | undefined> {
    return this.onPage(spaceId, pageId, async () => {
      const entry = this.runtimes.get(spaceId);
      if (
        entry === undefined ||
        this.stoppingSpaces.has(spaceId) ||
        entry.generation !== expectedRuntimeGeneration
      ) {
        return undefined;
      }
      return entry.runtime.openJpegFrameStream?.(
        spaceId,
        pageId,
        expectedRuntimeGeneration
      );
    });
  }

  async openTaggedJpegFrameStream(
    spaceId: string,
    pageId: string,
    expectedRuntimeGeneration: number
  ): Promise<ReadableStream<Uint8Array> | undefined> {
    return this.onPage(spaceId, pageId, async () => {
      const entry = this.runtimes.get(spaceId);
      if (entry?.generation !== expectedRuntimeGeneration || this.stoppingSpaces.has(spaceId)) {
        return undefined;
      }
      const isCurrent = () => this.runtimes.get(spaceId) === entry && !this.stoppingSpaces.has(spaceId);
      return entry.runtime.openTaggedJpegFrameStream?.(
        spaceId, pageId, expectedRuntimeGeneration,
        async (capture) => {
          if (!isCurrent()) return undefined;
          const frame = await capture();
          return isCurrent() ? frame : undefined;
        }
      );
    });
  }

  /**
   * A lease changed hands: whatever its former holder still pressed is let go.
   * Without `leaseEpoch` the lease ended, and nobody may hold anything.
   */
  releaseViewerInput(spaceId: string, leaseEpoch?: number): void {
    this.runtimes.get(spaceId)?.runtime.releaseViewerInput?.(leaseEpoch);
  }

  runtimeGenerationFor(spaceId: string): number | undefined {
    if (this.stoppingSpaces.has(spaceId)) {
      return undefined;
    }
    return this.runtimes.get(spaceId)?.generation;
  }

  private async stopSpaceAfterStart(spaceId: string): Promise<void> {
    const pending = this.starting.get(spaceId);
    if (pending !== undefined) {
      await pending.promise.catch(() => undefined);
    }
    const close = async () => {
      const entry = this.runtimes.get(spaceId);
      if (entry === undefined) {
        return;
      }
      clearTimeout(entry.checkpointTimer);
      if (!entry.exited && this.config.onTabCheckpointChanged !== undefined &&
        entry.runtime.captureTabCheckpoint !== undefined) {
        await this.saveBeforeStop(spaceId, entry);
      }
      await entry.runtime.stop?.();
      if (this.runtimes.get(spaceId) === entry) {
        this.runtimes.delete(spaceId);
      }
    };
    await (this.abandonSaveTimeoutMs === undefined ? this.withSpaceOperation(spaceId, close) : close());
  }

  private async saveBeforeStop(spaceId: string, entry: RuntimeEntry): Promise<void> {
    const save = this.persistTabCheckpoint(spaceId, entry, true).catch(() => {
      console.error("standalone_tab_checkpoint_save_before_stop_failed");
    });
    const limitMs = this.abandonSaveTimeoutMs;
    if (limitMs === undefined) {
      return save;
    }
    let timer: ReturnType<typeof setTimeout> | undefined;
    await Promise.race([save, new Promise<void>((resolve) => {
      timer = setTimeout(() => {
        entry.sealed = true;
        console.error("standalone_tab_checkpoint_save_before_stop_timed_out");
        resolve();
      }, limitMs);
    })]);
    clearTimeout(timer);
  }

  /** A transfer or a stop: nothing else of the Space runs beside it. */
  private async withSpaceOperation<T>(spaceId: string, operation: () => Promise<T>): Promise<T> {
    const before = this.exclusiveTails.get(spaceId);
    let release!: () => void;
    const gate = new Promise<void>((resolveGate) => {
      release = resolveGate;
    });
    const tail = before === undefined ? gate : before.then(() => gate);
    this.exclusiveTails.set(spaceId, tail);
    const lines = [...this.lineTails]
      .filter(([key]) => key === spaceId || key.startsWith(spaceId + "\npage\n"))
      .map(([, line]) => line);
    try {
      await before;
      await Promise.all(lines);
      return await this.holdingTabs(spaceId, operation);
    } finally {
      release();
      if (this.exclusiveTails.get(spaceId) === tail) {
        this.exclusiveTails.delete(spaceId);
      }
    }
  }

  private onPage<T>(spaceId: string, pageId: string, operation: () => Promise<T>): Promise<T> {
    return this.inLine(spaceId, spaceId + "\npage\n" + pageId, operation);
  }

  private onTabs<T>(spaceId: string, operation: () => Promise<T>): Promise<T> {
    return this.inLine(spaceId, spaceId, () => this.holdingTabs(spaceId, operation));
  }

  private inLine<T>(spaceId: string, line: string, operation: () => Promise<T>): Promise<T> {
    // What arrived before a transfer or stop does not wait for it.
    const exclusive = this.exclusiveTails.get(spaceId);
    return this.queued(line, async () => {
      await exclusive;
      return operation();
    });
  }

  /** Held only while the tab list is read or changed, never while waiting. */
  private holdingTabs<T>(spaceId: string, operation: () => Promise<T>): Promise<T> {
    return this.queued(spaceId + "\ntabs", operation);
  }

  /** Saves the tabs. Commands that end while one save waits share the next. */
  private saveTabs(spaceId: string, entry: RuntimeEntry): Promise<void> {
    let save = this.queuedSaves.get(entry);
    if (save === undefined) {
      save = this.holdingTabs(spaceId, async () => {
        // Not before it is in the map, which a later command must not share.
        await null;
        this.queuedSaves.delete(entry);
        await this.persistTabCheckpoint(spaceId, entry);
      });
      this.queuedSaves.set(entry, save);
    }
    return save;
  }

  private async queued<T>(key: string, operation: () => Promise<T>): Promise<T> {
    const previous = this.lineTails.get(key);
    let release!: () => void;
    const gate = new Promise<void>((resolveGate) => {
      release = resolveGate;
    });
    const tail = previous === undefined ? gate : previous.then(() => gate);
    this.lineTails.set(key, tail);
    try {
      await previous;
      return await operation();
    } finally {
      release();
      if (this.lineTails.get(key) === tail) {
        this.lineTails.delete(key);
      }
    }
  }

  private async launchSpace(space: SpaceRecord): Promise<ManagedChromiumRuntime> {
    try {
      const userDataDir = await this.resolveUserDataDir(space);
      await bindProfileDirectory(userDataDir, space);
      return await this.launchRuntime({
        ...this.config.runtime,
        userDataDir,
        cdpPort: 0,
        artifactNamespace: space.id,
        eventScope: { spaceId: space.id, runtimeGeneration: space.runtimeGeneration },
        restoreTabs: this.tabCheckpoints.get(space.id)
      });
    } catch (error) {
      if (this.profileOwners.get(space.profileRef) === space.id) {
        this.profileOwners.delete(space.profileRef);
      }
      throw error;
    }
  }

  private async persistTabCheckpoint(
    spaceId: string, entry: RuntimeEntry, allowStopping = false
  ): Promise<void> {
    if (this.runtimes.get(spaceId) !== entry || (!allowStopping && this.stoppingSpaces.has(spaceId))) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Tab checkpoint runtime was replaced");
    }
    const captured = await entry.runtime.captureTabCheckpoint!(spaceId, entry.generation, entry.profileRef);
    const checkpoint = sanitizeTabCheckpoint(captured);
    if (entry.sealed || this.runtimes.get(spaceId) !== entry ||
      (!allowStopping && this.stoppingSpaces.has(spaceId))) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Tab checkpoint runtime was replaced");
    }
    this.tabCheckpoints.set(spaceId, checkpoint);
    await this.config.onTabCheckpointChanged?.(checkpoint);
  }

  private async runTransferAndCheckpoint<T>(
    source: { spaceId: string; generation: number },
    destination: { spaceId: string; generation: number },
    sourceTabs: ChromiumTransferTabs,
    destinationTabs: ChromiumTransferTabs,
    operation: (source: ChromiumTransferTabs, destination: ChromiumTransferTabs) => Promise<T>
  ): Promise<T> {
    const result = await operation(sourceTabs, destinationTabs);
    if (this.config.onTabCheckpointChanged === undefined) {
      return result;
    }
    try {
      const sourceEntry = this.runtimes.get(source.spaceId);
      const destinationEntry = this.runtimes.get(destination.spaceId);
      if (sourceEntry?.generation !== source.generation ||
        destinationEntry?.generation !== destination.generation) {
        throw new ContractErrorException("RUNTIME_REPLACED", "Transfer checkpoint runtime was replaced");
      }
      await Promise.all([
        sourceEntry.runtime.captureTabCheckpoint === undefined
          ? Promise.resolve()
          : this.persistTabCheckpoint(source.spaceId, sourceEntry),
        destinationEntry.runtime.captureTabCheckpoint === undefined
          ? Promise.resolve()
          : this.persistTabCheckpoint(destination.spaceId, destinationEntry)
      ]);
      return result;
    } catch {
      throw new ContractErrorException(
        "OUTCOME_UNKNOWN",
        "The transfer may have applied, but its tab checkpoints were not saved"
      );
    }
  }

  private observeNavigation(spaceId: string, entry: RuntimeEntry): void {
    if (this.config.onTabCheckpointChanged === undefined || entry.runtime.captureTabCheckpoint === undefined) {
      return;
    }
    entry.runtime.onNavigation?.(() => {
      if (entry.checkpointTimer !== undefined) return;
      const wait = Math.max(0, (entry.checkpointedAt ?? 0) + NAVIGATION_CHECKPOINT_INTERVAL_MS - performance.now());
      entry.checkpointTimer = setTimeout(() => {
        entry.checkpointTimer = undefined;
        entry.checkpointedAt = performance.now();
        void this.onTabs(spaceId, async () => {
          if (this.runtimes.get(spaceId) === entry && !this.stoppingSpaces.has(spaceId)) {
            await this.persistTabCheckpoint(spaceId, entry);
          }
        }).catch(() => console.error("standalone_tab_checkpoint_save_failed"));
      }, wait);
    });
  }

  private observeExit(spaceId: string, entry: RuntimeEntry): void {
    if (entry.runtime.exited === undefined) {
      return;
    }
    void entry.runtime.exited.then((exitCode) => {
      entry.exited = true;
      if (
        this.runtimes.get(spaceId) !== entry ||
        this.stoppingSpaces.has(spaceId)
      ) {
        return;
      }
      this.notifyUnexpectedExit(spaceId, entry, exitCode);
      void this.stopSpace(spaceId).catch((error: unknown) => {
        console.error("unexpected_chromium_runtime_cleanup_failed", error);
      });
    }, () => {
      entry.exited = true;
      if (this.runtimes.get(spaceId) === entry && !this.stoppingSpaces.has(spaceId)) {
        this.notifyUnexpectedExit(spaceId, entry, -1);
        void this.stopSpace(spaceId).catch((error: unknown) => {
          console.error("unexpected_chromium_runtime_cleanup_failed", error);
        });
      }
    });
  }

  private notifyUnexpectedExit(
    spaceId: string,
    entry: RuntimeEntry,
    exitCode: number
  ): void {
    try {
      this.unexpectedExitHandler?.(spaceId, entry.generation, exitCode);
    } catch (error) {
      console.error("standalone_chromium_exit_reconciliation_failed", error);
    }
  }

  private async resolveUserDataDir(space: SpaceRecord): Promise<string> {
    if (!/^[A-Za-z0-9._-]+$/.test(space.profileRef)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Space profile reference is invalid");
    }

    if (this.config.userDataRoot === undefined) {
      if (
        space.profileRef !== this.config.defaultProfileRef ||
        this.config.singleUserDataDir === undefined
      ) {
        throw new ContractErrorException(
          "INVALID_ARGUMENT",
          "Multiple Spaces require CLOUD_CHROME_USER_DATA_ROOT"
        );
      }
      const directDirectory = resolve(this.config.singleUserDataDir);
      await mkdir(directDirectory, { recursive: true, mode: 0o700 });
      const directMetadata = await lstat(directDirectory);
      if (directMetadata.isSymbolicLink() || !directMetadata.isDirectory()) {
        throw new ContractErrorException(
          "INVALID_ARGUMENT",
          "Configured profile path must be a real directory"
        );
      }
      ensureOwnedByCurrentUser(directMetadata, "Configured profile directory must belong to the server user");
      const canonicalDirectory = await realpath(directDirectory);
      await chmod(canonicalDirectory, 0o700);
      return canonicalDirectory;
    }

    const configuredRoot = resolve(this.config.userDataRoot);
    await mkdir(configuredRoot, { recursive: true, mode: 0o700 });
    const root = await realpath(configuredRoot);
    const rootMetadata = await lstat(root);
    ensureOwnedByCurrentUser(rootMetadata, "CLOUD_CHROME_USER_DATA_ROOT must belong to the server user");
    if ((rootMetadata.mode & 0o077) !== 0) {
      throw new ContractErrorException(
        "INVALID_ARGUMENT",
        "CLOUD_CHROME_USER_DATA_ROOT must not be accessible by other users"
      );
    }
    const profileDirectory = resolve(root, space.profileRef);
    if (!isWithin(root, profileDirectory)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Space profile escapes its root");
    }
    try {
      const existing = await lstat(profileDirectory);
      if (existing.isSymbolicLink() || !existing.isDirectory()) {
        throw new ContractErrorException(
          "INVALID_ARGUMENT",
          "Space profile path must be a real directory"
        );
      }
      ensureOwnedByCurrentUser(existing, "Space profile directory must belong to the server user");
    } catch (error) {
      if (!isNodeError(error, "ENOENT")) {
        throw error;
      }
    }
    await mkdir(profileDirectory, { recursive: true, mode: 0o700 });
    const canonicalDirectory = await realpath(profileDirectory);
    if (!isWithin(root, canonicalDirectory)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Space profile escapes its root");
    }
    const canonicalMetadata = await lstat(canonicalDirectory);
    ensureOwnedByCurrentUser(canonicalMetadata, "Space profile directory must belong to the server user");
    await chmod(canonicalDirectory, 0o700);
    return canonicalDirectory;
  }
}

function ensureOwnedByCurrentUser(
  metadata: { uid: number },
  message: string
): void {
  if (typeof process.getuid !== "function" || metadata.uid !== process.getuid()) {
    throw new ContractErrorException("INVALID_ARGUMENT", message);
  }
}

function isWithin(root: string, candidate: string): boolean {
  const pathFromRoot = relative(root, candidate);
  return pathFromRoot.length > 0 &&
    pathFromRoot !== ".." &&
    !pathFromRoot.startsWith(".." + sep) &&
    !isAbsolute(pathFromRoot);
}

/**
 * Viewer traffic that runs beside the Space queue, where a save could race a
 * queued one. The navigations it causes are saved on their own.
 */
function skipsCheckpoint(command: CommandEnvelope): boolean {
  return command.method === "page.viewer_state" || command.method === "page.viewer_resize" ||
    command.method === "page.viewer_dialog" ||
    (command.method === "page.viewer_navigate" && param(command, "action") === "stop") ||
    (command.method === "page.viewer_input" && param(command, "type") === "events");
}

function param(command: CommandEnvelope, name: string): unknown {
  return (command.params as Record<string, unknown> | undefined)?.[name];
}

function isReadOnlyCommand(method: string): boolean {
  return method === "pages.list" || method === "page.snapshot" || method === "page.screenshot" ||
    method === "page.element_snapshot" ||
    method === "page.frame_snapshot" || method === "browser.events.read" ||
    method === "page.wait_for" || method === "page.dom_snapshot";
}

function isNodeError(error: unknown, code: string): boolean {
  return typeof error === "object" && error !== null && "code" in error && error.code === code;
}
