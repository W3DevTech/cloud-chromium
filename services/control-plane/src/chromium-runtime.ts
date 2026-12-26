import type { ChromiumTransferTabs, TransferEffectFence } from "./chromium-transfer";
import type { ActionObserver } from "./local-command-transport";
import { TransferOutcomeUnknownError, type TransferSourceTab } from "./transfers";
import { ChromiumFileUpload } from "./chromium-file-upload";
import { downloadPageFile } from "./chromium-file-download";
import { ChromiumPageEvents, type ChromiumEventScope } from "./chromium-page-events";
import { ChromiumElementCommands } from "./chromium-element-commands";
import { ChromiumFrameRefs } from "./chromium-frame-refs";
import type { SpaceTabCheckpoint, TabCheckpointPage } from "./tab-checkpoints";
import {
  ContractErrorException,
  type AccessibilitySnapshot,
  type AccessibilitySnapshotNode,
  VIEWER_MAX_STATE_WAIT_MS,
  VIEWER_PROTOCOL,
  type CommandEnvelope,
  type TransferRecord,
  type PageSummary
} from "@cloud-chrome/contracts";
import { chmod, mkdir, mkdtemp, open, readFile, rmdir, unlink } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { launchGuardedChromium } from "./posix-chromium-launcher";
import type { Readable, Writable } from "node:stream";
import { framePhaseTimingEnabled, recordFramePhaseEvent } from "./frame-phase-timing";
import {
  documentJpegSize, encodeDocumentJpeg, ViewerFrameSamplers, type ViewerCaptureScheduler,
  type ViewerFrameKind
} from "./viewer-frame-scope";
import {
  hasPointerEvents, openGesture, parseViewerInputEvents, ViewerPageInput, type CdpSend
} from "./viewer-input";
import { viewerFocusProbe, viewerHistoryWindow, ViewerPageState } from "./viewer-state";

/** The largest frame the worker renders; a bigger page gets a lower scale. */
const VIEWER_MAX_PIXELS = 9_200_000;
const VIEWER_TITLE_CHECK_MS = 500;
/** How long a page may take to answer before it counts as one that hangs. */
const ATTACH_WAIT_MS = 3_000;
const SELECTED_WAIT_MS = 1_000;
/** The longest a timer can wait. Closing the page or the browser ends it. */
const UNTIL_CLOSED_MS = 2 ** 31 - 1;

export interface ChromiumRuntimeConfig {
  executablePath: string;
  userDataDir: string;
  profileDirectory?: string;
  cdpPort: number;
  /**
   * Reach DevTools over two pipes instead of a port, so that no other account on
   * a shared computer can take over the browser. `cdpPort` is then unused.
   */
  devToolsPipe?: boolean;
  /** See `GuardedChromiumOptions.guardianCommand`. */
  guardianCommand?: readonly string[];
  /** See `GuardedChromiumOptions.clearProfileSingletons`. */
  clearProfileSingletons?: boolean;
  /** See `GuardedChromiumOptions.ownProcessGroup`. */
  ownProcessGroup?: boolean;
  /**
   * Save no file that a page starts to download. Without this the browser writes
   * them to the Downloads folder of whoever runs it. `page.file_download` and
   * `page.viewer_file_download` read in the page and are not affected.
   */
  denyDownloads?: boolean;
  /** More switches for the browser. */
  extraArguments?: readonly string[];
  headless: boolean;
  noSandbox: boolean;
  viewportWidth: number;
  viewportHeight: number;
  startupTimeoutMs: number;
  artifactNamespace?: string;
  eventScope?: ChromiumEventScope;
  initialPageId?: string;
  restoreTabs?: SpaceTabCheckpoint;
}

export interface ChromiumArtifact {
  contentType: string;
  data: Uint8Array;
  fileName: string;
}

export interface ChromiumRecordingDescriptor {
  recordingId: string;
  format: "mp4" | "webm";
  contentType: string;
  status: "recording" | "completed";
  startedAtMs: number;
  stoppedAtMs?: number;
  artifactId?: string;
  bytes?: number;
}

export interface ChromiumRuntimeResult {
  eventCursor?: number;
  result?: unknown;
}

interface ChromiumProcess {
  devToolsPipe?: { input: Writable; output: Readable };
  kill(signal?: string): void;
  stdin?: ChromiumProcessStdin;
  exited?: Promise<number>;
}

interface ChromiumProcessStdin {
  write(data: Uint8Array): number | Promise<number>;
  end(): void | Promise<void>;
}

interface BunRuntime {
  spawn(
    command: readonly string[],
    options?: Record<string, unknown>
  ): ChromiumProcess;
  file(path: string): { arrayBuffer(): Promise<ArrayBuffer> };
}

interface CdpMessage {
  id?: number;
  method?: string;
  params?: Record<string, unknown>;
  sessionId?: string;
  result?: Record<string, unknown>;
  error?: { code?: number; message?: string };
}

class CdpProtocolError extends Error {
  constructor(readonly protocolCode: number | undefined, message: string) {
    super(message);
  }
}

export interface CdpSocket {
  addEventListener(
    type: string,
    listener: (event: { data?: unknown }) => void
  ): void;
  send(data: string): void;
  close(): void;
}

interface CdpVersion {
  webSocketDebuggerUrl?: string;
}

interface CdpPendingReply {
  resolve: (message: CdpMessage) => void;
  reject: (error: Error) => void;
  timeout: ReturnType<typeof setTimeout>;
  sessionId?: string;
}

type CdpEventObserver = (message: CdpMessage) => void;

const MAX_ACCESSIBILITY_SNAPSHOT_NODES = 200;
const MAX_ACCESSIBILITY_SNAPSHOT_DEPTH = 12;
const MAX_ACCESSIBILITY_SNAPSHOT_NAME_LENGTH = 256;
const MAX_ACCESSIBILITY_TREE_SCAN_NODES = 4096;

interface FrameStreamSink {
  pageId: string;
  format: "jpeg" | "mjpeg";
  controller: ReadableStreamDefaultController<Uint8Array>;
}

interface ActiveRecording {
  descriptor: ChromiumRecordingDescriptor;
  pageId: string;
  sink: FfmpegRecordingSink;
  timer?: ReturnType<typeof setTimeout>;
}

interface ChromiumPageTarget {
  pageId: string;
  targetId: string;
  sessionId: string;
  url: string;
  title: string;
  documentGeneration: number;
  loaderId?: string;
  mainFrameId?: string;
  loading?: boolean;
  viewportRevision?: number;
  viewerSize?: { width: number; height: number };
  deviceScaleFactor?: number;
  viewer: ViewerPageState;
  input: ViewerPageInput;
  openerPageId?: string;
  focusEmulated?: boolean;
  /** Last pointer position, in CSS pixels, for the cursor shape. */
  pointer?: { x: number; y: number };
  viewerCaptureContext?: { frameId: string; loaderId: string; executionContextId: number };
  /** Transfer fencing also counts same-document URL changes. */
  transferNavigationGeneration?: number;
  lifecycleState: "open" | "closed";
  closeCleanup?: Promise<void>;
  /** The question whether the page is the selected one, while it has no answer. */
  selectedCheck?: { answer: Promise<boolean | undefined>; untilMs: number };
  screencastStarted: boolean;
}

interface CdpTargetInfo extends Record<string, unknown> {
  targetId?: string;
  type?: string;
  url?: string;
  title?: string;
}

/**
 * Linux-first real Chromium runtime used by the standalone control-plane.
 *
 * The runtime deliberately owns one browser target and one user-data directory
 * per process. Authorization and lease checks remain in LocalCommandTransport;
 * this class only translates already-authorized commands to CDP.
 */
export class ChromiumRuntime implements ChromiumTransferTabs {
  private readonly viewerFrameSamplers = new ViewerFrameSamplers();
  private readonly fileUploads = new ChromiumFileUpload();
  private readonly frameRefs = new ChromiumFrameRefs();
  private readonly elements = new ChromiumElementCommands();
  private readonly pageEvents: ChromiumPageEvents;
  private readonly attachingPages = new Map<string, Promise<ChromiumPageTarget>>();
  private readonly transferAllocations = new Map<string, Promise<string>>();
  private readonly transferNavigations = new Map<string, { pageId: string; started: boolean; loaderId?: string; readyGeneration?: number }>();
  private readonly artifacts = new Map<string, ChromiumArtifact>();
  private readonly recordingRequests = new Map<string, ChromiumRecordingDescriptor>();
  private readonly recordingPageIds = new Map<string, string>();
  private readonly activeRecordings = new Map<string, ActiveRecording>();
  private readonly recordingFinishes = new Map<string, Promise<ChromiumRecordingDescriptor>>();
  private readonly streamSinks = new Set<FrameStreamSink>();
  private readonly pages = new Map<string, ChromiumPageTarget>();
  private readonly pageIdsByTarget = new Map<string, string>();
  private readonly pageIdsBySession = new Map<string, string>();
  private documentIdentityMethodMissing = false;
  private readonly eventUnsubscribe: () => void;
  private nextRecordingId = 1;
  private nextPageNumber = 1;
  private readonly creatingTargets = new Set<Promise<unknown>>();
  private readonly ownTargets = new Set<string>();
  private readonly navigationListeners = new Set<() => void>();
  private activePageId: string | undefined;
  private stopPromise: Promise<void> | undefined;
  private constructor(
    private readonly config: ChromiumRuntimeConfig,
    private readonly process: ChromiumProcess,
    private readonly connection: CdpConnection,
    initialPage: ChromiumPageTarget
  ) {
    this.pageEvents = new ChromiumPageEvents(config.eventScope);
    this.activePageId = initialPage.pageId;
    this.pages.set(initialPage.pageId, initialPage);
    const initialPageNumber = /^page-([1-9][0-9]*)$/.exec(initialPage.pageId);
    if (initialPageNumber !== null) {
      this.nextPageNumber = Number(initialPageNumber[1]) + 1;
    }
    this.pageIdsByTarget.set(initialPage.targetId, initialPage.pageId);
    this.pageIdsBySession.set(initialPage.sessionId, initialPage.pageId);
    this.eventUnsubscribe = connection.observe((message) => this.handleEvent(message));
  }

  static async launch(config: ChromiumRuntimeConfig): Promise<ChromiumRuntime> {
    validateConfig(config);
    const userDataDir = config.userDataDir;
    await mkdir(userDataDir, { recursive: true, mode: 0o700 });
    const guarded = process.platform === "linux" || process.platform === "darwin";
    if (!guarded && config.cdpPort === 0) {
      await unlink(join(userDataDir, "DevToolsActivePort")).catch((error: unknown) => {
        if (!isNodeError(error, "ENOENT")) {
          throw error;
        }
      });
    }

    const command = chromiumArguments({ ...config, userDataDir });
    if (config.devToolsPipe && process.platform !== "linux") {
      throw new Error("chromium_devtools_pipe_requires_linux");
    }
    const browserProcess: ChromiumProcess = guarded
      ? await launchGuardedChromium(userDataDir, config.cdpPort === 0, command, config.startupTimeoutMs, {
        devToolsPipe: config.devToolsPipe,
        guardianCommand: config.guardianCommand,
        clearProfileSingletons: config.clearProfileSingletons,
        ownProcessGroup: config.ownProcessGroup
      })
      : bunRuntime().spawn(command, {
        stdin: "ignore",
        stdout: "ignore",
        stderr: "ignore"
      });

    try {
      const { connection, port } = config.devToolsPipe
        ? { connection: await connectOverPipe(browserProcess, config.startupTimeoutMs), port: 0 }
        : await connectOverPort(userDataDir, config, browserProcess);
      if (config.denyDownloads) {
        // Before any page is opened or restored. It holds as long as this connection.
        await connection.send("Browser.setDownloadBehavior", { behavior: "deny" });
      }
      const targets = await connection.send("Target.getTargets", {});
      const targetInfos = Array.isArray(targets.result?.targetInfos)
        ? (targets.result!.targetInfos as CdpTargetInfo[]).filter((value) =>
          value.type === "page" && typeof value.targetId === "string")
        : [];
      const remaining = [...targetInfos];
      const assignments: Array<{ info: CdpTargetInfo; pageId: string }> = [];
      const checkpoint = config.restoreTabs;
      if (checkpoint !== undefined && checkpoint.pages.length > 0) {
        for (const saved of checkpoint.pages) {
          const matchIndex = remaining.findIndex((candidate) => candidate.url === saved.url);
          const info = matchIndex >= 0
            ? remaining.splice(matchIndex, 1)[0]
            : await createPageTarget(connection, saved.url);
          assignments.push({ info, pageId: saved.pageId });
        }
        const blankIndex = remaining.findIndex((candidate) => candidate.url === "about:blank");
        if (blankIndex >= 0 && remaining.length === 1 &&
          !checkpoint.pages.some((candidate) => candidate.url === "about:blank")) {
          const [startupBlank] = remaining.splice(blankIndex, 1);
          await connection.send("Target.closeTarget", { targetId: startupBlank.targetId });
        }
        for (const info of remaining) {
          assignments.push({ info, pageId: "" });
        }
      } else if (checkpoint !== undefined) {
        const blank = remaining.find((candidate) => candidate.url === "about:blank");
        const info = blank ?? await createPageTarget(connection, "about:blank");
        if (blank !== undefined) {
          remaining.splice(remaining.indexOf(blank), 1);
        }
        assignments.push({ info, pageId: "page-" + checkpoint.nextPageNumber });
        for (const extra of remaining) {
          assignments.push({ info: extra, pageId: "" });
        }
      } else {
        const existingPage = remaining.shift();
        const info = existingPage ?? await createPageTarget(connection, "about:blank");
        assignments.push({ info, pageId: config.initialPageId ?? "page-1" });
        for (const extra of remaining) {
          assignments.push({ info: extra, pageId: "" });
        }
      }
      const initialAssignment = assignments.shift();
      if (initialAssignment === undefined) {
        throw new Error("chromium_initial_page_missing");
      }
      const targetId = requireString(initialAssignment.info.targetId, "targetId");
      const attached = await connection.send("Target.attachToTarget", {
        targetId,
        flatten: true
      });
      const sessionId = requireString(attached.result?.sessionId, "sessionId");

      const enabling = enablePage(connection, sessionId);
      const identity = await answerWithin(enabling, ATTACH_WAIT_MS);

      const initialPage: ChromiumPageTarget = {
        pageId: initialAssignment.pageId || config.initialPageId || "page-1",
        targetId,
        sessionId,
        url: typeof initialAssignment.info.url === "string" ? initialAssignment.info.url : "about:blank",
        title: typeof initialAssignment.info.title === "string" ? initialAssignment.info.title : "",
        documentGeneration: 0,
        ...identity,
        viewer: new ViewerPageState(),
        input: new ViewerPageInput(),
        lifecycleState: "open",
        screencastStarted: false
      };
      const runtime = new ChromiumRuntime(
        { ...config, userDataDir, cdpPort: port },
        browserProcess,
        connection,
        initialPage
      );
      if (identity === undefined) runtime.identifyLate(initialPage, enabling);
      if (checkpoint !== undefined) {
        runtime.nextPageNumber = checkpoint.nextPageNumber + (checkpoint.pages.length === 0 ? 1 : 0);
      }
      for (const assignment of assignments) {
        await runtime.attachPageTarget(assignment.info, assignment.pageId || undefined);
      }
      if (checkpoint?.activePageId !== null && checkpoint?.activePageId !== undefined) {
        const activePage = [...runtime.pages.values()].find((candidate) =>
          candidate.pageId === checkpoint.activePageId
        );
        if (activePage !== undefined) {
          await connection.send("Target.activateTarget", { targetId: activePage.targetId });
          runtime.activePageId = activePage.pageId;
        }
      }
      await connection.send("Target.setDiscoverTargets", { discover: true });
      return runtime;
    } catch (error) {
      await stopChromiumProcess(browserProcess);
      throw error;
    }
  }

  get userDataDir(): string {
    return this.config.userDataDir;
  }

  /** Undefined when DevTools runs over pipes: then there is no port at all. */
  get cdpPort(): number | undefined {
    return this.config.devToolsPipe ? undefined : this.config.cdpPort;
  }

  get exited(): Promise<number> | undefined {
    return this.process.exited;
  }

  get target(): string {
    return this.pages.values().next().value?.targetId ?? "";
  }

