import {
  ContractErrorException,
  DEFAULT_MAX_COMMAND_DEADLINE_MS,
  sanitizeTaskName,
  validateCommandEnvelope,
  type ActionPosition,
  type CommandEnvelope,
  type ContractErrorCode,
  type ControlRefusal,
  type ElementFailure,
  type PageSummary,
  type Receipt
} from "@cloud-chrome/contracts";
import type { ActionHandle, ControlViewService } from "./control-view";
import { LeaseService } from "./leases";
import { TaskRegistry } from "./tasks";
import { FileGrantService } from "./file-grants";
import { LocalNativeFixture } from "./local-native-fixture";
import { createHash } from "node:crypto";
import type { ViewerCaptureScheduler } from "./viewer-frame-scope";

export interface LocalCommandPrincipal {
  subjectId: string;
  teamId: string;
}

export interface LocalCommandDispatchOptions {
  signal?: AbortSignal;
}

export interface LocalCommandTransportOptions {
  tasks?: TaskRegistry;
  fileGrants?: FileGrantService;
  nativeFixture?: LocalNativeFixture;
  nativeRuntime?: NativeCommandRuntime;
  nowMs?: () => number;
  assertSessionActive?: () => void;
  viewerObserver?: {
    spaceId: string;
    pageId: string;
    assertAuthority: (command: CommandEnvelope) => void;
  };
  onApplied?: (command: CommandEnvelope) => void;
  onTaskChanged?: () => Promise<void>;
  /** Adds the person-in-control, takeover and snapshot-required refusals and tracks agent actions. */
  controlView?: ControlViewService;
  /**
   * For a transport that lives for weeks: keep no copies of commands, and drop
   * each stored answer once its command's deadline has passed. The same command
   * sent after that is refused for its deadline, so it cannot run twice.
   */
  boundedMemory?: boolean;
}

/**
 * Handed to a runtime that can tell where an action lands before it lands, so the
 * browser can glide a cursor there. Never required: a runtime that does not call
 * it still works, and a failure to present never fails the action.
 */
export interface ActionObserver {
  targetResolved(target: ActionPosition): Promise<void>;
}

/** An agent action the control view refused, carrying the reason for the receipt. */
export class ControlRefusalError extends ContractErrorException {
  constructor(code: ContractErrorCode, readonly refusal: ControlRefusal) {
    super(code, refusal.message);
  }
}

/** An element command that did nothing, carrying the reason for the receipt. */
export class ElementFailureError extends ContractErrorException {
  constructor(readonly failure: ElementFailure) {
    super("INVALID_ARGUMENT", "Element command failed: " + failure.reason);
  }
}

export interface CommandArtifact {
  contentType: string;
  data: Uint8Array;
  fileName: string;
}

export interface NativeCommandResult {
  eventCursor?: number;
  result?: unknown;
  /** Where the action landed (for example a click), when the runtime knows. Never part of the receipt. */
  target?: ActionPosition;
}

export interface RecordingDescriptor {
  recordingId: string;
  format: "mp4" | "webm";
  contentType: string;
  status: "recording" | "completed";
  startedAtMs: number;
  stoppedAtMs?: number;
  artifactId?: string;
  bytes?: number;
}

export interface NativeCommandRuntime {
  apply(
    command: CommandEnvelope,
    assertAuthority?: () => void,
    observer?: ActionObserver
  ): Promise<NativeCommandResult>;
  artifactFor?(requestId: string, spaceId?: string): CommandArtifact | undefined;
  artifactById?(artifactId: string): CommandArtifact | undefined;
  recordingFor?(requestId: string, spaceId?: string): RecordingDescriptor | undefined;
  openMjpegStream?(
    spaceId: string,
    pageId: string,
    expectedRuntimeGeneration: number
  ): Promise<ReadableStream<Uint8Array> | undefined> | undefined;
  openJpegFrameStream?(
    spaceId: string,
    pageId: string,
    expectedRuntimeGeneration: number
  ): Promise<ReadableStream<Uint8Array> | undefined> | undefined;
  openTaggedJpegFrameStream?(
    spaceId: string,
    pageId: string,
    expectedRuntimeGeneration: number,
    scheduleCapture?: ViewerCaptureScheduler
  ): Promise<ReadableStream<Uint8Array> | undefined> | undefined;
  runtimeGenerationFor?(spaceId: string): number | undefined;
  stop?(): Promise<void>;
}

interface CachedReceipt {
  fingerprint: string;
  receipt: Receipt;
}

const PAGE_METHODS = new Set([
  "pages.list",
  "pages.create",
  "page.activate",
  "page.close",
  "page.goto",
  "page.snapshot",
  "page.screenshot",
  "page.click",
  "page.fill",
  "page.element_snapshot",
  "page.element_click",
  "page.element_fill",
  "page.element_select",
  "page.element_press",
  "page.key_press",
  "page.mouse_click",
  "page.evaluate",
  "page.wait_for",
  "page.stream",
  "page.recording.start",
  "page.recording.stop",
  "page.dialog.accept",
  "page.dialog.dismiss",
  "page.file_chooser.set_files",
  "page.file_upload",
  "page.file_download",
  "page.frame_snapshot",
  "page.frame_click",
  "page.frame_fill",
  "page.download.save",
  "page.download.cancel"
]);