  async captureTabCheckpoint(
    spaceId: string, runtimeGeneration: number, profileRef: string
  ): Promise<SpaceTabCheckpoint> {
    const listing = await this.listPages(spaceId, runtimeGeneration);
    return {
      spaceId,
      profileRef,
      runtimeGeneration,
      pages: listing.pages.map((page): TabCheckpointPage => ({
        pageId: page.pageId, url: page.url, title: page.title
      })),
      activePageId: listing.activePageId,
      nextPageNumber: this.nextPageNumber
    };
  }

  allocateTransferTab(transferId: string, fence: TransferEffectFence): Promise<string> {
    fence();
    const existing = this.transferAllocations.get(transferId);
    if (existing !== undefined) {
      return existing;
    }
    // Remember even a rejected allocation: a lost CDP reply must never create
    // another target. Recovery after process loss is deliberately unsupported.
    const allocation = (async () => {
      try {
        fence();
        const created = await this.createTarget("about:blank");
        const targetId = requireString(created.result?.targetId, "created targetId");
        const page = await this.attachPageTarget({ targetId, type: "page", url: "about:blank" });
        this.transferNavigations.set(transferId, { pageId: page.pageId, started: false });
        return page.pageId;
      } catch {
        throw new TransferOutcomeUnknownError("transfer_destination_allocation_unknown");
      }
    })();
    this.transferAllocations.set(transferId, allocation);
    return allocation;
  }

  async openTransferTab(transfer: TransferRecord, fence: TransferEffectFence): Promise<void> {
    const navigation = this.transferNavigations.get(transfer.transferId);
    if (navigation === undefined || navigation.pageId !== transfer.destinationTabId) {
      throw new ContractErrorException("REF_STALE", "Transfer destination identity is stale");
    }
    const page = this.requireOpenPage(navigation.pageId);
    if (!navigation.started) {
      fence();
      navigation.started = true;
      let reply: CdpMessage;
      try {
        reply = await this.connection.send("Page.navigate", { url: transfer.url }, page.sessionId);
      } catch {
        throw new TransferOutcomeUnknownError("transfer_destination_navigation_unknown");
      }
      if (typeof reply.result?.errorText === "string" || reply.result?.isDownload === true) {
        throw new Error("transfer_destination_navigation_failed");
      }
      navigation.loaderId = typeof reply.result?.loaderId === "string" ? reply.result.loaderId : undefined;
    }
    if (navigation.loaderId === undefined) {
      throw new TransferOutcomeUnknownError("transfer_destination_loader_unknown");
    }
    const deadline = Date.now() + 10_000;
    while (Date.now() < deadline) {
      fence();
      this.requireOpenPage(navigation.pageId);
      const generation = page.documentGeneration + (page.transferNavigationGeneration ?? 0);
      if (navigation.readyGeneration !== undefined && navigation.readyGeneration !== generation) {
        throw new ContractErrorException("REF_STALE", "Transfer destination navigated after readiness");
      }
      let reply: CdpMessage;
      try {
        reply = await this.connection.send("Runtime.evaluate", {
          expression: `document.readyState === "complete" && location.href !== "chrome-error://chromewebdata/" &&
            (location.href !== "about:blank" || ${JSON.stringify(transfer.url)} === "about:blank")`,
          returnByValue: true
        }, page.sessionId);
      } catch {
        throw new TransferOutcomeUnknownError("transfer_destination_readiness_unknown");
      }
      if (isRecord(reply.result?.result) && reply.result.result.value === true &&
        page.loaderId === navigation.loaderId) {
        fence();
        navigation.readyGeneration = page.documentGeneration + (page.transferNavigationGeneration ?? 0);
        return;
      }
      await new Promise((resolve) => setTimeout(resolve, 25));
    }
    throw new TransferOutcomeUnknownError("transfer_destination_readiness_timeout");
  }

  async transferDestinationReadiness(
    transfer: TransferRecord,
    fence: TransferEffectFence
  ): Promise<{ destinationTabGeneration: number; destinationUrl: string }> {
    fence();
    const navigation = this.transferNavigations.get(transfer.transferId);
    if (navigation === undefined || navigation.pageId !== transfer.destinationTabId ||
        navigation.readyGeneration === undefined) {
      throw new ContractErrorException("REF_STALE", "Transfer destination has no readiness snapshot");
    }
    const page = this.requireOpenPage(navigation.pageId);
    const generation = page.documentGeneration + (page.transferNavigationGeneration ?? 0);
    if (navigation.readyGeneration !== generation || page.loaderId !== navigation.loaderId) {
      throw new ContractErrorException("REF_STALE", "Transfer destination changed after readiness");
    }
    return { destinationTabGeneration: generation, destinationUrl: page.url };
  }

  async transferSourceTab(transfer: Pick<TransferRecord,
    "sourceSpaceId" | "sourceRuntimeGeneration" | "sourcePageId">): Promise<TransferSourceTab | undefined> {
    await this.listPages(transfer.sourceSpaceId, transfer.sourceRuntimeGeneration);
    const page = transfer.sourcePageId === undefined ? undefined : this.pages.get(transfer.sourcePageId);
    if (page === undefined) {
      return undefined;
    }
    const documentIdentity = await this.browserDocumentIdentity(page.targetId);
    return {
      spaceId: transfer.sourceSpaceId,
      pageId: page.pageId,
      runtimeGeneration: transfer.sourceRuntimeGeneration,
      tabGeneration: page.documentGeneration + (page.transferNavigationGeneration ?? 0),
      ...(documentIdentity === undefined ? {} : { documentIdentity }),
      lifecycleState: page.lifecycleState
    };
  }

  async closeTransferSource(transfer: TransferRecord, fence: TransferEffectFence): Promise<void> {
    fence();
    const source = await this.transferSourceTab(transfer);
    if (source === undefined || source.tabGeneration !== transfer.sourceTabGeneration) {
      throw new ContractErrorException("REF_STALE", "Transfer source changed before close");
    }
    if (transfer.sourceDocumentIdentity === undefined ||
      source.documentIdentity !== transfer.sourceDocumentIdentity) {
      throw new ContractErrorException("REF_STALE", "Atomic source document identity is unavailable or stale");
    }
    if (source.lifecycleState === "closed") {
      return;
    }
    const page = this.requireOpenPage(source.pageId);
    if ([...this.pages.values()].filter((candidate) => candidate.lifecycleState === "open").length <= 1) {
      // Keep the Space browser alive when moving its only tab. Opening in the
      // background preserves source selection until the conditional close.
      fence();
      const spare = await this.createTarget("about:blank", { background: true });
      const spareId = requireString(spare.result?.targetId, "source window placeholder");
      await this.attachPageTarget({ targetId: spareId, type: "page", url: "about:blank" });
    }
    // markPageClosed ends streams and recordings once the browser actually
    // removes the target. A refused close leaves the source viewer connected.
    fence();
    if (page.lifecycleState !== "open" ||
      page.documentGeneration + (page.transferNavigationGeneration ?? 0) !== transfer.sourceTabGeneration ||
      page.url !== transfer.url) {
      throw new ContractErrorException("REF_STALE", "Transfer source changed before close");
    }
    let reply: CdpMessage;
    try {
      reply = await this.connection.send("Target.closeTargetIfUnchanged", {
        targetId: page.targetId,
        expectedDocumentIdentity: transfer.sourceDocumentIdentity,
        expectedUrl: transfer.url
      });
    } catch {
      throw new TransferOutcomeUnknownError("transfer_source_close_unknown");
    }
    if (reply.result?.closed !== true) {
      throw new ContractErrorException("REF_STALE", "Browser refused to close the transfer source");
    }
    const closeDeadline = Date.now() + 10_000;
    while (Date.now() < closeDeadline) {
      fence();
      let targets: CdpMessage;
      try {
        targets = await this.connection.send("Target.getTargets", {});
      } catch {
        throw new TransferOutcomeUnknownError("transfer_source_close_status_unknown");
      }
      const targetInfos = Array.isArray(targets.result?.targetInfos)
        ? targets.result.targetInfos
        : undefined;
      if (targetInfos === undefined) {
        throw new TransferOutcomeUnknownError("transfer_source_close_status_unknown");
      }
      if (!targetInfos.some((target) => isRecord(target) && target.targetId === page.targetId)) {
        break;
      }
      await new Promise((resolve) => setTimeout(resolve, 25));
    }
    if (Date.now() >= closeDeadline) {
      throw new TransferOutcomeUnknownError("transfer_source_close_timeout");
    }
    try {
      await this.markPageClosed(page);
    } catch {
      throw new TransferOutcomeUnknownError("transfer_source_closed_cleanup_unknown");
    }
  }

  async apply(
    command: CommandEnvelope,
    assertAuthority?: () => void,
    observer?: ActionObserver
  ): Promise<ChromiumRuntimeResult> {
    if (command.method === "browser.events.read") {
      if (assertAuthority === undefined || this.config.eventScope?.spaceId !== command.spaceId ||
        this.config.eventScope.runtimeGeneration !== command.expectedRuntimeGeneration) {
        throw new ContractErrorException("NOT_AUTHORIZED", "Browser events require their current Space runtime");
      }
      assertAuthority();
      return { result: this.pageEvents.read(command.params) };
    }
    if (command.method === "pages.list") {
      return {
        result: await this.listPages(command.spaceId, command.expectedRuntimeGeneration)
      };
    }
    if (command.method === "pages.create") {
      const params = asRecord(command.params);
      const url = params.url === undefined ? "about:blank" : requireString(params.url, "url");
      const page = await this.createPage(url);
      return {
        result: {
          page: this.pageSummary(page, command.spaceId, command.expectedRuntimeGeneration)
        }
      };
    }
    if (command.pageId === undefined) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Page commands require pageId");
    }
    const page = this.requireOpenPage(command.pageId);
    if (
      command.expectedDocumentGeneration !== undefined &&
      command.expectedDocumentGeneration !== page.documentGeneration
    ) {
      throw new ContractErrorException("REF_STALE", "Page document generation is stale");
    }

    switch (command.method) {
      case "page.activate":
        await this.connection.send("Target.activateTarget", { targetId: page.targetId });
        this.activePageId = page.pageId;
        return {
          result: this.pageSummary(page, command.spaceId, command.expectedRuntimeGeneration)
        };
      case "page.close":
        return {
          result: await this.closePage(
            page,
            command.spaceId,
            command.expectedRuntimeGeneration
          )
        };
      case "page.goto":
        await this.navigate(command, page);
        return { result: this.pageSummary(page, command.spaceId, command.expectedRuntimeGeneration) };
      case "page.wait_for":
        await this.waitForCondition(command, page, assertAuthority);
        return {};
      case "page.click":
        await this.click(command, page, observer);
        return {};
      case "page.fill":
        await this.fill(command, page, observer);
        return {};
      case "page.element_snapshot":
      case "page.element_click":
      case "page.element_fill":
      case "page.element_select":
      case "page.element_press": {
        const { loaderId, mainFrameId, documentGeneration } = page;
        const fence = () => {
          if (assertAuthority === undefined) {
            throw new ContractErrorException("NOT_AUTHORIZED", "Element commands require a Space authority check");
          }
          assertAuthority();
          if (Date.now() >= command.deadlineMs) {
            throw new ContractErrorException("DEADLINE_EXCEEDED", "Element command deadline expired");
          }
          if (this.pages.get(page.pageId) !== page || page.lifecycleState !== "open" ||
            page.documentGeneration !== documentGeneration || page.loaderId !== loaderId ||
            page.mainFrameId !== mainFrameId || command.expectedDocumentGeneration !== documentGeneration) {
            throw new ContractErrorException("REF_STALE", "The element's document changed");
          }
        };
        fence();
        if (command.method === "page.element_snapshot") {
          const found = await this.elements.enumerate(this.connection, page, command, fence);
          const snapshot = await this.accessibilitySnapshot(command, page, assertAuthority);
          return {
            result: {
              page: this.pageSummary(page, command.spaceId, command.expectedRuntimeGeneration),
              snapshot, ...found
            }
          };
        }
        return this.elements.act(this.connection, page, command, fence, {
          observer, click: (x, y) => this.mouseClickAt(x, y, page.sessionId)
        });
      }
      case "page.frame_snapshot":
      case "page.frame_click":
      case "page.frame_fill": {
        const fence = () => {
          if (assertAuthority === undefined) {
            throw new ContractErrorException("NOT_AUTHORIZED", "Frame commands require a Space authority check");
          }
          assertAuthority();
          if (page.lifecycleState !== "open" || command.expectedDocumentGeneration !== page.documentGeneration) {
            throw new ContractErrorException("REF_STALE", "The top-level frame document changed");
          }
        };
        if (command.method === "page.frame_snapshot") {
          return { result: await this.frameRefs.snapshot(
            this.connection, page, command, fence
          ) };
        }
        await this.frameRefs.act(
          this.connection, page, command,
          fence, command.method === "page.frame_click" ? "click" : "fill"
        );
        return {};
      }
      case "page.dialog.accept":
      case "page.dialog.dismiss": {
        const fence = () => {
          if (assertAuthority === undefined) {
            throw new ContractErrorException("NOT_AUTHORIZED", "Dialog response requires a Space authority check");
          }
          assertAuthority();
          if (page.lifecycleState !== "open" || command.expectedDocumentGeneration !== page.documentGeneration) {
            throw new ContractErrorException("REF_STALE", "The browser dialog document changed");
          }
        };
        fence();
        await this.pageEvents.respond(
          page,
          command.method === "page.dialog.accept" ? "accept" : "dismiss",
          command.params,
          fence,
          (fields) => this.connection.send("Page.handleJavaScriptDialog", fields,
            page.sessionId, command.deadlineMs - Date.now())
        );
        return {};
      }
      case "page.file_upload":
      case "page.file_download": {
        const documentGeneration = command.expectedDocumentGeneration;
        const fence = () => {
          if (assertAuthority === undefined) {
            throw new ContractErrorException("NOT_AUTHORIZED", "File transfer requires a Space authority check");
          }
          assertAuthority();
          if (page.lifecycleState !== "open" || documentGeneration !== page.documentGeneration) {
            throw new ContractErrorException("REF_STALE", "The file transfer document changed");
          }
          if (Date.now() >= command.deadlineMs) {
            throw new ContractErrorException("DEADLINE_EXCEEDED", "File transfer deadline expired");
          }
        };
        const result = command.method === "page.file_upload"
          ? await this.fileUploads.choose(
            this.connection, page.sessionId, command.params, command.deadlineMs, fence
          )
          : await downloadPageFile(
            this.connection, page.sessionId, page.url, command.params, command.deadlineMs, fence
          );
        return { result };
      }
      case "page.screenshot":
        await this.captureScreenshot(command.requestId, page);
        return {};
      case "page.evaluate":
        await this.evaluate(command, page);
        return {};
      case "page.key_press":
        await this.keyPress(command, page);
        return {};
      case "page.mouse_click":
        await this.mouseClick(command, page, observer);
        return {};
      case "page.snapshot": {
        const snapshot = await this.accessibilitySnapshot(command, page, assertAuthority);
        return {
          result: {
            page: this.pageSummary(page, command.spaceId, command.expectedRuntimeGeneration),
            snapshot
          }
        };
      }
      case "page.stream":
        return {};
      case "page.viewer_state":
        return { result: await this.viewerState(command, page, assertAuthority) };
      case "page.viewer_navigate":
        await this.viewerNavigate(command, page, assertAuthority);
        this.viewerFrameSamplers.refresh(page.pageId);
        return {};
      case "page.viewer_input":
        if (asRecord(command.params).type === "events") {
          await this.viewerEvents(command, page, assertAuthority);
          return {};
        }
        await this.viewerInput(command, page, assertAuthority);
        this.viewerFrameSamplers.refresh(page.pageId);
        return {};
      case "page.viewer_dialog":
        await this.viewerDialog(command, page, assertAuthority);
        this.viewerFrameSamplers.refresh(page.pageId);
        return {};
      case "page.viewer_file_upload":
      case "page.viewer_file_download": {
        const params = asRecord(command.params);
        const fence = () => assertViewerEffect(command, page, params, assertAuthority);
        fence();
        const viewport = await this.viewerViewport(command, page);
        const point = {
          x: viewerCoordinate(params.x, "x") * viewport.width,
          y: viewerCoordinate(params.y, "y") * viewport.height
        };
        fence();
        if (command.method === "page.viewer_file_upload") {
          if (page.mainFrameId === undefined) {
            throw new ContractErrorException("REF_STALE", "The remote page frame is unavailable");
          }
          return { result: await this.fileUploads.choose(
            this.connection, page.sessionId, params, command.deadlineMs, fence,
            { ...point, frameId: page.mainFrameId }
          ) };
        }
        return { result: await downloadPageFile(
          this.connection, page.sessionId, page.url, params, command.deadlineMs, fence, point
        ) };
      }
      case "page.viewer_resize": {
        // In the input order, so a size never changes in the middle of a batch.
        const result = await page.input.run(() => this.viewerResize(command, page, assertAuthority));
        this.viewerFrameSamplers.refresh(page.pageId);
        return { result };
      }
      case "page.viewer_clipboard":
        return { result: await this.viewerClipboard(command, page, assertAuthority) };
      case "page.recording.start":
        await this.startRecording(command, page);
        return {};
      case "page.recording.stop":
        await this.stopRecording(command, page);
        return {};
      default:
        throw new ContractErrorException(
          "INVALID_ARGUMENT",
          "Unsupported real Chromium command method"
        );
    }
  }

  artifactFor(requestId: string): ChromiumArtifact | undefined {
    const artifact = this.artifacts.get(requestId);
    if (artifact === undefined) {
      return undefined;
    }
    return {
      ...artifact,
      data: artifact.data.slice()
    };
  }

  artifactById(artifactId: string): ChromiumArtifact | undefined {
    return this.artifactFor(artifactId);
  }

  recordingFor(requestId: string): ChromiumRecordingDescriptor | undefined {
    const descriptor = this.recordingRequests.get(requestId);
    return descriptor === undefined ? undefined : { ...descriptor };
  }

  async openMjpegStream(
    _spaceId: string,
    pageId: string,
    _expectedRuntimeGeneration: number
  ): Promise<ReadableStream<Uint8Array> | undefined> {
    return this.openFrameStream("mjpeg", pageId);
  }

  async openJpegFrameStream(
    _spaceId: string,
    pageId: string,
    _expectedRuntimeGeneration: number
  ): Promise<ReadableStream<Uint8Array> | undefined> {
    return this.openFrameStream("jpeg", pageId);
  }

  async openTaggedJpegFrameStream(
    _spaceId: string,
    pageId: string,
    _expectedRuntimeGeneration: number,
    scheduleCapture: ViewerCaptureScheduler = (capture) => capture()
  ): Promise<ReadableStream<Uint8Array> | undefined> {
    const page = this.pages.get(pageId);
    if (page?.lifecycleState !== "open" || this.stopPromise !== undefined) {
      return undefined;
    }
    return this.viewerFrameSamplers.open(pageId,
      (kind) => scheduleCapture(() => this.captureTaggedViewerFrame(page, kind)),
      () => (page.deviceScaleFactor ?? 1) > 1);
  }

  /** Called after a main frame commits or a page opens a tab, so open tabs can be saved. */
  onNavigation(listener: () => void): () => void {
    this.navigationListeners.add(listener);
    return () => { this.navigationListeners.delete(listener); };
  }

  /**
   * The lease changed: let go of input held under another epoch, or all of it
   * when no lease is left, and make long polls check their authority now.
   */
  releaseViewerInput(leaseEpoch?: number): void {
    for (const page of this.pages.values()) {
      page.viewer.wake();
      if (page.input.holding && page.input.epoch !== leaseEpoch) this.releaseHeld(page);
    }
  }

  private async captureTaggedViewerFrame(
    page: ChromiumPageTarget, kind: ViewerFrameKind = "sharp"
  ): Promise<Uint8Array | undefined> {
    const documentGeneration = page.documentGeneration;
    const surfaceRevision = viewerSurfaceRevision(page);
    // Frames flow while a committed document loads. A dialog blocks capture.
    const current = () => page.lifecycleState === "open" && this.pageEvents.current(page.pageId) === null &&
      page.documentGeneration === documentGeneration && viewerSurfaceRevision(page) === surfaceRevision;
    if (!current()) {
      return undefined;
    }

    // Do not label frames previously queued by Page.screencastFrame. Sample
    // the selected page after a renderer paint opportunity, while checking
    // browser-observed frame/loader identity and viewport around the capture.
    const scale = page.deviceScaleFactor ?? 1;
    // Software capture takes a few hundred ms per million pixels; allow for a busy machine.
    const megapixels = page.viewerSize === undefined ? 0
      : page.viewerSize.width * page.viewerSize.height * scale * scale / 1_000_000;
    const deadline = performance.now() + 750 + 1_500 * megapixels;
    const send = (method: string, params: Record<string, unknown> = {}) =>
      this.connection.send(method, params, page.sessionId, deadline - performance.now());
    const boundary = async () => {
      const [tree, layout] = await Promise.all([send("Page.getFrameTree"), send("Page.getLayoutMetrics")]);
      const frameTree = tree.result?.frameTree;
      const frame = isRecord(frameTree) && isRecord(frameTree.frame) ? frameTree.frame : undefined;
      const viewport = layout.result?.cssVisualViewport;
      if (typeof frame?.id !== "string" || typeof frame.loaderId !== "string" ||
          frame.id !== page.mainFrameId || frame.loaderId !== page.loaderId ||
          !isRecord(viewport)) {
        return undefined;
      }
      const width = viewport.clientWidth;
      const height = viewport.clientHeight;
      if (typeof width !== "number" || typeof height !== "number" ||
          !Number.isFinite(width) || !Number.isFinite(height) ||
          width <= 0 || height <= 0 || width * height > 8192 * 4096) {
        return undefined;
      }
      // Scroll position is left out: a frame taken while scrolling is still a
      // true picture of this document.
      return {
        frameId: frame.id, pageX: Number(viewport.pageX) || 0, pageY: Number(viewport.pageY) || 0,
        fingerprint: JSON.stringify([frame.id, frame.loaderId, width, height, viewport.scale])
      };
    };
    const before = await boundary();
    if (before === undefined || !current()) {
      return undefined;
    }
    let context = page.viewerCaptureContext;
    if (context?.frameId !== before.frameId || context.loaderId !== page.loaderId) {
      const world = await send("Page.createIsolatedWorld", {
        frameId: before.frameId, worldName: "CloudChromeViewerCapture"
      });
      const executionContextId = world.result?.executionContextId;
      if (typeof executionContextId !== "number" || !Number.isSafeInteger(executionContextId) || !current()) {
        return undefined;
      }
      context = { frameId: before.frameId, loaderId: page.loaderId!, executionContextId };
      page.viewerCaptureContext = context;
    }
    const contextId = context.executionContextId;
    let paint: CdpMessage;
    try {
      paint = await send("Runtime.evaluate", {
        contextId, awaitPromise: true, returnByValue: true,
        // Hidden tabs suspend animation frames. The screenshot command itself
        // samples the addressed surface without activating another user's tab.
        expression: "document.hidden || new Promise(resolve => requestAnimationFrame(() => requestAnimationFrame(() => resolve(true))))"
      });
    } catch {
      if (page.viewerCaptureContext?.executionContextId === contextId) {
        page.viewerCaptureContext = undefined;
      }
      return undefined;
    }
    if (paint.result?.exceptionDetails !== undefined) {
      if (page.viewerCaptureContext?.executionContextId === contextId) {
        page.viewerCaptureContext = undefined;
      }
      return undefined;
    }
    if (!isRecord(paint.result?.result) || paint.result.result.value !== true ||
        !current() || performance.now() >= deadline) {
      return undefined;
    }
    const phaseTiming = framePhaseTimingEnabled();
    const captureStartedAt = phaseTiming ? performance.now() : 0;
    const captureStartedAtEpochMs = phaseTiming ? Date.now() : 0;
    const screenshot = await send("Page.captureScreenshot", {
      format: "jpeg", quality: 75, fromSurface: true, captureBeyondViewport: false,
      optimizeForSpeed: true,
      ...(kind === "fast" && scale > 1 && page.viewerSize !== undefined ? {
        clip: { x: before.pageX, y: before.pageY, ...page.viewerSize, scale: 1 / scale }
      } : {})
    });
    const captureReturnedAt = phaseTiming ? performance.now() : 0;
    const captureReturnedAtEpochMs = phaseTiming ? Date.now() : 0;
    const after = await boundary();
    const data = screenshot.result?.data;
    if (!current() || after?.fingerprint !== before.fingerprint || typeof data !== "string" ||
        data.length > Math.ceil(16 * 1024 * 1024 / 3) * 4) {
      return undefined;
    }
    const jpegDecodeStartedAt = phaseTiming ? performance.now() : 0;
    const jpeg = decodeBase64(data);
    const jpegDecodeMs = phaseTiming ? performance.now() - jpegDecodeStartedAt : 0;
    const size = documentJpegSize(jpeg);
    if (!size || size.width <= 0 || size.height <= 0 || size.width * size.height > 8192 * 4096 ||
        (page.viewerSize !== undefined && ![1, scale].some((factor) =>
          Math.abs(size.width - page.viewerSize!.width * factor) <= 1 &&
          Math.abs(size.height - page.viewerSize!.height * factor) <= 1))) {
      return undefined;
    }
    const packetWrapStartedAt = phaseTiming ? performance.now() : 0;
    const packet = encodeDocumentJpeg(jpeg, documentGeneration, surfaceRevision);
    if (packet !== undefined && phaseTiming) {
      const frameReadyAtEpochMs = Date.now();
      recordFramePhaseEvent({
        phase: "worker-capture-screenshot-roundtrip",
        documentGeneration,
        surfaceRevision,
        captureStartedAtEpochMs,
        captureReturnedAtEpochMs,
        frameReadyAtEpochMs,
        captureScreenshotRoundTripMs: Number((captureReturnedAt - captureStartedAt).toFixed(3)),
        base64DecodeMs: Number(jpegDecodeMs.toFixed(3)),
        packetWrapMs: Number((performance.now() - packetWrapStartedAt).toFixed(3)),
        jpegBytes: jpeg.byteLength,
        packetBytes: packet.byteLength,
        width: size.width,
        height: size.height,
      });
    }
    return packet;
  }

  private async openFrameStream(
    format: FrameStreamSink["format"],
    pageId: string
  ): Promise<ReadableStream<Uint8Array> | undefined> {
    const page = this.pages.get(pageId);
    if (page === undefined || page.lifecycleState !== "open") {
      return undefined;
    }
    let sink: FrameStreamSink | undefined;
    const stream = new ReadableStream<Uint8Array>({
      start: (controller) => {
        sink = { pageId, format, controller };
        this.streamSinks.add(sink);
      },
      cancel: () => {
        if (sink !== undefined) {
          this.streamSinks.delete(sink);
        }
        void this.stopScreencastIfIdle(page);
      }
    });
    try {
      await this.ensureScreencast(page);
      const screenshot = await this.connection.send(
        "Page.captureScreenshot",
        { format: "jpeg", quality: 75, fromSurface: true },
        page.sessionId
      );
      const data = requireString(asRecord(screenshot.result).data, "screenshot data");
      if (
        sink !== undefined &&
        this.streamSinks.has(sink) &&
        sink.controller.desiredSize !== null &&
        sink.controller.desiredSize > 0
      ) {
        const frame = decodeBase64(data);
        sink.controller.enqueue(format === "mjpeg" ? mjpegPacket(frame) : frame);
      }
      return stream;
    } catch (error) {
      if (sink !== undefined) {
        this.streamSinks.delete(sink);
        try {
          sink.controller.error(error);
        } catch {
          // The stream may already have been canceled by its consumer.
        }
      }
      await this.stopScreencastIfIdle(page);
      throw error;
    }
  }

  stop(): Promise<void> {
    if (this.stopPromise !== undefined) {
      return this.stopPromise;
    }
    this.stopPromise = this.stopRuntime().catch((error: unknown) => {
      this.stopPromise = undefined;
      throw error;
    });
    return this.stopPromise;
  }

  private async stopRuntime(): Promise<void> {
    this.eventUnsubscribe();
    this.viewerFrameSamplers.stop();
    this.navigationListeners.clear();
    for (const page of this.pages.values()) {
      page.input.disarm();
      page.viewer.wake();
    }
    for (const sink of this.streamSinks) {
      sink.controller.close();
    }
    this.streamSinks.clear();
    for (const recordingId of [...this.activeRecordings.keys()]) {
      await this.finishRecording(recordingId).catch(() => undefined);
    }
    await Promise.allSettled(this.recordingFinishes.values());
    await Promise.all([...this.pages.values()].map((page) =>
      this.stopScreencastIfIdle(page)
    ));
    const exited = this.process.exited;
    if (exited !== undefined) {
      void this.connection.send("Browser.close", {}, undefined, 5_000).catch(() => undefined);
      await waitForExitOrTimeout(exited, 5_000);
    } else {
      await this.connection.send("Browser.close", {}, undefined, 3_000).catch(() => undefined);
    }
    this.connection.close();
    await stopChromiumProcess(this.process);
    await this.fileUploads.stop();
  }

  private async listPages(
    spaceId: string,
    runtimeGeneration: number
  ): Promise<{ pages: PageSummary[]; activePageId: string | null }> {
    const response = await this.connection.send("Target.getTargets", {});
    const rawTargets = response.result?.targetInfos;
    if (!Array.isArray(rawTargets)) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Chromium page targets are unavailable");
    }

    const liveTargetIds = new Set<string>();
    for (const value of rawTargets) {
      if (!isRecord(value) || value.type !== "page" || typeof value.targetId !== "string") {
        continue;
      }
      const targetId = value.targetId;
      const info = value as CdpTargetInfo;
      liveTargetIds.add(targetId);
      const pageId = this.pageIdsByTarget.get(targetId);
      const page = pageId === undefined ? undefined : this.pages.get(pageId);
      if (page !== undefined && page.lifecycleState === "closed") {
        continue;
      }
      if (page === undefined) {
        await this.attachPageTarget(info);
      } else {
        this.updatePageInfo(page, info);
      }
    }

    for (const page of this.pages.values()) {
      if (page.lifecycleState === "open" && !liveTargetIds.has(page.targetId)) {
        await this.markPageClosed(page);
      }
    }
    const openPages = [...this.pages.values()].filter((page) => page.lifecycleState === "open");
    const previousActive = this.activePageId;
    this.activePageId = undefined;
    if (openPages.length > 0 && openPages.length <= MAX_ACTIVE_TAB_SCAN) {
      const states = await Promise.all(openPages.map(async (page) => ({
        page, visible: await this.isBrowserSelectedPage(page)
      })));
      const selected = states.filter((entry) => entry.visible === true);
      if (states.every((entry) => entry.visible !== undefined)) {
        // A page with emulated focus (a cloud tab) reports visible without
        // being the selected one, so another visible page outranks it.
        const real = selected.filter((entry) => !entry.page.focusEmulated);
        const chosen = real.length === 1 ? real[0]
          : real.length > 0 ? undefined
            : selected.length === 1 ? selected[0]
              : selected.find((entry) => entry.page.pageId === previousActive);
        this.activePageId = chosen?.page.pageId;
      }
    }

    return {
      pages: openPages
        .map((page) => this.pageSummary(page, spaceId, runtimeGeneration)),
      activePageId: this.activePageId ?? null
    };
  }

  private async isBrowserSelectedPage(page: ChromiumPageTarget): Promise<boolean | undefined> {
    // A page that hangs is waited for once, not again by every command.
    if (page.lifecycleState !== "open" || page.mainFrameId === undefined) return undefined;
    page.selectedCheck ??= {
      untilMs: performance.now() + SELECTED_WAIT_MS,
      answer: this.askWhetherSelected(page).finally(() => { page.selectedCheck = undefined; })
    };
    const { answer, untilMs } = page.selectedCheck;
    return answerWithin(answer, Math.max(0, untilMs - performance.now()));
  }

  private async askWhetherSelected(page: ChromiumPageTarget): Promise<boolean | undefined> {
    try {
      const world = await this.connection.send("Page.createIsolatedWorld", {
        frameId: page.mainFrameId, worldName: "CloudChromeActiveTabCheck"
      }, page.sessionId);
      const contextId = world.result?.executionContextId;
      if (typeof contextId !== "number" || !Number.isSafeInteger(contextId)) {
        return undefined;
      }
      const evaluated = await this.connection.send("Runtime.evaluate", {
        expression: "document.visibilityState === 'visible'",
        contextId, returnByValue: true
      }, page.sessionId);
      const value = evaluated.result?.result;
      if (evaluated.result?.exceptionDetails !== undefined ||
          !isRecord(value) || typeof value.value !== "boolean") {
        return undefined;
      }
      return value.value;
    } catch {
      return undefined;
    }
  }

  /** Creates a tab of our own, remembered so it is never taken for one a page opened. */
  private async createTarget(url: string, options: Record<string, unknown> = {}): Promise<CdpMessage> {
    const creating = this.connection.send("Target.createTarget", { url, ...options }).then((created) => {
      const targetId = created.result?.targetId;
      if (typeof targetId === "string") this.ownTargets.add(targetId);
      return created;
    });
    this.creatingTargets.add(creating);
    try {
      return await creating;
    } finally {
      this.creatingTargets.delete(creating);
    }
  }

  private async createPage(url: string): Promise<ChromiumPageTarget> {
    const created = await this.createTarget(url);
    const targetId = requireString(created.result?.targetId, "created targetId");
    const page = await this.attachPageTarget({ targetId, type: "page", url });
    await this.connection.send("Target.activateTarget", { targetId });
    this.activePageId = page.pageId;
    return page;
  }

  private async attachPageTarget(info: CdpTargetInfo, pageId?: string): Promise<ChromiumPageTarget> {
    const targetId = requireString(info.targetId, "targetId");
    const existingId = this.pageIdsByTarget.get(targetId);
    const existing = existingId === undefined ? undefined : this.pages.get(existingId);
    if (existing !== undefined) {
      if (pageId !== undefined && existing.pageId !== pageId) {
        throw new ContractErrorException("RUNTIME_REPLACED", "Restored target identity conflicts with an open page");
      }
      return existing;
    }
    const pending = this.attachingPages.get(targetId);
    if (pending !== undefined) {
      return pending;
    }
    const attached = this.attachNewPageTarget(info, pageId);
    this.attachingPages.set(targetId, attached);
    try {
      return await attached;
    } finally {
      this.attachingPages.delete(targetId);
    }
  }

  private async attachNewPageTarget(info: CdpTargetInfo, pageId?: string): Promise<ChromiumPageTarget> {
    const targetId = requireString(info.targetId, "targetId");
    const attached = await this.connection.send("Target.attachToTarget", {
      targetId,
      flatten: true
    });
    const sessionId = requireString(attached.result?.sessionId, "sessionId");
    const enabling = enablePage(this.connection, sessionId);
    const identity = await answerWithin(enabling, ATTACH_WAIT_MS);

    const page: ChromiumPageTarget = {
      pageId: pageId ?? this.allocatePageId(),
      targetId,
      sessionId,
      url: typeof info.url === "string" ? info.url : "about:blank",
      title: typeof info.title === "string" ? info.title : "",
      documentGeneration: 0,
      ...identity,
      viewer: new ViewerPageState(),
      input: new ViewerPageInput(),
      lifecycleState: "open",
      screencastStarted: false
    };
    this.pages.set(page.pageId, page);
    this.pageIdsByTarget.set(targetId, page.pageId);
    this.pageIdsBySession.set(sessionId, page.pageId);
    if (this.activePageId === undefined) {
      this.activePageId = page.pageId;
    }
    if (identity === undefined) this.identifyLate(page, enabling);
    return page;
  }

  /** A page that hung while it was attached works once it answers after all. */
  private identifyLate(page: ChromiumPageTarget, enabling: Promise<PageIdentity>): void {
    void enabling.then((identity) => {
      page.mainFrameId ??= identity.mainFrameId;
      page.loaderId ??= identity.loaderId;
      this.changed(page);
    }, () => undefined);
  }

  private requireOpenPage(pageId: string): ChromiumPageTarget {
    const page = this.pages.get(pageId);
    if (page === undefined || page.lifecycleState !== "open") {
      throw new ContractErrorException("INVALID_ARGUMENT", "Page is closed or unavailable");
    }
    return page;
  }

  private async closePage(
    page: ChromiumPageTarget,
    spaceId: string,
    runtimeGeneration: number
  ): Promise<PageSummary> {
    const pageList = await this.listPages(spaceId, runtimeGeneration);
    if (pageList.pages.length <= 1) {
      await this.createPage("about:blank");
    }
    const currentPage = this.requireOpenPage(page.pageId);
    const wasActive = this.activePageId === currentPage.pageId;
    await this.closePageStreams(currentPage);
    const closed = await this.connection.send("Target.closeTarget", {
      targetId: currentPage.targetId
    });
    if (closed.result?.success === false) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Chromium refused to close the page");
    }
    await this.markPageClosed(currentPage);
    if (wasActive) {
      const next = [...this.pages.values()].find((candidate) =>
        candidate.pageId !== currentPage.pageId && candidate.lifecycleState === "open"
      );
      this.activePageId = next?.pageId;
      if (next !== undefined) {
        await this.connection.send("Target.activateTarget", { targetId: next.targetId });
      }
    }
    return this.pageSummary(currentPage, spaceId, runtimeGeneration);
  }

  private async closePageStreams(page: ChromiumPageTarget): Promise<void> {
    this.viewerFrameSamplers.close(page.pageId);
    for (const sink of [...this.streamSinks]) {
      if (sink.pageId === page.pageId) {
        this.streamSinks.delete(sink);
        try {
          sink.controller.close();
        } catch {
          // A disconnected client may already have canceled the stream.
        }
      }
    }
    for (const [recordingId, recording] of [...this.activeRecordings]) {
      if (recording.pageId === page.pageId) {
        await this.finishRecording(recordingId).catch(() => undefined);
      }
    }
    await this.stopScreencastIfIdle(page);
  }

  private async markPageClosed(page: ChromiumPageTarget): Promise<void> {
    if (page.lifecycleState === "closed") {
      return page.closeCleanup;
    }
    this.pageEvents.invalidate(page.pageId);
    // Fence in-flight commands immediately on target destruction. Stream and
    // recording cleanup can await DevTools or ffmpeg teardown and must not
    // delay the page's closed state.
    page.lifecycleState = "closed";
    this.connection.abandon(page.sessionId);
    page.input.disarm();
    page.viewer.wake();
    if (page.openerPageId !== undefined) this.pages.get(page.openerPageId)?.viewer.bump();
    page.closeCleanup = this.closePageStreams(page);
    await page.closeCleanup;
    if (this.activePageId === page.pageId) {
      this.activePageId = [...this.pages.values()].find((candidate) =>
        candidate.pageId !== page.pageId && candidate.lifecycleState === "open"
      )?.pageId;
    }
  }

  private async refreshPageInfo(page: ChromiumPageTarget): Promise<void> {
    const response = await this.connection.send("Target.getTargetInfo", {
      targetId: page.targetId
    });
    const info = response.result?.targetInfo;
    if (isRecord(info)) {
      this.updatePageInfo(page, info);
    }
  }

  private updatePageInfo(page: ChromiumPageTarget, info: CdpTargetInfo): void {
    const url = typeof info.url === "string" ? info.url : page.url;
    const title = typeof info.title === "string" ? info.title : page.title;
    if (url !== page.url || title !== page.title) {
      page.url = url;
      page.title = title;
      this.changed(page);
    }
  }

  private changed(page: ChromiumPageTarget): void {
    page.viewer.bump();
    if (page.openerPageId !== undefined) this.pages.get(page.openerPageId)?.viewer.bump();
  }

  private notifyNavigation(): void {
    for (const listener of this.navigationListeners) listener();
  }

  private pageSummary(
    page: ChromiumPageTarget,
    spaceId: string,
    runtimeGeneration: number
  ): PageSummary {
    return {
      pageId: page.pageId,
      spaceId,
      runtimeGeneration,
      documentGeneration: page.documentGeneration,
      transferGeneration: page.documentGeneration + (page.transferNavigationGeneration ?? 0),
      url: page.url,
      title: page.title,
      active: this.activePageId === page.pageId,
      lifecycleState: page.lifecycleState
    };
  }

  private allocatePageId(): string {
    let pageId: string;
    do {
      pageId = "page-" + this.nextPageNumber++;
    } while (this.pages.has(pageId));
    return pageId;
  }

  private async navigate(command: CommandEnvelope, page: ChromiumPageTarget): Promise<void> {
    const params = asRecord(command.params);
    const url = requireString(params.url, "url");
    const remaining = command.deadlineMs - Date.now();
    if (remaining <= 0) {
      throw new ContractErrorException("DEADLINE_EXCEEDED", "Navigation deadline expired");
    }
    const load = Promise.withResolvers<void>();
    const removeObserver = this.connection.observe((message) => {
      if (message.method === "Page.loadEventFired" && message.sessionId === page.sessionId) {
        load.resolve();
      } else if (message.method === "Target.targetDestroyed" && message.params?.targetId === page.targetId) {
        load.reject(new ContractErrorException("REF_STALE", "Page closed while navigating"));
      }
    });
    const timeout = setTimeout(() => {
      load.reject(new ContractErrorException("DEADLINE_EXCEEDED", "Navigation deadline expired"));
    }, remaining);
    try {
      await Promise.all([
        this.connection.send("Page.navigate", { url }, page.sessionId, remaining),
        load.promise
      ]);
      if (page.lifecycleState !== "open") {
        throw new ContractErrorException("REF_STALE", "Page closed while navigating");
      }
      await this.refreshPageInfo(page);
      if (page.lifecycleState !== "open") {
        throw new ContractErrorException("REF_STALE", "Page closed while navigating");
      }
    } catch (error) {
      if (page.lifecycleState !== "open") {
        throw new ContractErrorException("REF_STALE", "Page closed while navigating");
      }
      throw error;
    } finally {
      removeObserver();
      clearTimeout(timeout);
    }
  }

  private async waitForCondition(
    command: CommandEnvelope,
    page: ChromiumPageTarget,
    assertAuthority?: () => void
  ): Promise<void> {
    const params = asRecord(command.params);
    const now = Date.now();
    if (command.deadlineMs <= now) {
      throw new ContractErrorException("DEADLINE_EXCEEDED", "Condition wait deadline expired");
    }
    const condition = requireString(params.condition, "condition");
    const selector = waitConditionSelector(condition);
    const requestedTimeout = params.timeoutMs === undefined
      ? command.deadlineMs - now
      : requireFiniteNumber(params.timeoutMs, "timeoutMs");
    if (!Number.isSafeInteger(requestedTimeout) || requestedTimeout < 1) {
      throw new ContractErrorException("INVALID_ARGUMENT", "wait timeoutMs must be a positive safe integer");
    }
    const remaining = command.deadlineMs - now;
    const deadlineMs = requestedTimeout >= remaining ? command.deadlineMs : now + requestedTimeout;
    const documentGeneration = page.documentGeneration;
    const expression = selectorPresenceExpression(selector);
    const assertCurrent = () => {
      assertAuthority?.();
      if (this.pages.get(page.pageId) !== page || page.lifecycleState !== "open" ||
        page.documentGeneration !== documentGeneration ||
        command.expectedDocumentGeneration !== undefined &&
          command.expectedDocumentGeneration !== documentGeneration) {
        throw new ContractErrorException("REF_STALE", "Page changed while waiting for a condition");
      }
      if (Date.now() >= deadlineMs) {
        throw new ContractErrorException("DEADLINE_EXCEEDED", "Condition wait deadline expired");
      }
    };

    while (true) {
      assertCurrent();
      const found = await this.evaluateExpression(expression, deadlineMs, page.sessionId);
      assertCurrent();
      if (found === true) {
        return;
      }
      await new Promise((resolve) => setTimeout(resolve, Math.min(50, deadlineMs - Date.now())));
    }
  }

  private async viewerState(
    command: CommandEnvelope,
    page: ChromiumPageTarget,
    assertAuthority?: () => void
  ): Promise<unknown> {
    requireViewerAuthority(page, assertAuthority);
    const params = command.params === undefined ? {} : asRecord(command.params);
    page.viewer.acknowledge(params.ackOpenIds);
    if (typeof params.sinceRevision === "number" && typeof params.waitMs === "number") {
      // Leave time to observe and answer before the command's deadline.
      // DevTools announces no event for a script changing the title, so look for one.
      const titleWatch = setInterval(() => void this.refreshPageInfo(page).catch(() => undefined),
        VIEWER_TITLE_CHECK_MS);
      try {
        await page.viewer.changedSince(params.sinceRevision, Math.min(
          params.waitMs, VIEWER_MAX_STATE_WAIT_MS, command.deadlineMs - Date.now() - 1_000));
      } finally {
        clearInterval(titleWatch);
      }
      requireViewerAuthority(page, assertAuthority);
    }
    // A surface change during an observation makes it inconsistent; look again.
    for (let attempt = 1; ; attempt += 1) {
      const revision = viewerSurfaceRevision(page);
      const blocked = () => this.pageEvents.current(page.pageId) !== null;
      await this.refreshPageInfo(page);
      if (!blocked()) await this.probeFocus(page);
      const stateRevision = page.viewer.revision;
      const [history, viewport, documentIdentity] = await Promise.all([
        this.viewerHistory(command, page),
        // Layout cannot be measured while a dialog blocks the page.
        blocked() ? Promise.resolve(page.viewer.viewport ?? page.viewerSize ??
          { width: this.config.viewportWidth, height: this.config.viewportHeight })
          : this.viewerViewport(command, page).catch((error: unknown) => {
            if (blocked() && page.viewer.viewport !== undefined) return page.viewer.viewport;
            throw error;
          }),
        this.browserDocumentIdentity(page.targetId)
      ]);
      requireViewerAuthority(page, assertAuthority);
      if (revision !== viewerSurfaceRevision(page)) {
        if (attempt < 3) continue;
        throw new ContractErrorException("REF_STALE", "Viewer surface changed during observation");
      }
      page.viewer.viewport = viewport;
      return {
        url: visibleViewerUrl(page.url),
        title: page.title.slice(0, 512),
        loading: page.loading ?? false,
        canGoBack: history.index > 0,
        canGoForward: history.index < history.entries.length - 1,
        documentGeneration: page.documentGeneration,
        surfaceRevision: revision,
        transferGeneration: page.documentGeneration + (page.transferNavigationGeneration ?? 0),
        ...(documentIdentity === undefined ? {} : { documentIdentity }),
        viewportWidth: viewport.width,
        viewportHeight: viewport.height,
        viewerProtocol: VIEWER_PROTOCOL,
        stateRevision,
        viewportRevision: page.viewportRevision ?? 0,
        inputSeq: Math.max(0, page.input.lastSeq),
        history: viewerHistoryWindow(history.index, history.entries, visibleViewerUrl),
        opened: this.openedPages(page),
        dialog: this.pageEvents.current(page.pageId),
        downloads: page.viewer.downloads,
        cursor: page.viewer.cursor,
        editable: page.viewer.editable,
        deviceScaleFactor: page.deviceScaleFactor ?? 1
      };
    }
  }

  /** Tabs this page opened that the watcher has not acknowledged, once they have a web address. */
  private openedPages(page: ChromiumPageTarget): Array<{
    openId: string; pageId: string; url: string; foreground: boolean;
  }> {
    return page.viewer.opened().flatMap((entry) => {
      const popup = this.pages.get(entry.pageId);
      if (popup?.lifecycleState !== "open") {
        page.viewer.forget(entry.openId);
        return [];
      }
      const url = visibleViewerUrl(popup.url);
      return /^https?:/.test(url) && url.includes("//") ? [{ ...entry, url }] : [];
    });
  }

  /** Read the cursor and typing target; a change wakes the watcher. */
  private async probeFocus(page: ChromiumPageTarget, point = page.pointer): Promise<void> {
    if (!page.mainFrameId) return;
    try {
      const world = await this.connection.send("Page.createIsolatedWorld", {
        frameId: page.mainFrameId, worldName: "CloudChromeViewerFocus"
      }, page.sessionId, 500);
      const evaluated = await this.connection.send("Runtime.evaluate", {
        expression: viewerFocusProbe(point?.x ?? -1, point?.y ?? -1),
        contextId: world.result?.executionContextId, returnByValue: true
      }, page.sessionId, 500);
      const value = isRecord(evaluated.result?.result) ? evaluated.result.result.value : undefined;
      if (isRecord(value) && typeof value.cursor === "string" && typeof value.editable === "boolean" &&
          (value.cursor !== page.viewer.cursor || value.editable !== page.viewer.editable)) {
        page.viewer.cursor = value.cursor;
        page.viewer.editable = value.editable;
        page.viewer.bump();
      }
    } catch {
      // The document is being replaced; the next observation reads it.
    }
  }

  /** Carets, focus rings and timers behave as on a page in front of its user. */
  private emulateFocus(page: ChromiumPageTarget): void {
    if (page.focusEmulated) return;
    page.focusEmulated = true;
    void this.connection.send("Emulation.setFocusEmulationEnabled", { enabled: true }, page.sessionId)
      .catch(() => { page.focusEmulated = false; });
  }

  private inputSender(page: ChromiumPageTarget, timeoutMs = 5_000): CdpSend {
    return (method, params) => this.connection.send(method, params, page.sessionId, timeoutMs);
  }

  private releaseHeld(page: ChromiumPageTarget): void {
    void page.input.run(() => page.lifecycleState === "open"
      ? page.input.release(this.inputSender(page)) : Promise.resolve());
  }

  /** `page.viewer_input {type:"events"}`: ordered real input, also while the document loads. */
  private viewerEvents(
    command: CommandEnvelope,
    page: ChromiumPageTarget,
    assertAuthority?: () => void
  ): Promise<void> {
    const params = asRecord(command.params);
    const events = parseViewerInputEvents(params.events);
    const seq = requireFiniteNumber(params.seq, "seq");
    if (!Number.isSafeInteger(seq) || seq < 0) {
      throw new ContractErrorException("INVALID_ARGUMENT", "seq must be a non-negative integer");
    }
    const fence = () => {
      requireViewerAuthority(page, assertAuthority);
      if (command.expectedDocumentGeneration !== page.documentGeneration) {
        throw new ContractErrorException("REF_STALE", "Viewer document changed");
      }
    };
    return page.input.run(async () => {
      fence();
      if (seq <= page.input.lastSeq) {
        throw new ContractErrorException("INVALID_ARGUMENT", "Input seq was already used");
      }
      if (hasPointerEvents(events) && params.viewportRevision !== (page.viewportRevision ?? 0)) {
        await page.input.release(this.inputSender(page));
        throw new ContractErrorException("REF_STALE", "Viewer viewport changed");
      }
      if (this.pageEvents.current(page.pageId) !== null) {
        throw new ContractErrorException("REF_STALE", "A dialog is blocking the page");
      }
      if (page.input.holding && page.input.epoch !== command.expectedEpoch) {
        await page.input.release(this.inputSender(page));
      }
      page.input.epoch = command.expectedEpoch;
      page.input.lastSeq = seq;
      this.emulateFocus(page);
      // Coordinates are fractions of the frame picture, which is the whole window.
      const surface = page.viewerSize ?? (hasPointerEvents(events)
        ? await this.viewerViewport(command, page) : { width: 0, height: 0 });
      for (const event of events) {
        const gesture = openGesture(event);
        if (gesture !== undefined) page.viewer.noteGesture(gesture);
        if (event.type === "mouse" || event.type === "wheel") {
          page.pointer = { x: event.x * surface.width, y: event.y * surface.height };
        }
      }
      const dialog = page.viewer.nextDialog();
      try {
        await page.input.dispatch(events, surface,
          this.inputSender(page, Math.max(1, command.deadlineMs - Date.now())), dialog.promise, fence);
      } catch (error) {
        await page.input.release(this.inputSender(page));
        if (error instanceof ContractErrorException && error.code !== "DEADLINE_EXCEEDED") throw error;
        throw new ContractErrorException("OUTCOME_UNKNOWN", "Chromium may have received part of the input");
      } finally {
        dialog.cancel();
        page.input.arm(() => this.releaseHeld(page));
        if (events.length > 0) {
          this.viewerFrameSamplers.refresh(page.pageId);
          if (this.pageEvents.current(page.pageId) === null) void this.probeFocus(page);
        }
      }
    });
  }

  private async viewerDialog(
    command: CommandEnvelope,
    page: ChromiumPageTarget,
    assertAuthority?: () => void
  ): Promise<void> {
    const params = asRecord(command.params);
    if (typeof params.accept !== "boolean") {
      throw new ContractErrorException("INVALID_ARGUMENT", "accept must be true or false");
    }
    const fence = () => requireViewerAuthority(page, assertAuthority);
    fence();
    await this.pageEvents.respond(
      page,
      params.accept ? "accept" : "dismiss",
      { dialogId: params.dialogId, ...(params.text === undefined ? {} : { promptText: params.text }) },
      fence,
      (fields) => this.connection.send("Page.handleJavaScriptDialog", fields,
        page.sessionId, command.deadlineMs - Date.now())
    );
  }

  private async browserDocumentIdentity(targetId: string): Promise<string | undefined> {
    if (this.documentIdentityMethodMissing) {
      return undefined;
    }
    try {
      const response = await this.connection.send("Target.getDocumentIdentity", { targetId });
      const identity = response.result?.documentIdentity;
      if (typeof identity !== "string" || identity.length === 0 || identity.length > 256) {
        return undefined;
      }
      return identity;
    } catch (error) {
      // Only a missing CDP method applies to all targets on this connection.
      if (error instanceof CdpProtocolError && error.protocolCode === -32601) {
        this.documentIdentityMethodMissing = true;
      }
      return undefined;
    }
  }

  private async viewerNavigate(
    command: CommandEnvelope,
    page: ChromiumPageTarget,
    assertAuthority?: () => void
  ): Promise<void> {
    const params = asRecord(command.params);
    // Stopping, and going to a named history entry, must work during a load.
    const fence = () => {
      if (params.action === "stop" || params.action === "entry" || params.surfaceRevision === undefined) {
        requireViewerAuthority(page, assertAuthority);
      } else {
        assertViewerEffect(command, page, params, assertAuthority);
      }
    };
    fence();
    const timeout = () => command.deadlineMs - Date.now();
    switch (params.action) {
      case "stop":
        await this.connection.send("Page.stopLoading", {}, page.sessionId, timeout());
        return;
      case "entry": {
        const { entries } = await this.viewerHistory(command, page);
        const entry = entries.find((candidate) => isRecord(candidate) && candidate.id === params.entryId);
        if (!isRecord(entry)) {
          throw new ContractErrorException("INVALID_ARGUMENT", "That viewer history entry is gone");
        }
        requireViewerNavigationUrl(entry.url, true);
        fence();
        await this.connection.send("Page.navigateToHistoryEntry", { entryId: entry.id }, page.sessionId, timeout());
        return;
      }
      case "goto": {
        const url = requireViewerNavigationUrl(params.url);
        const reply = await this.connection.send("Page.navigate", { url }, page.sessionId, timeout());
        if (typeof reply.result?.errorText === "string" || reply.result?.isDownload === true) {
          throw new ContractErrorException("INVALID_ARGUMENT", "Viewer navigation did not open a page");
        }
        return;
      }
      case "reload":
        requireViewerNavigationUrl(page.url, true);
        await this.connection.send("Page.reload", { loaderId: page.loaderId }, page.sessionId, timeout());
        return;
      case "back":
      case "forward": {
        const { index, entries } = await this.viewerHistory(command, page);
        const entry = entries[index + (params.action === "back" ? -1 : 1)];
        if (!isRecord(entry) || !Number.isSafeInteger(entry.id)) {
          throw new ContractErrorException("INVALID_ARGUMENT", "No viewer history entry in that direction");
        }
        requireViewerNavigationUrl(entry.url, true);
        fence();
        await this.connection.send("Page.navigateToHistoryEntry", { entryId: entry.id }, page.sessionId, timeout());
        return;
      }
      default:
        throw new ContractErrorException("INVALID_ARGUMENT", "Unsupported viewer navigation action");
    }
  }

  private async viewerInput(
    command: CommandEnvelope,
    page: ChromiumPageTarget,
    assertAuthority?: () => void
  ): Promise<void> {
    const params = asRecord(command.params);
    assertViewerEffect(command, page, params, assertAuthority);
    const timeout = () => command.deadlineMs - Date.now();
    if (params.type === "text") {
      const text = requireString(params.text, "text");
      if (text.length > 4096) {
        throw new ContractErrorException("INVALID_ARGUMENT", "Viewer text is too long");
      }
      await this.connection.send("Input.insertText", { text }, page.sessionId, timeout());
      return;
    }
    if (params.type !== "click" && params.type !== "scroll" && params.type !== "select") {
      throw new ContractErrorException("INVALID_ARGUMENT", "Unsupported viewer input type");
    }
    const relativeX = viewerCoordinate(params.x, "x");
    const relativeY = viewerCoordinate(params.y, "y");
    const viewport = await this.viewerViewport(command, page);
    const x = relativeX * viewport.width;
    const y = relativeY * viewport.height;
    assertViewerEffect(command, page, params, assertAuthority);
    if (params.type === "click" || params.type === "select") {
      const location = { x, y, button: "left", clickCount: 1 };
      const end = params.type === "select" ? {
        x: viewerCoordinate(params.endX, "endX") * viewport.width,
        y: viewerCoordinate(params.endY, "endY") * viewport.height
      } : { x, y };
      const events: Array<Record<string, unknown>> = [{ type: "mousePressed", ...location, buttons: 1 }];
      if (params.type === "select") {
        events.push({ type: "mouseMoved", ...end, button: "left", buttons: 1 });
      }
      events.push({ ...location, ...end, type: "mouseReleased" });
      // Enqueue the complete gesture so another authority cannot inherit a
      // button press from a previous lease.
      await Promise.all(events.map((event) =>
        this.connection.send("Input.dispatchMouseEvent", event, page.sessionId, timeout())));
    } else {
      const deltaX = viewerWheelDelta(params.deltaX, "deltaX");
      const deltaY = viewerWheelDelta(params.deltaY, "deltaY");
      await this.connection.send("Input.dispatchMouseEvent", {
        type: "mouseWheel", x, y, deltaX, deltaY
      }, page.sessionId, timeout());
    }
  }

  private async viewerResize(
    command: CommandEnvelope,
    page: ChromiumPageTarget,
    assertAuthority?: () => void
  ): Promise<{ width: number; height: number; deviceScaleFactor: number; viewportRevision: number }> {
    const params = asRecord(command.params);
    const width = viewerDimension(params.width, "width", 240, 3840);
    const height = viewerDimension(params.height, "height", 160, 2160);
    const requested = params.deviceScaleFactor === undefined
      ? 1 : requireFiniteNumber(params.deviceScaleFactor, "deviceScaleFactor");
    if (requested < 1 || requested > 2) {
      throw new ContractErrorException("INVALID_ARGUMENT", "deviceScaleFactor must be from 1 to 2");
    }
    const deviceScaleFactor = Math.max(1, Math.min(requested,
      Math.floor(Math.sqrt(VIEWER_MAX_PIXELS / (width * height)) * 100) / 100));
    // Version 2 clients size the tab while it still loads and name no surface.
    if (params.surfaceRevision === undefined) requireViewerAuthority(page, assertAuthority);
    else assertViewerEffect(command, page, params, assertAuthority);
    if (page.viewerSize?.width !== width || page.viewerSize.height !== height ||
        (page.deviceScaleFactor ?? 1) !== deviceScaleFactor) {
      await this.connection.send("Emulation.setDeviceMetricsOverride", {
        width, height, deviceScaleFactor, mobile: false
      }, page.sessionId, command.deadlineMs - Date.now());
      page.viewerSize = { width, height };
      page.deviceScaleFactor = deviceScaleFactor;
      page.viewer.viewport = undefined;
      page.viewportRevision = (page.viewportRevision ?? 0) + 1;
      page.viewer.bump();
    }
    if (params.deviceScaleFactor !== undefined) this.emulateFocus(page);
    return { width, height, deviceScaleFactor, viewportRevision: page.viewportRevision ?? 0 };
  }

  private async viewerClipboard(
    command: CommandEnvelope,
    page: ChromiumPageTarget,
    assertAuthority?: () => void
  ): Promise<{ text: string } | undefined> {
    const params = asRecord(command.params);
    if (params.operation !== "copy" && params.operation !== "paste") {
      throw new ContractErrorException("INVALID_ARGUMENT", "Unsupported viewer clipboard operation");
    }
    const text = params.operation === "paste" ? params.text : undefined;
    if (params.operation === "paste" &&
      (typeof text !== "string" || text.length === 0 || text.length > VIEWER_CLIPBOARD_LIMIT)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Viewer clipboard requires bounded plain text");
    }
    assertViewerEffect(command, page, params, assertAuthority);
    if (!page.mainFrameId) {
      throw new ContractErrorException("REF_STALE", "Viewer main frame is unavailable");
    }
    const timeout = () => command.deadlineMs - Date.now();
    const { result: world } = await this.connection.send("Page.createIsolatedWorld", {
      frameId: page.mainFrameId, worldName: "CloudChromeViewerClipboard"
    }, page.sessionId, timeout());
    const contextId = world?.executionContextId;
    if (!Number.isSafeInteger(contextId)) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Viewer clipboard context is unavailable");
    }
    assertViewerEffect(command, page, params, assertAuthority);
    const { result } = await this.connection.send("Runtime.evaluate", {
      expression: viewerClipboardExpression(typeof text === "string" ? text : undefined),
      contextId, returnByValue: true
    }, page.sessionId, timeout());
    const value = isRecord(result?.result) ? result.result.value : undefined;
    if (!isRecord(value)) {
      throw new ContractErrorException("REF_STALE", "Viewer clipboard context changed");
    }
    if (value.status === "password") {
      throw new ContractErrorException("NOT_AUTHORIZED", "Viewer clipboard is unavailable for password fields");
    }
    if (value.status !== "applied") {
      throw new ContractErrorException("INVALID_ARGUMENT", "Viewer clipboard needs selected text or a focused editable field");
    }
    return text === undefined && typeof value.text === "string" && value.text.length <= VIEWER_CLIPBOARD_LIMIT
      ? { text: value.text }
      : undefined;
  }

  private async viewerHistory(command: CommandEnvelope, page: ChromiumPageTarget):
    Promise<{ index: number; entries: unknown[] }> {
    const { result } = await this.connection.send("Page.getNavigationHistory", {},
      page.sessionId, command.deadlineMs - Date.now());
    const index = result?.currentIndex;
    const entries = result?.entries;
    if (typeof index !== "number" || !Number.isInteger(index) || !Array.isArray(entries)) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Viewer history is unavailable");
    }
    return { index, entries };
  }

  private async viewerViewport(command: CommandEnvelope, page: ChromiumPageTarget):
    Promise<{ width: number; height: number }> {
    const { result } = await this.connection.send("Page.getLayoutMetrics", {},
      page.sessionId, command.deadlineMs - Date.now());
    const viewport = result?.cssVisualViewport;
    if (!isRecord(viewport)) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Viewer viewport is unavailable");
    }
    const width = requireFiniteNumber(viewport.clientWidth, "viewportWidth");
    const height = requireFiniteNumber(viewport.clientHeight, "viewportHeight");
    if (width <= 0 || height <= 0) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Viewer viewport is unavailable");
    }
    return { width, height };
  }

  private async click(
    command: CommandEnvelope,
    page: ChromiumPageTarget,
    observer?: ActionObserver
  ): Promise<void> {
    const params = asRecord(command.params);
    const selector = selectorString(params.selector);
    const point = await this.elementPoint(selector, command.deadlineMs, page.sessionId);
    // The person may be watching: say where the click lands before it does.
    await observer?.targetResolved(point);
    await this.mouseClickAt(point.x, point.y, page.sessionId);
  }

  private async fill(
    command: CommandEnvelope,
    page: ChromiumPageTarget,
    observer?: ActionObserver
  ): Promise<void> {
    const params = asRecord(command.params);
    const selector = selectorString(params.selector);
    const value = requireString(params.value, "value");
    if (observer !== undefined) {
      let point: { x: number; y: number } | undefined;
      try {
        point = await this.elementPoint(selector, command.deadlineMs, page.sessionId);
      } catch {
        // Showing the cursor is never a reason to fail the fill.
      }
      if (point !== undefined) {
        await observer.targetResolved(point);
      }
    }
    const expression = elementExpression(selector, `
      if (!(element instanceof HTMLInputElement) &&
          !(element instanceof HTMLTextAreaElement) &&
          !element.isContentEditable) {
        throw new Error("target_is_not_editable");
      }
      element.focus();
      if ("select" in element && typeof element.select === "function") {
        element.select();
      }
      return true;
    `);
    await this.evaluateExpression(expression, command.deadlineMs, page.sessionId);
    await this.connection.send("Input.insertText", { text: value }, page.sessionId);
  }

  private async evaluate(
    command: CommandEnvelope,
    page: ChromiumPageTarget
  ): Promise<unknown> {
    const params = asRecord(command.params);
    const expression = requireString(params.expression, "expression");
    return this.evaluateExpression(expression, command.deadlineMs, page.sessionId);
  }

  private async accessibilitySnapshot(
    command: CommandEnvelope,
    page: ChromiumPageTarget,
    assertAuthority?: () => void
  ): Promise<AccessibilitySnapshot> {
    if (assertAuthority === undefined) {
      throw new ContractErrorException("NOT_AUTHORIZED", "Page snapshots require current Space authority");
    }
    const documentGeneration = page.documentGeneration;
    const frameId = page.mainFrameId;
    const loaderId = page.loaderId;
    if (frameId === undefined || loaderId === undefined) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Page document identity is unavailable");
    }
    const fence = () => {
      assertAuthority();
      if (Date.now() >= command.deadlineMs) {
        throw new ContractErrorException("DEADLINE_EXCEEDED", "Accessibility snapshot deadline expired");
      }
      if (this.pages.get(page.pageId) !== page || page.lifecycleState !== "open" ||
        page.documentGeneration !== documentGeneration ||
        page.mainFrameId !== frameId || page.loaderId !== loaderId ||
        command.expectedDocumentGeneration !== undefined &&
          command.expectedDocumentGeneration !== documentGeneration) {
        throw new ContractErrorException("REF_STALE", "Page changed while taking an accessibility snapshot");
      }
    };

    fence();
    const tree = await this.connection.send(
      "Accessibility.getFullAXTree",
      { frameId, depth: MAX_ACCESSIBILITY_SNAPSHOT_DEPTH + 1 },
      page.sessionId,
      command.deadlineMs - Date.now()
    );
    fence();

    // Confirm the renderer still exposes the same top-level document even if
    // its frame-navigation event is queued behind the AX response.
    const frameTree = await this.connection.send(
      "Page.getFrameTree", {}, page.sessionId, command.deadlineMs - Date.now()
    );
    const currentFrame = mainFrameIdentity(frameTree);
    fence();
    if (currentFrame.mainFrameId !== frameId || currentFrame.loaderId !== loaderId) {
      throw new ContractErrorException("REF_STALE", "Page navigated while taking an accessibility snapshot");
    }
    const snapshot = serializeAccessibilityTree(tree.result?.nodes, frameId);
    fence();
    return snapshot;
  }

  private async keyPress(command: CommandEnvelope, page: ChromiumPageTarget): Promise<void> {
    const params = asRecord(command.params);
    const key = requireString(params.key, "key");
    await this.connection.send(
      "Input.dispatchKeyEvent",
      { type: "keyDown", key },
      page.sessionId
    );
    await this.connection.send(
      "Input.dispatchKeyEvent",
      { type: "keyUp", key },
      page.sessionId
    );
  }

  private async mouseClick(
    command: CommandEnvelope,
    page: ChromiumPageTarget,
    observer?: ActionObserver
  ): Promise<void> {
    const params = asRecord(command.params);
    const x = requireFiniteNumber(params.x, "x");
    const y = requireFiniteNumber(params.y, "y");
    await observer?.targetResolved({ x, y });
    await this.mouseClickAt(x, y, page.sessionId);
  }

  private async mouseClickAt(x: number, y: number, sessionId: string): Promise<void> {
    await this.connection.send(
      "Input.dispatchMouseEvent",
      { type: "mouseMoved", x, y },
      sessionId
    );
    await this.connection.send(
      "Input.dispatchMouseEvent",
      { type: "mousePressed", x, y, button: "left", clickCount: 1 },
      sessionId
    );
    await this.connection.send(
      "Input.dispatchMouseEvent",
      { type: "mouseReleased", x, y, button: "left", clickCount: 1 },
      sessionId
    );
  }

  private async elementPoint(
    selector: string,
    deadlineMs: number,
    sessionId: string
  ): Promise<{ x: number; y: number; viewportWidth?: number; viewportHeight?: number }> {
    const expression = elementExpression(selector, `
      const rect = element.getBoundingClientRect();
      if (rect.width <= 0 || rect.height <= 0) {
        throw new Error("target_is_not_visible");
      }
      return {
        x: rect.left + rect.width / 2,
        y: rect.top + rect.height / 2,
        vw: window.innerWidth,
        vh: window.innerHeight
      };
    `);
    const result = await this.evaluateExpression(expression, deadlineMs, sessionId);
    if (!isRecord(result)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Click target has no box");
    }
    return {
      x: requireFiniteNumber(result.x, "x"),
      y: requireFiniteNumber(result.y, "y"),
      ...(typeof result.vw === "number" && result.vw > 0 ? { viewportWidth: result.vw } : {}),
      ...(typeof result.vh === "number" && result.vh > 0 ? { viewportHeight: result.vh } : {})
    };
  }

  private async evaluateExpression(
    expression: string,
    deadlineMs: number,
    sessionId: string
  ): Promise<unknown> {
    if (deadlineMs <= Date.now()) {
      throw new ContractErrorException("DEADLINE_EXCEEDED", "Runtime action deadline exceeded");
    }
    const response = await this.connection.send(
      "Runtime.evaluate",
      {
        expression,
        awaitPromise: true,
        returnByValue: true,
        userGesture: true
      },
      sessionId,
      deadlineMs - Date.now()
    );
    const result = asRecord(response.result?.result);
    const exception = response.result?.exceptionDetails;
    if (exception !== undefined) {
      const exceptionRecord = asRecord(exception);
      const exceptionValue = isRecord(exceptionRecord.exception)
        ? exceptionRecord.exception
        : undefined;
      throw new ContractErrorException(
        "INVALID_ARGUMENT",
        stringFromRecord(exceptionRecord, "text") ??
          (exceptionValue === undefined
            ? undefined
            : stringFromRecord(exceptionValue, "description")) ??
          "Runtime evaluation failed"
      );
    }
    return result.value;
  }

  private async captureScreenshot(
    requestId: string,
    page: ChromiumPageTarget
  ): Promise<void> {
    const response = await this.connection.send(
      "Page.captureScreenshot",
      {
        format: "png",
        fromSurface: true,
        captureBeyondViewport: true
      },
      page.sessionId
    );
    const data = requireString(asRecord(response.result).data, "screenshot data");
    this.artifacts.set(requestId, {
      contentType: "image/png",
      data: decodeBase64(data),
      fileName: requestId + ".png"
    });
  }

  private async ensureScreencast(page: ChromiumPageTarget): Promise<void> {
    if (page.screencastStarted) {
      return;
    }
    await this.connection.send(
      "Page.startScreencast",
      {
        format: "jpeg",
        quality: 75,
        maxWidth: this.config.viewportWidth,
        maxHeight: this.config.viewportHeight,
        everyNthFrame: 1,
        frameRate: 30
      },
      page.sessionId
    );
    page.screencastStarted = true;
  }

  private async stopScreencastIfIdle(page: ChromiumPageTarget): Promise<void> {
    if (
      !page.screencastStarted ||
      [...this.streamSinks].some((sink) => sink.pageId === page.pageId) ||
      [...this.activeRecordings.values()].some((recording) => recording.pageId === page.pageId)
    ) {
      return;
    }
    await this.connection.send("Page.stopScreencast", {}, page.sessionId).catch(() => undefined);
    page.screencastStarted = false;
  }

  private handleEvent(message: CdpMessage): void {
    if (message.method === "Target.targetCreated") {
      const info = message.params?.targetInfo;
      if (isRecord(info) && info.type === "page" && typeof info.targetId === "string") {
        void this.adoptOpenedPage(info as CdpTargetInfo).catch(() => undefined);
      }
      return;
    }
    if (message.method === "Page.javascriptDialogOpening" ||
      message.method === "Page.javascriptDialogClosed") {
      const pageId = message.sessionId === undefined ? undefined : this.pageIdsBySession.get(message.sessionId);
      const page = pageId === undefined ? undefined : this.pages.get(pageId);
      if (page?.lifecycleState === "open") {
        if (message.method === "Page.javascriptDialogOpening") {
          this.pageEvents.opened(page, message.params);
          page.viewer.dialogOpened();
        } else {
          this.pageEvents.closed(page, message.params);
          page.viewer.bump();
        }
      }
      return;
    }
    if (message.method === "Page.downloadWillBegin") {
      const pageId = message.sessionId === undefined ? undefined : this.pageIdsBySession.get(message.sessionId);
      if (pageId !== undefined) this.pages.get(pageId)?.viewer.downloadStarted();
      return;
    }
    if (message.method === "Target.targetDestroyed") {
      const targetId = message.params?.targetId;
      if (typeof targetId === "string") this.ownTargets.delete(targetId);
      const pageId = typeof targetId === "string"
        ? this.pageIdsByTarget.get(targetId)
        : undefined;
      const page = pageId === undefined ? undefined : this.pages.get(pageId);
      if (page !== undefined && page.lifecycleState === "open") {
        void this.markPageClosed(page);
      }
      return;
    }
    if (message.method === "Target.targetInfoChanged") {
      const targetInfo = message.params?.targetInfo;
      if (isRecord(targetInfo) && typeof targetInfo.targetId === "string") {
        const pageId = this.pageIdsByTarget.get(targetInfo.targetId);
        const page = pageId === undefined ? undefined : this.pages.get(pageId);
        if (page !== undefined) {
          this.updatePageInfo(page, targetInfo);
        }
      }
      return;
    }
    if (message.method === "Page.frameNavigated") {
      const pageId = message.sessionId === undefined
        ? undefined
        : this.pageIdsBySession.get(message.sessionId);
      const page = pageId === undefined ? undefined : this.pages.get(pageId);
      const frame = message.params?.frame;
      if (page !== undefined && isRecord(frame) && frame.parentId === undefined) {
        page.mainFrameId = stringFromRecord(frame, "id");
        const url = stringFromRecord(frame, "url");
        const loaderId = stringFromRecord(frame, "loaderId");
        if (url !== undefined) {
          page.url = url;
        }
        if (loaderId !== undefined && loaderId !== page.loaderId) {
          this.pageEvents.invalidate(page.pageId);
          page.loaderId = loaderId;
          page.documentGeneration += 1;
          if (page.input.holding) this.releaseHeld(page);
        }
        this.changed(page);
        this.viewerFrameSamplers.refresh(page.pageId);
        this.notifyNavigation();
      }
      return;
    }
    if (message.method === "Page.frameStartedLoading" ||
      message.method === "Page.frameStoppedLoading") {
      const pageId = message.sessionId === undefined ? undefined :
        this.pageIdsBySession.get(message.sessionId);
      const page = pageId === undefined ? undefined : this.pages.get(pageId);
      if (page?.mainFrameId !== undefined && page.mainFrameId === message.params?.frameId) {
        page.loading = message.method === "Page.frameStartedLoading";
        page.viewer.bump();
      }
      return;
    }
    if (message.method === "Page.navigatedWithinDocument") {
      const pageId = message.sessionId === undefined
        ? undefined
        : this.pageIdsBySession.get(message.sessionId);
      const page = pageId === undefined ? undefined : this.pages.get(pageId);
      const url = message.params === undefined
        ? undefined
        : stringFromRecord(message.params, "url");
      if (page !== undefined && url !== undefined) {
        page.transferNavigationGeneration = (page.transferNavigationGeneration ?? 0) + 1;
        page.url = url;
        this.changed(page);
        this.viewerFrameSamplers.refresh(page.pageId);
        this.notifyNavigation();
      }
      return;
    }
    if (message.method !== "Page.screencastFrame" || message.sessionId === undefined) {
      return;
    }
    const pageId = this.pageIdsBySession.get(message.sessionId);
    const page = pageId === undefined ? undefined : this.pages.get(pageId);
    if (page === undefined || page.lifecycleState !== "open") {
      return;
    }
    const params = message.params;
    if (params === undefined || typeof params.data !== "string") {
      return;
    }
    const frame = decodeBase64(params.data);
    if (typeof params.sessionId === "number" && Number.isSafeInteger(params.sessionId)) {
      void this.connection.send(
        "Page.screencastFrameAck",
        { sessionId: params.sessionId },
        page.sessionId
      ).catch(() => undefined);
    }
    for (const sink of this.streamSinks) {
      if (
        sink.pageId === page.pageId &&
        sink.controller.desiredSize !== null &&
        sink.controller.desiredSize > 0
      ) {
        sink.controller.enqueue(
          sink.format === "mjpeg" ? mjpegPacket(frame) : frame.slice()
        );
      }
    }
    for (const recording of this.activeRecordings.values()) {
      if (recording.pageId === page.pageId) {
        recording.sink.push(frame);
      }
    }
  }

  /**
   * A new tab. One with a known opener is that page's popup. Ctrl, Cmd and
   * middle clicks report no opener, so such a tab goes to the page that just
   * received one of those, unless we created the tab ourselves.
   */
  private async adoptOpenedPage(info: CdpTargetInfo): Promise<void> {
    const targetId = info.targetId!;
    let opener: ChromiumPageTarget | undefined;
    let foreground = true;
    if (typeof info.openerId === "string") {
      const openerId = this.pageIdsByTarget.get(info.openerId);
      opener = openerId === undefined ? undefined : this.pages.get(openerId);
      foreground = !opener?.viewer.recentGesture()?.background;
    } else {
      opener = [...this.pages.values()]
        .filter((page) => page.lifecycleState === "open" && page.viewer.recentGesture() !== undefined)
        .sort((a, b) => b.viewer.recentGesture()!.atMs - a.viewer.recentGesture()!.atMs)[0];
      if (opener === undefined) return;
      foreground = !opener.viewer.recentGesture()!.background;
      await Promise.allSettled(this.creatingTargets);
      if (this.ownTargets.has(targetId)) return;
    }
    if (opener === undefined || opener.lifecycleState !== "open") return;
    const openerAtCreation = {
      pageId: opener.pageId,
      sessionId: opener.sessionId,
      documentGeneration: opener.documentGeneration
    };
    const popup = await this.attachPageTarget(info);
    if (popup.lifecycleState !== "open") return;
    popup.openerPageId = opener.pageId;
    this.pageEvents.popup(openerAtCreation, popup.pageId, popup.url);
    await this.refreshPageInfo(popup).catch(() => undefined);
    opener.viewer.addOpened(popup.pageId, foreground);
    this.notifyNavigation();
  }

  private async startRecording(
    command: CommandEnvelope,
    page: ChromiumPageTarget
  ): Promise<void> {
    const params = asRecord(command.params);
    const format = params.format === undefined ? "webm" : requireString(params.format, "format");
    if (format !== "mp4" && format !== "webm") {
      throw new ContractErrorException("INVALID_ARGUMENT", "Recording format must be mp4 or webm");
    }
    const fps = params.fps === undefined ? 10 : requireFiniteNumber(params.fps, "fps");
    if (!Number.isInteger(fps) || fps < 1 || fps > 30) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Recording fps must be between 1 and 30");
    }
    const durationMs = params.durationMs === undefined
      ? 60_000
      : requireFiniteNumber(params.durationMs, "durationMs");
    if (!Number.isInteger(durationMs) || durationMs < 1 || durationMs > 60_000) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Recording duration must be 1-60000ms");
    }

    await this.ensureScreencast(page);
    const recordingId = "recording-" + this.nextRecordingId++;
    const descriptor: ChromiumRecordingDescriptor = {
      recordingId,
      format,
      contentType: format === "mp4" ? "video/mp4" : "video/webm",
      status: "recording",
      startedAtMs: Date.now()
    };
    const sink = await FfmpegRecordingSink.start(format, fps);
    const active: ActiveRecording = { descriptor, pageId: page.pageId, sink };
    active.timer = setTimeout(() => {
      void this.finishRecording(recordingId).catch(() => undefined);
    }, durationMs);
    this.activeRecordings.set(recordingId, active);
    this.recordingPageIds.set(recordingId, page.pageId);
    this.recordingRequests.set(command.requestId, descriptor);
  }

  private async stopRecording(
    command: CommandEnvelope,
    page: ChromiumPageTarget
  ): Promise<void> {
    const params = asRecord(command.params);
    const recordingId = requireString(params.recordingId, "recordingId");
    if (this.recordingPageIds.get(recordingId) !== page.pageId) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Recording belongs to another page");
    }
    const result = await this.finishRecording(recordingId);
    this.recordingRequests.set(command.requestId, result);
  }

  private async finishRecording(
    recordingId: string
  ): Promise<ChromiumRecordingDescriptor> {
    const finishing = this.recordingFinishes.get(recordingId);
    if (finishing !== undefined) {
      return finishing;
    }
    const active = this.activeRecordings.get(recordingId);
    if (active === undefined) {
      const completed = [...this.recordingRequests.values()].find((recording) =>
        recording.recordingId === recordingId && recording.status === "completed"
      );
      if (completed !== undefined) {
        return { ...completed };
      }
      throw new ContractErrorException("INVALID_ARGUMENT", "Recording is unavailable");
    }
    this.activeRecordings.delete(recordingId);
    if (active.timer !== undefined) {
      clearTimeout(active.timer);
    }
    const finishPromise = this.finalizeRecording(recordingId, active);
    this.recordingFinishes.set(recordingId, finishPromise);
    try {
      return await finishPromise;
    } finally {
      if (this.recordingFinishes.get(recordingId) === finishPromise) {
        this.recordingFinishes.delete(recordingId);
      }
    }
  }

  private async finalizeRecording(
    recordingId: string,
    active: ActiveRecording
  ): Promise<ChromiumRecordingDescriptor> {
    const data = await active.sink.finish();
    const artifactId = [this.config.artifactNamespace, recordingId, "artifact"]
      .filter((segment) => segment !== undefined)
      .join("-");
    this.artifacts.set(artifactId, {
      contentType: active.descriptor.contentType,
      data,
      fileName: recordingId + (active.descriptor.format === "mp4" ? ".mp4" : ".webm")
    });
    const result: ChromiumRecordingDescriptor = {
      ...active.descriptor,
      status: "completed",
      stoppedAtMs: Date.now(),
      artifactId,
      bytes: data.byteLength
    };
    for (const [requestId, descriptor] of this.recordingRequests) {
      if (descriptor.recordingId === recordingId) {
        this.recordingRequests.set(requestId, result);
      }
    }
    const page = this.pages.get(active.pageId);
    if (page !== undefined) {
      await this.stopScreencastIfIdle(page);
    }
    return result;
  }
}