export const VIEWER_COMMAND_METHODS: ReadonlySet<string> = new Set([
  "page.viewer_state",
  "page.viewer_navigate",
  "page.viewer_input",
  "page.viewer_dialog",
  "page.viewer_resize",
  "page.viewer_clipboard",
  "page.viewer_file_upload",
  "page.viewer_file_download"
]);

const TASK_MUTATIONS = new Set([
  "task.create",
  "task.interrupt",
  "task.resume",
  "task.page.bind",
  "task.page.adopt",
  "task.page.release",
  "task.finish",
  "task.cancel"
]);

/**
 * Deterministic local command boundary for SDK/CLI tests.
 *
 * This performs envelope, Space ACL, lease, idempotency, and Task checks. It
 * records page commands as applied after those checks and can delegate them
 * to the deterministic LocalNativeFixture; without that optional fixture it
 * remains a routing-only transport.
 */
export class LocalCommandTransport {
  readonly appliedCommands: CommandEnvelope[] = [];
  private readonly receipts = new Map<string, CachedReceipt>();
  private readonly pendingReceipts = new Map<string, {
    fingerprint: string;
    promise: Promise<Receipt>;
  }>();
  private readonly nowMs: () => number;
  private readonly downloadReceiptKeys = new Set<string>();
  /** Command deadlines of stored answers, kept only with `boundedMemory`. */
  private readonly receiptDeadlines = new Map<string, number>();
  private receiptSweep: ReturnType<typeof setTimeout> | undefined;
  // Page IDs are stable only within one runtime generation. Entries missed
  // due to a restart or an unknown creation outcome are never auto-closed.
  private readonly taskPageOrigins = new Map<string, { generation: number; pageIds: Set<string> }>();
  private readonly taskTabOperations = new Map<string, Promise<void>>();
  private readonly finishingTasks = new Set<string>();

  constructor(
    private readonly leases: LeaseService,
    private readonly principal: LocalCommandPrincipal,
    private readonly options: LocalCommandTransportOptions = {}
  ) {
    this.nowMs = options.nowMs ?? (() => Date.now());
  }

  async send<TParams>(
    command: CommandEnvelope<TParams>,
    dispatchOptions: LocalCommandDispatchOptions = {}
  ): Promise<Receipt> {
    if (dispatchOptions.signal?.aborted) {
      return cancelledReceipt(command);
    }
    if (command.method === "browser.events.read" || command.method === "page.viewer_state" ||
      (command.method === "page.viewer_clipboard" &&
        typeof command.params === "object" && command.params !== null &&
        "operation" in command.params && command.params.operation === "copy")) {
      return this.queryCurrent(command);
    }
    if (command.method === "page.viewer_resize" || (command.method === "page.viewer_input" &&
      (command.params as { type?: unknown } | undefined)?.type === "events")) {
      return this.applyUnrecorded(command);
    }
    if (isFileDownload(command.method)) {
      const authority = this.validateCurrentCommand(command);
      if (authority.status !== "applied") {
        return authority;
      }
    }

    const fingerprint = fingerprintCommand(command);
    const receiptKey = commandReceiptKey(command);
    this.dropExpiredAnswers();
    const cached = this.receipts.get(receiptKey);
    if (cached !== undefined) {
      if (cached.fingerprint !== fingerprint) {
        return failedReceipt(command, "INVALID_ARGUMENT");
      }
      return cached.receipt;
    }

    const pending = this.pendingReceipts.get(receiptKey);
    if (pending !== undefined) {
      if (pending.fingerprint !== fingerprint) {
        return failedReceipt(command, "INVALID_ARGUMENT");
      }
      return pending.promise;
    }

    this.rememberDeadline(receiptKey, command.deadlineMs);
    const promise = this.applyAndRemember(command, fingerprint, receiptKey);
    this.pendingReceipts.set(receiptKey, { fingerprint, promise });
    try {
      return await promise;
    } finally {
      if (this.pendingReceipts.get(receiptKey)?.promise === promise) {
        this.pendingReceipts.delete(receiptKey);
      }
    }
  }

  private async queryCurrent(command: CommandEnvelope): Promise<Receipt> {
    const authority = this.validateCurrentCommand(command);
    if (authority.status !== "applied") {
      return authority;
    }
    try {
      const runtime = await this.apply(command, this.nowMs());
      const latest = this.validateCurrentCommand(command, { admit: false });
      return latest.status !== "applied" ? latest : {
        ...latest,
        result: command.method === "page.viewer_state" ? {
          ...asRecord(runtime.result),
          canControl: this.leases.get(command.spaceId)?.holder === "human"
        } : runtime.result
      };
    } catch (error) {
      return failedReceipt(command, errorCode(error), authority.runtimeGeneration);
    }
  }

  /**
   * Viewer input and sizing come many times a second. They are not kept as
   * receipts or in `appliedCommands`; input has its own `seq` against replays.
   */
  private async applyUnrecorded(command: CommandEnvelope): Promise<Receipt> {
    const authority = this.validateCurrentCommand(command);
    if (authority.status !== "applied") {
      return authority;
    }
    try {
      const { result } = await this.apply(command, this.nowMs());
      return result === undefined ? authority : { ...authority, result };
    } catch (error) {
      const code = errorCode(error);
      return code === "OUTCOME_UNKNOWN"
        ? { ...failedReceipt(command, code, authority.runtimeGeneration), status: "unknown" }
        : failedReceipt(command, code, authority.runtimeGeneration);
    }
  }

  private async applyAndRemember<TParams>(
    command: CommandEnvelope<TParams>,
    fingerprint: string,
    receiptKey: string
  ): Promise<Receipt> {
    const nowMs = this.nowMs();
    try {
      validateCommandEnvelope(command, { nowMs });
    } catch (error) {
      return this.remember(receiptKey, fingerprint, failedReceipt(command, errorCode(error)));
    }

    const leaseReceipt = this.evaluateDispatchAuthority(command, nowMs);
    if (leaseReceipt.status !== "applied") {
      // A refusal can be retried with the same request id once the person hands back.
      return leaseReceipt.refusal !== undefined
        ? leaseReceipt : this.remember(receiptKey, fingerprint, leaseReceipt);
    }

    const handle = this.options.viewerObserver === undefined
      ? this.options.controlView?.begin(command, this.principal.subjectId) : undefined;
    try {
      const fixtureResult = await this.apply(command, nowMs, handle);
      if (fixtureResult.target !== undefined) {
        handle?.setTarget(fixtureResult.target);
      }
      handle?.finish("applied", fixtureResult.result);
      if (!this.options.boundedMemory) this.appliedCommands.push(cloneCommand(command));
      if (TASK_MUTATIONS.has(command.method)) {
        try {
          await this.options.onTaskChanged?.();
        } catch {
          return this.remember(receiptKey, fingerprint, {
            requestId: command.requestId,
            status: "unknown",
            errorCode: "OUTCOME_UNKNOWN",
            runtimeGeneration: leaseReceipt.runtimeGeneration
          });
        }
      }
      try {
        this.options.onApplied?.(cloneCommand(command));
      } catch {
        // Observers cannot turn an already-applied command into a failed one.
      }
      const receipt = {
        ...leaseReceipt,
        ...(fixtureResult.eventCursor === undefined
          ? {}
          : { eventCursor: fixtureResult.eventCursor }),
        ...(fixtureResult.result === undefined ? {} : { result: fixtureResult.result })
      };
      if (isFileDownload(command.method)) {
        this.assertCurrentAuthority(command);
        if (command.method === "page.viewer_file_download") {
          // Viewer bytes are handed out only for this fresh surface action.
          this.remember(receiptKey, fingerprint, {
            requestId: receipt.requestId,
            runtimeGeneration: receipt.runtimeGeneration,
            status: "unknown",
            errorCode: "OUTCOME_UNKNOWN"
          });
          return receipt;
        }
        return this.rememberDownload(receiptKey, fingerprint, receipt);
      }
      return this.remember(receiptKey, fingerprint, receipt);
    } catch (error) {
      const code = errorCode(error);
      handle?.finish(code === "OUTCOME_UNKNOWN" ? "unknown" : "failed");
      if (error instanceof ControlRefusalError) {
        return { ...failedReceipt(command, code, leaseReceipt.runtimeGeneration), refusal: error.refusal };
      }
      if (error instanceof ElementFailureError) {
        return this.remember(receiptKey, fingerprint, {
          ...failedReceipt(command, code, leaseReceipt.runtimeGeneration), failure: error.failure
        });
      }
      if (code === "OUTCOME_UNKNOWN") {
        return this.remember(receiptKey, fingerprint, {
          requestId: command.requestId,
          status: "unknown",
          errorCode: code,
          runtimeGeneration: leaseReceipt.runtimeGeneration
        });
      }
      return this.remember(receiptKey, fingerprint, failedReceipt(
        command,
        code,
        leaseReceipt.runtimeGeneration
      ));
    }
  }

  /**
   * Checks the envelope and the lease. With `admit` (the default, for a command
   * that is about to start) the control view may also refuse an agent action;
   * a check made again in the middle of an action passes `admit: false`.
   */
  validateCurrentCommand(command: CommandEnvelope, options: { admit?: boolean } = {}): Receipt {
    const nowMs = this.nowMs();
    try {
      validateCommandEnvelope(command, { nowMs });
    } catch (error) {
      return failedReceipt(command, errorCode(error));
    }
    return this.evaluateDispatchAuthority(command, nowMs, options.admit ?? true);
  }