export class CdpConnection {
  private isClosed = false;
  private readonly pending = new Map<number, CdpPendingReply>();
  private readonly observers = new Set<CdpEventObserver>();
  private nextId = 1;

  private constructor(private readonly socket: CdpSocket) {
    socket.addEventListener("message", (event) => this.receive(event.data));
    socket.addEventListener("close", () => this.closed());
  }

  /** For a transport that is open already, such as the DevTools pipes. */
  static over(socket: CdpSocket): CdpConnection {
    return new CdpConnection(socket);
  }

  static async connect(url: string): Promise<CdpConnection> {
    const socket = new WebSocket(url) as unknown as CdpSocket;
    await new Promise<void>((resolvePromise, reject) => {
      let settled = false;
      socket.addEventListener("open", () => {
        if (!settled) {
          settled = true;
          resolvePromise();
        }
      });
      socket.addEventListener("error", () => {
        if (!settled) {
          settled = true;
          reject(new Error("chromium_devtools_websocket_connect_failed"));
        }
      });
    });
    return new CdpConnection(socket);
  }

  async send(
    method: string,
    params: Record<string, unknown>,
    sessionId?: string,
    timeoutMs = 15_000
  ): Promise<CdpMessage> {
    // A message to a browser that is gone is dropped, so no answer would ever come.
    if (this.isClosed) throw new Error("chromium_devtools_connection_closed");
    const id = this.nextId++;
    const message: CdpMessage = { id, method, params };
    if (sessionId !== undefined) {
      message.sessionId = sessionId;
    }
    return new Promise<CdpMessage>((resolvePromise, reject) => {
      const timeout = setTimeout(() => {
        this.pending.delete(id);
        reject(new ContractErrorException(
          "DEADLINE_EXCEEDED",
          "Chromium DevTools command timed out"
        ));
      }, Math.max(1, timeoutMs));
      this.pending.set(id, { resolve: resolvePromise, reject, timeout, sessionId });
      this.socket.send(JSON.stringify(message));
    }).then((reply) => {
      if (reply.error !== undefined) {
        throw new CdpProtocolError(reply.error.code, reply.error.message ?? "chromium_devtools_command_failed");
      }
      return reply;
    });
  }