  private evaluateDispatchAuthority(command: CommandEnvelope, nowMs: number, admit = true): Receipt {
    const observer = this.options.viewerObserver;
    if (observer !== undefined) {
      if (command.spaceId !== observer.spaceId ||
          command.pageId !== observer.pageId ||
          (command.method !== "page.stream" && command.method !== "page.viewer_state")) {
        return failedReceipt(command, "NOT_AUTHORIZED", this.leases.get(command.spaceId)?.runtimeGeneration);
      }
      try {
        this.options.assertSessionActive?.();
        observer.assertAuthority(command);
      } catch (error) {
        return failedReceipt(command, errorCode(error), this.leases.get(command.spaceId)?.runtimeGeneration);
      }
      return this.leases.evaluate(command, nowMs);
    }
    try {
      this.options.assertSessionActive?.();
    } catch (error) {
      return failedReceipt(command, errorCode(error));
    }
    const receipt = this.leases.evaluateAuthorized(command, this.principal, nowMs);
    const refusal = admit && !VIEWER_COMMAND_METHODS.has(command.method)
      ? this.options.controlView?.admit(command, this.principal.subjectId) : undefined;
    if (refusal !== undefined) {
      // The error code stays the one an older client knows; the refusal says why.
      return {
        ...(receipt.status === "applied"
          ? failedReceipt(command, "LEASE_STALE", receipt.runtimeGeneration) : receipt),
        refusal
      };
    }
    if (receipt.status === "applied" && VIEWER_COMMAND_METHODS.has(command.method) &&
      command.method !== "page.viewer_state" && this.leases.get(command.spaceId)?.holder !== "human") {
      return failedReceipt(command, "NOT_AUTHORIZED", receipt.runtimeGeneration);
    }
    return receipt;
  }

  isLeaseCurrent(command: CommandEnvelope): Receipt {
    return this.evaluateDispatchAuthority(command, this.nowMs(), false);
  }

  private async apply<TParams>(
    command: CommandEnvelope<TParams>,
    nowMs: number,
    handle?: ActionHandle
  ): Promise<NativeCommandResult> {
    if (command.method.startsWith("page.frame_") && this.options.nativeRuntime === undefined) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Frame commands require Chromium");
    }
    if (command.method === "browser.events.read") {
      if (this.options.nativeRuntime === undefined) {
        throw new ContractErrorException("RUNTIME_REPLACED", "Browser events require Chromium");
      }
      return this.options.nativeRuntime.apply(command, () => this.assertCurrentAuthority(command));
    }
    if ((command.method === "page.file_upload" || command.method === "page.file_download") &&
      this.options.nativeRuntime === undefined) {
      throw new ContractErrorException("RUNTIME_REPLACED", "File transfer requires Chromium");
    }
    const viewerCommand = VIEWER_COMMAND_METHODS.has(command.method);
    if (PAGE_METHODS.has(command.method) || viewerCommand) {
      if (viewerCommand && this.options.nativeRuntime === undefined) {
        throw new ContractErrorException("RUNTIME_REPLACED", "Viewer commands require a native runtime");
      }
      const pageIdOptional = command.method === "pages.list" || command.method === "pages.create";
      if (!pageIdOptional && command.pageId === undefined) {
        throw new ContractErrorException("INVALID_ARGUMENT", "Page commands require pageId");
      }
      if (command.method === "pages.create" &&
        command.taskId !== undefined && this.options.tasks !== undefined) {
        return this.createTaskPage(command, command.taskId);
      }
      this.assertTaskCanAct(command);
      this.validatePageFixtureCommand(command, nowMs);
      if (this.options.nativeRuntime !== undefined) {
        return this.options.nativeRuntime.apply(command, () => {
          this.assertCurrentAuthority(command);
          this.assertTaskCanAct(command);
        }, this.observerFor(command, handle));
      }
      return this.options.nativeFixture?.apply(command) ?? {};
    }

    switch (command.method) {
      case "task.create": {
        this.requireRunningTaskRuntime(command);
        const name = sanitizeTaskName(asRecord(command.params).name);
        return {
          result: {
            task: this.requireTasks().create({
              spaceId: command.spaceId,
              createdBy: this.principal.subjectId,
              ...(name === undefined ? {} : { name })
            })
          }
        };
      }
      case "task.list":
        return { result: { tasks: this.requireTasks().list(command.spaceId) } };
      case "task.get":
        return { result: { task: this.requireTasks().require(command.spaceId, requireTaskId(command)) } };
      case "task.interrupt":
        return { result: { task: this.requireTasks().interrupt(command.spaceId, requireTaskId(command)) } };
      case "task.resume":
        this.requireRunningTaskRuntime(command);
        return { result: { task: this.requireTasks().resume(command.spaceId, requireTaskId(command)) } };
      case "task.page.bind":
        return this.bindTaskPage(command);
    }