  observe(observer: CdpEventObserver): () => void {
    this.observers.add(observer);
    return () => this.observers.delete(observer);
  }

  close(): void {
    this.socket.close();
    this.closed();
  }

  /**
   * Gives up on what was asked of a session that is gone: a page that hangs
   * never answers, also once it is closed.
   */
  abandon(sessionId: string): void {
    for (const [id, pending] of this.pending) {
      if (pending.sessionId !== sessionId) continue;
      this.pending.delete(id);
      clearTimeout(pending.timeout);
      pending.reject(new ContractErrorException("REF_STALE", "The page was closed"));
    }
  }

  private receive(data: unknown): void {
    const text = dataToString(data);
    if (text === undefined) {
      return;
    }
    let message: CdpMessage;
    try {
      message = JSON.parse(text) as CdpMessage;
    } catch {
      return;
    }
    if (message.id !== undefined) {
      const pending = this.pending.get(message.id);
      if (pending !== undefined) {
        this.pending.delete(message.id);
        clearTimeout(pending.timeout);
        pending.resolve(message);
      }
      return;
    }
    for (const observer of [...this.observers]) {
      observer(message);
    }
  }

  private closed(): void {
    this.isClosed = true;
    for (const pending of this.pending.values()) {
      clearTimeout(pending.timeout);
      pending.reject(new Error("chromium_devtools_connection_closed"));
    }
    this.pending.clear();
  }
}

class FfmpegRecordingSink {
  private readonly queue: Uint8Array[] = [];
  private draining: Promise<void> | undefined;
  private closed = false;

  private constructor(
    private readonly process: ChromiumProcess,
    private readonly stdin: ChromiumProcessStdin,
    private readonly outputPath: string,
    private readonly temporaryDirectory: string
  ) {}

  static async start(
    format: "mp4" | "webm",
    fps: number
  ): Promise<FfmpegRecordingSink> {
    const temporaryDirectory = await mkdtemp(join(tmpdir(), "cloud-chrome-recording-"));
    const outputPath = join(temporaryDirectory, "recording." + format);
    try {
      await chmod(temporaryDirectory, 0o700);
      const outputFile = await open(outputPath, "wx", 0o600);
      await outputFile.close();
      const process = bunRuntime().spawn([
        "ffmpeg",
        "-hide_banner",
        "-loglevel",
        "error",
        "-f",
        "image2pipe",
        "-vcodec",
        "mjpeg",
        "-framerate",
        String(fps),
        "-i",
        "-",
        "-an",
        ...(format === "mp4"
          ? ["-c:v", "libx264", "-pix_fmt", "yuv420p", "-movflags", "+faststart"]
          : ["-c:v", "libvpx-vp9", "-pix_fmt", "yuv420p"]),
        "-y",
        outputPath
      ], {
        stdin: "pipe",
        stdout: "ignore",
        stderr: "ignore"
      });
      if (process.stdin === undefined) {
        process.kill("SIGTERM");
        if (process.exited !== undefined) {
          await process.exited;
        }
        throw new Error("ffmpeg_stdin_unavailable");
      }
      return new FfmpegRecordingSink(
        process,
        process.stdin,
        outputPath,
        temporaryDirectory
      );
    } catch (error) {
      await unlink(outputPath).catch(() => undefined);
      await rmdir(temporaryDirectory).catch(() => undefined);
      throw error;
    }
  }