    if (command.method === "task.page.adopt") {
      const taskId = requireTaskId(command);
      this.assertTaskCanAct(command);
      const params = asRecord(command.params);
      const pageId = requireString(params.pageId, "pageId");
      const taskRegistry = this.requireTasks();
      const task = taskRegistry.require(command.spaceId, taskId);
      const binding = Object.values(task.pages).find((candidate) => candidate.pageId === pageId);
      if (binding === undefined) {
        throw new ContractErrorException("INVALID_ARGUMENT", "Page is not bound to the Task");
      }
      const keepOnFinish = params.keepOnFinish;
      if (keepOnFinish !== undefined && typeof keepOnFinish !== "boolean") {
        throw new ContractErrorException("INVALID_ARGUMENT", "keepOnFinish must be boolean");
      }
      taskRegistry.adoptPage(command.spaceId, taskId, binding.label);
      taskRegistry.setPageKeepRule(
        command.spaceId,
        taskId,
        binding.label,
        keepOnFinish ?? false
      );
      return {};
    }

    if (command.method === "task.page.release") {
      const taskId = requireTaskId(command);
      this.assertTaskCanAct(command);
      const pageId = requireString(asRecord(command.params).pageId, "pageId");
      const taskRegistry = this.requireTasks();
      const task = taskRegistry.require(command.spaceId, taskId);
      const binding = Object.values(task.pages).find((candidate) => candidate.pageId === pageId);
      if (binding === undefined) {
        throw new ContractErrorException("INVALID_ARGUMENT", "Page is not bound to the Task");
      }
      taskRegistry.releasePage(command.spaceId, taskId, binding.label);
      this.taskPageOrigins.get(taskId)?.pageIds.delete(pageId);
      return {};
    }

    if (command.method === "task.finish") {
      const params = asRecord(command.params);
      const keepPageIds = params.keepPageIds;
      if (
        keepPageIds !== undefined &&
        (!Array.isArray(keepPageIds) || keepPageIds.some((pageId) => typeof pageId !== "string"))
      ) {
        throw new ContractErrorException("INVALID_ARGUMENT", "keepPageIds must be strings");
      }
      const taskId = requireTaskId(command);
      return this.withTaskTabOperation(taskId, () =>
        this.finishTask(command, taskId, keepPageIds as string[] | undefined)
      );
    }

    if (command.method === "task.cancel") {
      const taskId = requireTaskId(command);
      this.requireTasks().cancel(command.spaceId, taskId);
      this.taskPageOrigins.delete(taskId);
      return {};
    }