  push(frame: Uint8Array): void {
    if (this.closed || this.queue.length >= 32) {
      return;
    }
    this.queue.push(frame.slice());
    if (this.draining === undefined) {
      this.draining = this.drain().finally(() => {
        this.draining = undefined;
      });
    }
  }

  async finish(): Promise<Uint8Array> {
    this.closed = true;
    try {
      if (this.draining !== undefined) {
        await this.draining;
      }
      while (this.queue.length > 0) {
        await this.stdin.write(this.queue.shift()!);
      }
      await this.stdin.end();
      const exitCode = this.process.exited === undefined
        ? 0
        : await this.process.exited;
      if (exitCode !== 0) {
        throw new Error("ffmpeg_recording_failed");
      }
      const data = await bunRuntime().file(this.outputPath).arrayBuffer();
      return new Uint8Array(data);
    } finally {
      await unlink(this.outputPath).catch(() => undefined);
      await rmdir(this.temporaryDirectory).catch(() => undefined);
    }
  }

  private async drain(): Promise<void> {
    while (!this.closed && this.queue.length > 0) {
      await this.stdin.write(this.queue.shift()!);
    }
  }
}

async function createPageTarget(connection: CdpConnection, url: string): Promise<CdpTargetInfo> {
  const response = await connection.send("Target.createTarget", { url });
  return {
    targetId: requireString(response.result?.targetId, "created targetId"),
    type: "page",
    url
  };
}

function validateConfig(config: ChromiumRuntimeConfig): void {
  if (config.executablePath.trim().length === 0) {
    throw new Error("chromium_executable_path_required");
  }
  if (!config.userDataDir.startsWith("/")) {
    throw new Error("chromium_user_data_dir_must_be_absolute");
  }
  if (!Number.isInteger(config.cdpPort) || config.cdpPort < 0 || config.cdpPort > 65_535) {
    throw new Error("chromium_cdp_port_invalid");
  }
  if (!Number.isInteger(config.viewportWidth) || config.viewportWidth <= 0) {
    throw new Error("chromium_viewport_width_invalid");
  }
  if (!Number.isInteger(config.viewportHeight) || config.viewportHeight <= 0) {
    throw new Error("chromium_viewport_height_invalid");
  }
  if (config.initialPageId !== undefined && config.initialPageId.trim().length === 0) {
    throw new Error("chromium_initial_page_id_invalid");
  }
}

function chromiumArguments(config: ChromiumRuntimeConfig): readonly string[] {
  const args = [
    config.executablePath,
    `--user-data-dir=${config.userDataDir}`,
    ...(config.devToolsPipe
      ? ["--remote-debugging-pipe"]
      : [`--remote-debugging-port=${config.cdpPort}`, "--remote-debugging-address=127.0.0.1"]),
    "--no-first-run",
    "--no-default-browser-check",
    `--window-size=${config.viewportWidth},${config.viewportHeight}`
  ];
  if (config.profileDirectory !== undefined) {
    args.push(`--profile-directory=${config.profileDirectory}`);
  }
  if (config.headless) {
    args.push("--headless=new");
  }
  if (config.noSandbox) {
    args.push("--no-sandbox");
  }
  args.push(...config.extraArguments ?? []);
  args.push("about:blank");
  return args;
}

async function connectOverPort(
  userDataDir: string,
  config: ChromiumRuntimeConfig,
  browserProcess: ChromiumProcess
): Promise<{ connection: CdpConnection; port: number }> {
  const endpoint = await waitForDevToolsEndpoint(
    userDataDir, config.cdpPort, config.startupTimeoutMs, browserProcess.exited
  );
  const version = endpoint.version;
  if (version.webSocketDebuggerUrl === undefined) {
    throw new Error("chromium_devtools_websocket_url_missing");
  }
  const devToolsSocketUrl = new URL(version.webSocketDebuggerUrl);
  if (
    devToolsSocketUrl.protocol !== "ws:" ||
    devToolsSocketUrl.hostname !== "127.0.0.1" ||
    Number(devToolsSocketUrl.port) !== endpoint.port
  ) {
    throw new Error("chromium_devtools_websocket_url_invalid");
  }
  return { connection: await CdpConnection.connect(devToolsSocketUrl.toString()), port: endpoint.port };
}

/** With pipes there is no address to wait for: a first answer says the browser is ready. */
async function connectOverPipe(browserProcess: ChromiumProcess, timeoutMs: number): Promise<CdpConnection> {
  const pipe = browserProcess.devToolsPipe;
  if (pipe === undefined || browserProcess.exited === undefined) {
    throw new Error("chromium_devtools_pipe_missing");
  }
  const exited = browserProcess.exited;
  const connection = CdpConnection.over(devToolsPipeSocket(pipe.input, pipe.output));
  const gone = exited.then(() => { throw new Error("chromium_exited_before_devtools_ready"); });
  await Promise.race([gone, connection.send("Browser.getVersion", {}, undefined, timeoutMs)]);
  // `flock` holds the pipes open while it runs, so only the exit ends the connection.
  void exited.then(() => connection.close(), () => connection.close());
  return connection;
}

/** DevTools over pipes: every message ends with a zero byte and may arrive in pieces. */
export function devToolsPipeSocket(input: Writable, output: Readable): CdpSocket {
  const listeners = new Map<string, Array<(event: { data?: unknown }) => void>>();
  const emit = (type: string, event: { data?: unknown }) => {
    for (const listener of listeners.get(type) ?? []) listener(event);
  };
  let parts: Buffer[] = [];
  let closed = false;
  const closedOnce = () => {
    if (closed) return;
    closed = true;
    parts = [];
    emit("close", {});
  };
  output.on("data", (chunk: Buffer) => {
    let start = 0;
    for (let end = chunk.indexOf(0); end !== -1; end = chunk.indexOf(0, start)) {
      parts.push(chunk.subarray(start, end));
      // Joined before decoding, so a character split between two reads stays whole.
      const message = Buffer.concat(parts).toString("utf8");
      parts = [];
      start = end + 1;
      emit("message", { data: message });
    }
    if (start < chunk.length) parts.push(chunk.subarray(start));
  });
  for (const event of ["end", "close", "error"]) output.on(event, closedOnce);
  input.on("error", closedOnce);
  return {
    addEventListener(type, listener) {
      const list = listeners.get(type) ?? [];
      list.push(listener);
      listeners.set(type, list);
    },
    send(data) {
      if (!closed) input.write(data + "\0");
    },
    close() {
      input.destroy();
      output.destroy();
    }
  };
}

async function waitForDevToolsEndpoint(
  userDataDir: string,
  configuredPort: number,
  timeoutMs: number,
  exited?: Promise<number>
): Promise<{ port: number; version: CdpVersion }> {
  const processExit = new AbortController();
  void exited?.then(() => processExit.abort(new Error("chromium_exited_before_devtools_ready")));
  const signal = AbortSignal.any([processExit.signal, AbortSignal.timeout(timeoutMs)]);
  let lastError = "chromium_devtools_startup_timeout";
  while (!signal.aborted) {
    try {
      let port = configuredPort;
      if (port === 0) {
        const activePort = await readFile(join(userDataDir, "DevToolsActivePort"), "utf8");
        port = Number(activePort.split(/\r?\n/, 1)[0]);
        if (!Number.isInteger(port) || port <= 0 || port > 65_535) {
          throw new Error("chromium_devtools_active_port_invalid");
        }
      }
      const response = await fetch(`http://127.0.0.1:${port}/json/version`, { redirect: "error", signal });
      if (response.ok) {
        const version = await response.json() as CdpVersion;
        signal.throwIfAborted();
        return { port, version };
      }
      lastError = `chromium_devtools_http_${response.status}`;
    } catch (error) {
      lastError = error instanceof Error ? error.message : String(error);
    }
    if (!signal.aborted) await sleep(50);
  }
  processExit.signal.throwIfAborted();
  throw new Error(lastError);
}

async function stopChromiumProcess(process: ChromiumProcess): Promise<void> {
  try {
    process.kill("SIGTERM");
  } catch {
    // It may already have exited; check the exit promise before giving up.
  }
  if (process.exited === undefined) {
    return;
  }

  const exitedGracefully = await waitForExitOrTimeout(process.exited, 3_000);
  if (exitedGracefully) {
    return;
  }
  try {
    process.kill("SIGKILL");
  } catch {
    // The child may have exited while SIGKILL was being sent.
  }
  if (!await waitForExitOrTimeout(process.exited, 3_000)) {
    throw new Error("chromium_process_exit_timeout");
  }
}

function waitForExitOrTimeout(exited: Promise<number>, timeoutMs: number): Promise<boolean> {
  return new Promise((resolve) => {
    const timer = setTimeout(() => resolve(false), timeoutMs);
    void exited.then(
      () => {
        clearTimeout(timer);
        resolve(true);
      },
      () => {
        clearTimeout(timer);
        resolve(true);
      }
    );
  });
}