    throw new ContractErrorException("INVALID_ARGUMENT", "Unsupported command method");
  }

  /**
   * Lets a runtime announce where an action lands. While somebody watches, the
   * agent waits (briefly) for the cursor to get there; when the person asked to
   * take over in the meantime the action stops before it has any effect.
   */
  private observerFor(command: CommandEnvelope, handle: ActionHandle | undefined): ActionObserver | undefined {
    const controlView = this.options.controlView;
    if (handle === undefined || controlView === undefined) return undefined;
    return {
      targetResolved: async (target) => {
        handle.setTarget(target);
        await handle.awaitGlide();
        const refusal = controlView.admit(command, this.principal.subjectId);
        if (refusal !== undefined) {
          throw new ControlRefusalError("LEASE_STALE", refusal);
        }
      }
    };
  }

  private async createTaskPage(command: CommandEnvelope, taskId: string): Promise<NativeCommandResult> {
    return this.withTaskTabOperation(taskId, async () => {
      const fence = () => {
        this.assertCurrentAuthority(command);
        this.assertTaskCanAct(command);
      };
      fence();
      const result = await this.applyRuntime(command, fence);
      const page = (result.result as { page?: PageSummary } | undefined)?.page;
      if (page?.spaceId === command.spaceId &&
        page.runtimeGeneration === command.expectedRuntimeGeneration &&
        page.lifecycleState === "open" && typeof page.pageId === "string" &&
        this.options.tasks?.get(command.spaceId, taskId)?.state !== "cancelled") {
        let origin = this.taskPageOrigins.get(taskId);
        if (origin?.generation !== command.expectedRuntimeGeneration) {
          origin = { generation: command.expectedRuntimeGeneration, pageIds: new Set() };
          this.taskPageOrigins.set(taskId, origin);
        }
        origin.pageIds.add(page.pageId);
      }
      return result;
    });
  }

  private async finishTask(
    command: CommandEnvelope,
    taskId: string,
    keepPageIds?: readonly string[]
  ): Promise<NativeCommandResult> {
    const tasks = this.requireTasks();
    const task = tasks.require(command.spaceId, taskId);
    if (task.state === "finished" || task.state === "cancelled") {
      throw new ContractErrorException("INVALID_ARGUMENT", "Terminal Task cannot finish");
    }
    const fence = () => {
      this.assertCurrentAuthority(command);
      if (tasks.require(command.spaceId, taskId).state !== task.state) {
        throw new ContractErrorException("INVALID_ARGUMENT", "Task state changed while finishing");
      }
    };
    fence();
    const keep = new Set(keepPageIds ?? Object.values(task.pages)
      .filter(({ keepOnFinish }) => keepOnFinish).map(({ pageId }) => pageId));
    const closedPageIds: string[] = [];
    const retainedTaskPageIds: string[] = [];
    let closeStarted = false;
    this.finishingTasks.add(taskId);
    try {
      const origin = this.taskPageOrigins.get(taskId);
      if (origin?.generation === command.expectedRuntimeGeneration && origin.pageIds.size > 0) {
        const listed = await this.applyRuntime({ ...command, method: "pages.list", params: {} }, fence);
        const pages = (listed.result as { pages?: PageSummary[] } | undefined)?.pages;
        if (!Array.isArray(pages)) {
          throw new ContractErrorException("INVALID_ARGUMENT", "Runtime did not list open pages");
        }
        const open = pages.filter((page) => page.spaceId === command.spaceId &&
          page.runtimeGeneration === command.expectedRuntimeGeneration && page.lifecycleState === "open");
        let remaining = open.length;
        for (const page of open) {
          if (!origin.pageIds.has(page.pageId)) {
            continue;
          }
          if (keep.has(page.pageId) || remaining === 1) {
            retainedTaskPageIds.push(page.pageId);
            continue;
          }
          await this.applyRuntime({
            ...command,
            method: "page.close",
            pageId: page.pageId,
            expectedDocumentGeneration: page.documentGeneration,
            params: {}
          }, () => {
            fence();
            closeStarted = true;
          });
          closedPageIds.push(page.pageId);
          remaining -= 1;
        }
      }
      fence();
      const finished = tasks.finish(command.spaceId, taskId, keepPageIds);
      this.taskPageOrigins.delete(taskId);
      return { result: { task: finished, closedPageIds, retainedTaskPageIds } };
    } catch (error) {
      if (closeStarted) {
        throw new ContractErrorException("OUTCOME_UNKNOWN", "Task finish may have closed some pages");
      }
      throw error;
    } finally {
      this.finishingTasks.delete(taskId);
    }
  }

  private async applyRuntime(
    command: CommandEnvelope,
    fence: () => void
  ): Promise<NativeCommandResult> {
    if (this.options.nativeRuntime !== undefined) {
      return this.options.nativeRuntime.apply(command, fence);
    }
    fence();
    return this.options.nativeFixture?.apply(command) ?? {};
  }

  private withTaskTabOperation<T>(taskId: string, operation: () => Promise<T>): Promise<T> {
    const result = (this.taskTabOperations.get(taskId) ?? Promise.resolve()).then(operation);
    const tail = result.then(() => undefined, () => undefined);
    this.taskTabOperations.set(taskId, tail);
    void tail.then(() => {
      if (this.taskTabOperations.get(taskId) === tail) {
        this.taskTabOperations.delete(taskId);
      }
    });
    return result;
  }

  private assertCurrentAuthority(command: CommandEnvelope): void {
    const receipt = this.validateCurrentCommand(command, { admit: false });
    if (receipt.status !== "applied") {
      throw new ContractErrorException(receipt.errorCode ?? "NOT_AUTHORIZED", "Command authority changed");
    }
  }

  private assertTaskCanAct(command: CommandEnvelope): void {
    if (command.taskId !== undefined && this.options.tasks !== undefined) {
      const task = this.options.tasks.require(command.spaceId, command.taskId);
      if (task.state !== "active" || this.finishingTasks.has(task.id)) {
        throw new ContractErrorException("INVALID_ARGUMENT", "Only an active Task can issue page commands");
      }
    }
  }

  private async bindTaskPage(command: CommandEnvelope): Promise<NativeCommandResult> {
    const tasks = this.requireTasks();
    const taskId = requireTaskId(command);
    this.assertTaskCanAct(command);
    const params = asRecord(command.params);
    const label = requireString(params.label, "label");
    const pageId = requireString(params.pageId, "pageId");
    const keepOnFinish = params.keepOnFinish;
    if (keepOnFinish !== undefined && typeof keepOnFinish !== "boolean") {
      throw new ContractErrorException("INVALID_ARGUMENT", "keepOnFinish must be boolean");
    }
    const runtime = this.options.nativeRuntime ?? this.options.nativeFixture;
    if (runtime === undefined) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Binding requires a Space runtime");
    }
    const { result } = await runtime.apply({ ...command, method: "pages.list", params: {} });
    const pages = asRecord(result).pages;
    if (!Array.isArray(pages) || !pages.some((page) =>
      page !== null && typeof page === "object" &&
      page.pageId === pageId && page.lifecycleState === "open"
    )) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Page is not open in this Space");
    }
    this.assertCurrentAuthority(command);
    this.assertTaskCanAct(command);
    this.requireRunningTaskRuntime(command);
    return { result: { task: tasks.bindPage(command.spaceId, taskId, label, pageId, keepOnFinish) } };
  }

  private requireRunningTaskRuntime(command: CommandEnvelope): void {
    const runtime = this.options.nativeRuntime;
    if (
      runtime?.runtimeGenerationFor !== undefined &&
      runtime.runtimeGenerationFor(command.spaceId) !== command.expectedRuntimeGeneration
    ) {
      throw new ContractErrorException("RUNTIME_REPLACED", "The Task's Space runtime is unavailable");
    }
  }

  artifactFor(requestId: string, spaceId?: string): CommandArtifact | undefined {
    return this.options.nativeRuntime?.artifactFor?.(requestId, spaceId);
  }

  artifactById(artifactId: string): CommandArtifact | undefined {
    return this.options.nativeRuntime?.artifactById?.(artifactId);
  }

  recordingFor(requestId: string, spaceId?: string): RecordingDescriptor | undefined {
    return this.options.nativeRuntime?.recordingFor?.(requestId, spaceId);
  }

  openMjpegStream(
    spaceId: string,
    pageId: string,
    expectedRuntimeGeneration: number
  ): Promise<ReadableStream<Uint8Array> | undefined> | undefined {
    return this.options.nativeRuntime?.openMjpegStream?.(
      spaceId,
      pageId,
      expectedRuntimeGeneration
    );
  }

  get viewerSubjectId(): string {
    return this.principal.subjectId;
  }

  currentTimeMs(): number {
    return this.nowMs();
  }

  hasViewerFrameStream(tagged = false): boolean {
    const runtime = this.options.nativeRuntime;
    return runtime?.runtimeGenerationFor !== undefined &&
      (tagged ? runtime.openTaggedJpegFrameStream !== undefined : runtime.openJpegFrameStream !== undefined);
  }

  runtimeGenerationFor(spaceId: string): number | undefined {
    return this.options.nativeRuntime?.runtimeGenerationFor?.(spaceId);
  }

  openJpegFrameStream(
    spaceId: string,
    pageId: string,
    expectedRuntimeGeneration: number,
    tagged = false
  ): Promise<ReadableStream<Uint8Array> | undefined> | undefined {
    if (tagged) {
      return this.options.nativeRuntime?.openTaggedJpegFrameStream?.(
        spaceId, pageId, expectedRuntimeGeneration
      );
    }
    return this.options.nativeRuntime?.openJpegFrameStream?.(
      spaceId,
      pageId,
      expectedRuntimeGeneration
    );
  }

  private requireTasks(): TaskRegistry {
    if (this.options.tasks === undefined) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Task commands require a Task registry");
    }
    return this.options.tasks;
  }

  private validatePageFixtureCommand(
    command: CommandEnvelope,
    nowMs: number
  ): void {
    if (command.method === "page.file_chooser.set_files") {
      const params = asRecord(command.params);
      requireString(params.chooserId, "chooserId");
      const fileGrantIds = params.fileGrantIds;
      if (
        !Array.isArray(fileGrantIds) ||
        fileGrantIds.length === 0 ||
        fileGrantIds.some((grantId) => typeof grantId !== "string" || grantId.trim().length === 0)
      ) {
        throw new ContractErrorException(
          "INVALID_ARGUMENT",
          "fileGrantIds must contain at least one opaque upload grant ID"
        );
      }
      for (const grantId of fileGrantIds) {
        this.requireFileGrant(grantId, "upload", command, nowMs);
      }
      return;
    }

    if (command.method === "page.dialog.accept") {
      const params = asRecord(command.params);
      requireString(params.dialogId, "dialogId");
      if (params.promptText !== undefined && typeof params.promptText !== "string") {
        throw new ContractErrorException("INVALID_ARGUMENT", "promptText must be a string");
      }
      return;
    }

    if (command.method === "page.dialog.dismiss") {
      const params = asRecord(command.params);
      requireString(params.dialogId, "dialogId");
      return;
    }

    if (command.method === "page.download.save") {
      const params = asRecord(command.params);
      requireString(params.downloadId, "downloadId");
      const fileGrantId = requireString(params.fileGrantId, "fileGrantId");
      this.requireFileGrant(fileGrantId, "download", command, nowMs);
      return;
    }

    if (command.method === "page.download.cancel") {
      const params = asRecord(command.params);
      requireString(params.downloadId, "downloadId");
    }
  }

  private requireFileGrant(
    grantId: string,
    direction: "upload" | "download",
    command: CommandEnvelope,
    nowMs: number
  ): void {
    if (this.options.fileGrants === undefined) {
      throw new ContractErrorException(
        "INVALID_ARGUMENT",
        "File commands require an authorized file-grant service"
      );
    }
    this.options.fileGrants.assertAuthorized({
      grantId,
      spaceId: command.spaceId,
      principalId: this.principal.subjectId,
      direction,
      nowMs
    });
  }

  private rememberDeadline(receiptKey: string, deadlineMs: number): void {
    if (!this.options.boundedMemory) return;
    const nowMs = this.nowMs();
    // A deadline further ahead than the contract allows is refused, and must not pin the answer.
    this.receiptDeadlines.set(receiptKey, Number.isFinite(deadlineMs)
      ? Math.min(deadlineMs, nowMs + DEFAULT_MAX_COMMAND_DEADLINE_MS) : nowMs);
    this.scheduleSweep();
  }

  private dropExpiredAnswers(): void {
    const nowMs = this.nowMs();
    for (const [receiptKey, deadlineMs] of this.receiptDeadlines) {
      // A command still running keeps its entry; its answer goes at a later sweep.
      if (deadlineMs > nowMs || this.pendingReceipts.has(receiptKey)) continue;
      this.receipts.delete(receiptKey);
      this.downloadReceiptKeys.delete(receiptKey);
      this.receiptDeadlines.delete(receiptKey);
    }
  }

  /** An idle transport lets its last answers go as well. */
  private scheduleSweep(): void {
    if (this.receiptSweep !== undefined || this.receiptDeadlines.size === 0) return;
    this.receiptSweep = setTimeout(() => {
      this.receiptSweep = undefined;
      this.dropExpiredAnswers();
      this.scheduleSweep();
    }, DEFAULT_MAX_COMMAND_DEADLINE_MS);
    (this.receiptSweep as { unref?: () => void }).unref?.();
  }

  private remember(
    receiptKey: string,
    fingerprint: string,
    receipt: Receipt
  ): Receipt {
    this.receipts.set(receiptKey, { fingerprint, receipt });
    return receipt;
  }

  private rememberDownload(key: string, fingerprint: string, receipt: Receipt): Receipt {
    this.downloadReceiptKeys.add(key);
    if (this.downloadReceiptKeys.size > 16) {
      const oldest = this.downloadReceiptKeys.values().next().value;
      if (oldest !== undefined) {
        this.downloadReceiptKeys.delete(oldest);
        const cached = this.receipts.get(oldest);
        if (cached !== undefined) {
          // Retain the idempotency tombstone without the downloaded bytes.
          this.remember(oldest, cached.fingerprint, {
            requestId: cached.receipt.requestId,
            runtimeGeneration: cached.receipt.runtimeGeneration,
            status: "unknown",
            errorCode: "OUTCOME_UNKNOWN"
          });
        }
      }
    }
    return this.remember(key, fingerprint, receipt);
  }
}