function isNodeError(error: unknown, code: string): boolean {
  return typeof error === "object" && error !== null && "code" in error && error.code === code;
}

function bunRuntime(): BunRuntime {
  const bun = (globalThis as { Bun?: BunRuntime }).Bun;
  if (bun === undefined) {
    throw new Error("bun_runtime_required");
  }
  return bun;
}

const VIEWER_CLIPBOARD_LIMIT = 16_384;
const MAX_ACTIVE_TAB_SCAN = 64;

function viewerClipboardExpression(text: string | undefined): string {
  // Evaluate the editable-target/password check and edit in a single isolated
  // world task. Input.insertText in a second protocol call would leave a window
  // in which the page could change the focused destination.
  const operation = text === undefined ? `
    const selection = field instanceof HTMLInputElement || field instanceof HTMLTextAreaElement
      ? field.value.slice(field.selectionStart ?? 0, field.selectionEnd ?? 0)
      : window.getSelection()?.toString() ?? '';
    return selection.length > 0 && selection.length <= ${VIEWER_CLIPBOARD_LIMIT}
      ? {status:'applied', text:selection} : {status:'invalid'};
  ` : `
    const editable = field instanceof HTMLTextAreaElement
      ? !field.readOnly && !field.disabled
      : field instanceof HTMLInputElement &&
        ['search','tel','text','url'].includes(field.type) && !field.readOnly && !field.disabled;
    return editable && document.execCommand('insertText', false, ${JSON.stringify(text)})
      ? {status:'applied'} : {status:'invalid'};
  `;
  return `(() => {
    const field = document.activeElement;
    if (field instanceof HTMLInputElement && field.type === 'password') {
      return {status:'password'};
    }
    // Focus in a nested context needs a separate scoped frame selection.
    if (field instanceof HTMLIFrameElement || field?.shadowRoot?.activeElement) {
      return {status:'invalid'};
    }
    ${operation}
  })()`;
}

/**
 * Turns on what a page reports. A page can hang from its first script on, and
 * then answers none of this: whoever attaches it goes on without the answer, or
 * that page would hold up every other tab, could not be closed, and as a
 * restored tab would keep the browser from starting.
 */
async function enablePage(connection: CdpConnection, sessionId: string): Promise<PageIdentity> {
  const ask = (method: string, params: Record<string, unknown> = {}) =>
    connection.send(method, params, sessionId, UNTIL_CLOSED_MS);
  await ask("Page.enable");
  await ask("Runtime.enable");
  await ask("DOM.enable");
  await ask("Page.setLifecycleEventsEnabled", { enabled: true });
  return mainFrameIdentity(await ask("Page.getFrameTree"));
}

/** The answer, or nothing when it takes longer than `waitMs`. */
async function answerWithin<T>(answer: Promise<T>, waitMs: number): Promise<T | undefined> {
  let timer: ReturnType<typeof setTimeout> | undefined;
  try {
    return await Promise.race([answer, new Promise<undefined>((resolve) => {
      timer = setTimeout(() => resolve(undefined), waitMs);
    })]);
  } finally {
    clearTimeout(timer);
  }
}

type PageIdentity = Pick<ChromiumPageTarget, "mainFrameId" | "loaderId">;

function mainFrameIdentity(reply: CdpMessage): PageIdentity {
  const tree = reply.result?.frameTree;
  if (!isRecord(tree) || !isRecord(tree.frame)) {
    return {};
  }
  return {
    mainFrameId: stringFromRecord(tree.frame, "id"),
    loaderId: stringFromRecord(tree.frame, "loaderId")
  };
}

function serializeAccessibilityTree(value: unknown, mainFrameId: string): AccessibilitySnapshot {
  if (!Array.isArray(value)) {
    throw new ContractErrorException("RUNTIME_REPLACED", "Chromium accessibility tree is unavailable");
  }
  // getFullAXTree starts with the requested document root and returns its
  // descendants in breadth-first order. Follow only edges from that root.
  const root = value[0];
  if (!isRecord(root) || typeof root.nodeId !== "string" ||
    accessibilityValue(root.role)?.toLowerCase() !== "rootwebarea" || root.frameId !== mainFrameId) {
    throw new ContractErrorException("REF_STALE", "Accessibility root no longer matches the main frame");
  }
  const nodesById = new Map<string, Record<string, unknown>>();
  for (const node of value.slice(0, MAX_ACCESSIBILITY_TREE_SCAN_NODES)) {
    if (isRecord(node) && typeof node.nodeId === "string") nodesById.set(node.nodeId, node);
  }
  const pending = [{ id: root.nodeId, depth: 0 }];
  const visited = new Set<string>();
  const nodes: AccessibilitySnapshotNode[] = [];
  let truncated = value.length > MAX_ACCESSIBILITY_TREE_SCAN_NODES;
  while (pending.length && nodes.length < MAX_ACCESSIBILITY_SNAPSHOT_NODES) {
    const { id, depth } = pending.pop()!;
    if (visited.has(id)) continue;
    visited.add(id);
    const node = nodesById.get(id);
    if (!node) {
      truncated = true;
      continue;
    }
    const role = accessibilityValue(node.role);
    if (node.frameId && node.frameId !== mainFrameId) continue;
    if (node.ignored !== true && role) {
      const name = boundedAccessibilityText(accessibilityValue(node.name) ?? "", MAX_ACCESSIBILITY_SNAPSHOT_NAME_LENGTH);
      nodes.push({ role: boundedAccessibilityText(role, 64), ...(name ? { name } : {}), depth });
    }
    const children = node.childIds;
    if (!Array.isArray(children) || !children.length) continue;
    // Chromium can expose the contents of an input as descendant StaticText.
    const editable = Array.isArray(node.properties) && node.properties.some(prop =>
      isRecord(prop) && prop.name === "editable" && isRecord(prop.value) && prop.value.value);
    if (editable || ["textbox", "searchbox", "combobox", "spinbutton", "slider",
      "iframe", "iframepresentational"].includes(role?.toLowerCase() ?? "")) continue;
    if (depth >= MAX_ACCESSIBILITY_SNAPSHOT_DEPTH) {
      truncated = true;
      continue;
    }
    const count = Math.min(children.length, MAX_ACCESSIBILITY_TREE_SCAN_NODES - pending.length);
    if (count < children.length) truncated = true;
    for (let index = count - 1; index >= 0; index--) {
      if (typeof children[index] === "string") pending.push({ id: children[index], depth: depth + 1 });
    }
  }
  return { nodes, truncated: truncated || pending.length > 0 };
}

function accessibilityValue(value: unknown): string | undefined {
  if (typeof value === "string") return value;
  if (isRecord(value) && typeof value.value === "string") return value.value;
  return undefined;
}

function boundedAccessibilityText(value: string, maxLength: number): string {
  return Array.from(value.replace(/[\u0000-\u001f\u007f]/g, " ").trim())
    .slice(0, maxLength)
    .join("");
}

function viewerSurfaceRevision(page: ChromiumPageTarget): number {
  return page.documentGeneration + (page.transferNavigationGeneration ?? 0) + (page.viewportRevision ?? 0);
}

function requireViewerAuthority(page: ChromiumPageTarget, assertAuthority?: () => void): void {
  if (assertAuthority === undefined) {
    throw new ContractErrorException("NOT_AUTHORIZED", "Viewer commands require a lease authority check");
  }
  assertAuthority();
  if (page.lifecycleState !== "open") {
    throw new ContractErrorException("REF_STALE", "Viewer page has closed");
  }
}

function assertViewerEffect(
  command: CommandEnvelope,
  page: ChromiumPageTarget,
  params: Record<string, unknown>,
  assertAuthority?: () => void
): void {
  requireViewerAuthority(page, assertAuthority);
  if (command.expectedDocumentGeneration !== page.documentGeneration ||
    params.surfaceRevision !== viewerSurfaceRevision(page)) {
    throw new ContractErrorException("REF_STALE", "Viewer document or viewport changed");
  }
  if (page.loading === true) {
    throw new ContractErrorException("REF_STALE", "Viewer page is still navigating");
  }
}

function requireViewerNavigationUrl(value: unknown, allowBlank = false): string {
  if (allowBlank && value === "about:blank") {
    return value;
  }
  if (typeof value === "string" && value.length <= 4096) {
    try {
      const url = new URL(value);
      if ((url.protocol === "http:" || url.protocol === "https:") && !url.username && !url.password) {
        return url.href;
      }
    } catch {
      // Report malformed and disallowed URLs with the same stable error.
    }
  }
  throw new ContractErrorException("INVALID_ARGUMENT", "Viewer navigation requires an HTTP(S) URL");
}

function visibleViewerUrl(value: string): string {
  try {
    const url = new URL(value);
    if (url.protocol === "http:" || url.protocol === "https:") {
      url.username = "";
      url.password = "";
      return url.href.length <= 4096 ? url.href : url.origin;
    }
    return url.href === "about:blank" ? url.href : url.protocol;
  } catch {
    return "";
  }
}

function viewerCoordinate(value: unknown, field: string): number {
  const coordinate = requireFiniteNumber(value, field);
  if (coordinate < 0 || coordinate >= 1) {
    throw new ContractErrorException("INVALID_ARGUMENT", `${field} is outside the viewer surface`);
  }
  return coordinate;
}

function viewerWheelDelta(value: unknown, field: string): number {
  const delta = requireFiniteNumber(value, field);
  if (Math.abs(delta) > 1200) {
    throw new ContractErrorException("INVALID_ARGUMENT", `${field} is outside the viewer wheel limit`);
  }
  return delta;
}

function viewerDimension(value: unknown, field: string, min: number, max: number): number {
  const dimension = requireFiniteNumber(value, field);
  if (!Number.isInteger(dimension) || dimension < min || dimension > max) {
    throw new ContractErrorException("INVALID_ARGUMENT", `${field} is outside the viewer dimension limit`);
  }
  return dimension;
}

function asRecord(value: unknown): Record<string, unknown> {
  if (typeof value !== "object" || value === null || Array.isArray(value)) {
    throw new ContractErrorException("INVALID_ARGUMENT", "Command result must be an object");
  }
  return value as Record<string, unknown>;
}

function isRecord(value: unknown): value is Record<string, unknown> {
  return typeof value === "object" && value !== null && !Array.isArray(value);
}

function requireString(value: unknown, field: string): string {
  if (typeof value !== "string" || value.trim().length === 0) {
    throw new ContractErrorException("INVALID_ARGUMENT", field + " must not be empty");
  }
  return value;
}

function requireFiniteNumber(value: unknown, field: string): number {
  if (typeof value !== "number" || !Number.isFinite(value)) {
    throw new ContractErrorException("INVALID_ARGUMENT", field + " must be finite");
  }
  return value;
}

function selectorString(value: unknown): string {
  if (typeof value === "string") {
    return requireString(value, "selector");
  }
  const selector = asRecord(value);
  const kind = requireString(selector.kind, "selector.kind");
  if (kind === "css") {
    return requireString(selector.value, "selector.value");
  }
  if (kind === "text") {
    return "text=" + requireString(selector.value, "selector.value");
  }
  if (kind === "role") {
    const role = requireString(selector.role, "selector.role");
    return selector.name === undefined
      ? "role=" + role
      : "role=" + role + "[name=" + requireString(selector.name, "selector.name") + "]";
  }
  throw new ContractErrorException(
    "INVALID_ARGUMENT",
    "Real Chromium CDP runtime does not accept ref selectors"
  );
}

function waitConditionSelector(condition: string): string {
  const value = condition.trim();
  if (value.startsWith("text:") || value.startsWith("text=")) {
    const text = value.slice(5);
    if (text.length === 0 || /[\u0000-\u001f\u007f]/.test(text)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Wait text condition is invalid");
    }
    return "text=" + text;
  }
  if (value.startsWith("css:") || value.startsWith("css=")) {
    const css = value.slice(4).trim();
    if (css.length === 0) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Wait CSS condition is invalid");
    }
    return css;
  }
  if (value.startsWith("role:") || value.startsWith("role=")) {
    const role = value.slice(5).trim();
    if (!/^[A-Za-z][A-Za-z0-9_-]*(?:\[name=(?:"[^"\u0000-\u001f]*"|'[^'\u0000-\u001f]*'|[A-Za-z0-9 _-]+)\])?$/.test(role)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Wait role condition is invalid");
    }
    return "role=" + role;
  }
  if (value.startsWith("ref:") || value.startsWith("ref=")) {
    throw new ContractErrorException("INVALID_ARGUMENT", "Wait conditions do not accept short-lived refs");
  }
  return value;
}

function stringFromRecord(record: Record<string, unknown>, field: string): string | undefined {
  return typeof record[field] === "string" ? record[field] as string : undefined;
}

function elementExpression(selector: string, body: string): string {
  const encodedSelector = JSON.stringify(selector);
  return `(() => {
    const selector = ${encodedSelector};
    const roleMatch = selector.match(/^role=([^[]+)(?:\\[name=(.*)\\])?$/);
    let element;
    if (roleMatch) {
      const role = roleMatch[1];
      const rawName = roleMatch[2];
      const name = rawName !== undefined &&
        (rawName.startsWith(String.fromCharCode(34)) || rawName.startsWith("'"))
        ? rawName.slice(1, -1)
        : rawName;
      const candidates = Array.from(document.querySelectorAll(
        role === "button" ? "button,[role=button]" : "[role=" + role + "]"
      ));
      element = name === undefined
        ? candidates[0]
        : candidates.find((candidate) =>
          (candidate.getAttribute("aria-label") || candidate.textContent || "").trim() === name
        );
    } else if (selector.startsWith("text=")) {
      const text = selector.slice(5);
      element = Array.from(document.querySelectorAll("body *")).find((candidate) =>
        (candidate.textContent || "").trim() === text
      );
    } else {
      element = document.querySelector(selector);
    }
    if (!element) {
      throw new Error("target_not_found");
    }
    ${body}
  })()`;
}

function selectorPresenceExpression(selector: string): string {
  const encodedSelector = JSON.stringify(selector);
  return `(() => {
    const selector = ${encodedSelector};
    const roleMatch = selector.match(/^role=([^[]+)(?:\\[name=(.*)\\])?$/);
    let element;
    if (roleMatch) {
      const role = roleMatch[1];
      const rawName = roleMatch[2];
      const name = rawName !== undefined &&
        (rawName.startsWith(String.fromCharCode(34)) || rawName.startsWith("'"))
        ? rawName.slice(1, -1)
        : rawName;
      const candidates = Array.from(document.querySelectorAll(
        role === "button" ? "button,[role=button]" : "[role=" + role + "]"
      ));
      element = name === undefined
        ? candidates[0]
        : candidates.find((candidate) =>
          (candidate.getAttribute("aria-label") || candidate.textContent || "").trim() === name
        );
    } else if (selector.startsWith("text=")) {
      const text = selector.slice(5);
      element = Array.from(document.querySelectorAll("body *")).find((candidate) =>
        (candidate.textContent || "").trim() === text
      );
    } else {
      element = document.querySelector(selector);
    }
    return Boolean(element);
  })()`;
}

function decodeBase64(value: string): Uint8Array {
  const binary = atob(value);
  const bytes = new Uint8Array(binary.length);
  for (let index = 0; index < binary.length; index += 1) {
    bytes[index] = binary.charCodeAt(index);
  }
  return bytes;
}

function mjpegPacket(frame: Uint8Array): Uint8Array {
  const header = new TextEncoder().encode(
    `--cloud-chrome-frame\r\nContent-Type: image/jpeg\r\nContent-Length: ${frame.byteLength}\r\n\r\n`
  );
  const trailer = new TextEncoder().encode("\r\n");
  const packet = new Uint8Array(header.byteLength + frame.byteLength + trailer.byteLength);
  packet.set(header, 0);
  packet.set(frame, header.byteLength);
  packet.set(trailer, header.byteLength + frame.byteLength);
  return packet;
}

function dataToString(data: unknown): string | undefined {
  if (typeof data === "string") {
    return data;
  }
  if (data instanceof ArrayBuffer) {
    return new TextDecoder().decode(data);
  }
  return undefined;
}

function sleep(milliseconds: number): Promise<void> {
  return new Promise((resolvePromise) => setTimeout(resolvePromise, milliseconds));
}