function requireTaskId(command: CommandEnvelope): string {
  if (command.taskId === undefined) {
    throw new ContractErrorException("INVALID_ARGUMENT", "Task commands require taskId");
  }
  return command.taskId;
}

function asRecord(value: unknown): Record<string, unknown> {
  if (typeof value !== "object" || value === null || Array.isArray(value)) {
    throw new ContractErrorException("INVALID_ARGUMENT", "Command params must be an object");
  }
  return value as Record<string, unknown>;
}

function requireString(value: unknown, field: string): string {
  if (typeof value !== "string" || value.trim().length === 0) {
    throw new ContractErrorException("INVALID_ARGUMENT", field + " must not be empty");
  }
  return value;
}


function failedReceipt(
  command: CommandEnvelope,
  code: ContractErrorCode,
  runtimeGeneration = command.expectedRuntimeGeneration
): Receipt {
  return {
    requestId: command.requestId,
    status: "failed",
    errorCode: code,
    runtimeGeneration
  };
}

function cancelledReceipt(command: CommandEnvelope): Receipt {
  return {
    requestId: command.requestId,
    status: "cancelled",
    runtimeGeneration: command.expectedRuntimeGeneration
  };
}

function errorCode(error: unknown): ContractErrorCode {
  return error instanceof ContractErrorException ? error.code : "INVALID_ARGUMENT";
}

function isFileDownload(method: string): boolean {
  return method === "page.file_download" || method === "page.viewer_file_download";
}

function fingerprintCommand(command: CommandEnvelope): string {
  try {
    return createHash("sha256").update(JSON.stringify(command) ?? "").digest("hex");
  } catch {
    return String(command);
  }
}

function commandReceiptKey(command: CommandEnvelope): string {
  return command.spaceId + "\u0000" + command.requestId;
}

function cloneCommand<TParams>(command: CommandEnvelope<TParams>): CommandEnvelope<TParams> {
  return {
    ...command,
    params: command.method === "page.viewer_input" || command.method === "page.viewer_clipboard" ||
      command.method === "page.viewer_dialog" ||
      command.method === "page.file_upload" || command.method === "page.file_download" ||
      command.method === "page.viewer_file_upload" || command.method === "page.viewer_file_download" ||
      command.method === "page.dialog.accept" || command.method === "page.frame_fill"
      ? undefined as TParams
      : command.params
  };
}
