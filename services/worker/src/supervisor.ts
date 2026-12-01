export const WORKER_SUPERVISOR_ERROR_CODES = [
  "INVALID_REQUEST",
  "DUPLICATE_ACTIVE_WRITER",
  "NOT_FOUND",
  "NOT_READY",
  "START_FAILED",
  "READINESS_FAILED",
  "PROCESS_EXITED",
  "FENCE_FAILED",
  "STOP_FAILED"
] as const;

export type WorkerSupervisorErrorCode =
  (typeof WORKER_SUPERVISOR_ERROR_CODES)[number];

export class WorkerSupervisorError extends Error {
  readonly code: WorkerSupervisorErrorCode;

  constructor(code: WorkerSupervisorErrorCode, message: string) {
    super(message);
    this.name = "WorkerSupervisorError";
    this.code = code;
  }
}

export interface WorkerStartRequest {
  spaceId: string;
  profileRef: string;
  generation: number;
}

export interface WorkerProcessLaunchSpec {
  readonly executable: string;
  readonly args: readonly string[];
  readonly spaceId: string;
  readonly profileRef: string;
  readonly generation: number;
}

export interface WorkerProcessExit {
  readonly code: number | null;
  readonly signal?: string | null;
}

export interface WorkerProcess {
  readonly id: string;
  start(): Promise<void>;
  waitForReady(): Promise<void>;
  onExit(listener: (exit: WorkerProcessExit) => void): void;
  /** Resolves only after the process no longer accepts runtime writes. */
  fence(): Promise<void>;
  stop(): Promise<void>;
}

export interface WorkerProcessLauncher {
  launch(spec: WorkerProcessLaunchSpec): WorkerProcess;
}

export type WorkerRuntimeState =
  | "starting"
  | "running"
  | "stopping"
  | "stopped"
  | "crashed"
  | "failed";

export interface WorkerRuntimeSnapshot {
  readonly spaceId: string;
  readonly profileRef: string;
  readonly generation: number;
  readonly processId?: string;
  readonly state: WorkerRuntimeState;
  readonly exit?: WorkerProcessExit;
  readonly errorCode?: WorkerSupervisorErrorCode;
}

interface WorkerRecord {
  readonly request: WorkerStartRequest;
  readonly process: WorkerProcess;
  state: WorkerRuntimeState;
  writerFenced: boolean;
  exit?: WorkerProcessExit;
  errorCode?: WorkerSupervisorErrorCode;
  rejectReadinessExit: (error: WorkerSupervisorError) => void;
  stopPromise?: Promise<WorkerRuntimeSnapshot>;
}

export interface WorkerSupervisorOptions {
  readonly executable: string;
  readonly fixedArgs?: readonly string[];
  readonly launcher: WorkerProcessLauncher;
}

/**
 * Supervises one trusted worker writer per Space.
 *
 * This is a Linux/in-memory process lifecycle seam. It does not launch native
 * Chromium, supervise a real OS process, provide durable recovery, or claim
 * cloud deployment behavior.
 */
export class WorkerSupervisor {
  private readonly executable: string;
  private readonly fixedArgs: readonly string[];
  private readonly launcher: WorkerProcessLauncher;
  private readonly records = new Map<string, WorkerRecord>();

  constructor(options: WorkerSupervisorOptions) {
    if (options.executable.trim().length === 0) {
      throw new WorkerSupervisorError(
        "INVALID_REQUEST",
        "Worker executable must not be empty"
      );
    }
    this.executable = options.executable;
    this.fixedArgs = Object.freeze([...(options.fixedArgs ?? [])]);
    this.launcher = options.launcher;
  }

  async start(request: WorkerStartRequest): Promise<WorkerRuntimeSnapshot> {
    validateStartRequest(request);
    const previous = this.records.get(request.spaceId);
    if (previous !== undefined && isActiveWriter(previous)) {
      throw new WorkerSupervisorError(
        "DUPLICATE_ACTIVE_WRITER",
        "Space already has an active worker writer"
      );
    }

    let process: WorkerProcess;
    try {
      process = this.launcher.launch({
        executable: this.executable,
        args: this.fixedArgs,
        spaceId: request.spaceId,
        profileRef: request.profileRef,
        generation: request.generation
      });
    } catch {
      const failed = this.failedSnapshot(request, "START_FAILED");
      this.records.delete(request.spaceId);
      this.records.set(request.spaceId, {
        request: { ...request },
        process: failedProcess(),
        state: failed.state,
        writerFenced: true,
        errorCode: failed.errorCode,
        rejectReadinessExit: () => undefined
      });
      throw new WorkerSupervisorError("START_FAILED", "Worker launch failed");
    }

    let rejectReadinessExit: (error: WorkerSupervisorError) => void = () => undefined;
    const readinessExit = new Promise<never>((_, reject) => {
      rejectReadinessExit = reject;
    });
    const record: WorkerRecord = {
      request: { ...request },
      process,
      state: "starting",
      writerFenced: false,
      rejectReadinessExit
    };
    this.records.set(request.spaceId, record);
    process.onExit((exit) => this.handleExit(record, exit));

    try {
      await process.start();
    } catch (error) {
      record.state = "failed";
      record.writerFenced = true;
      record.errorCode = "START_FAILED";
      throw new WorkerSupervisorError(
        "START_FAILED",
        "Worker process could not be started"
      );
    }

    try {
      await Promise.race([process.waitForReady(), readinessExit]);
      if (record.state !== "starting") {
        throw new WorkerSupervisorError(
          "PROCESS_EXITED",
          "Worker exited before becoming ready"
        );
      }
      record.state = "running";
      return snapshot(record);
    } catch (error) {
      if (error instanceof WorkerSupervisorError) {
        if (record.state === "starting") {
          record.state = "failed";
          record.errorCode = error.code;
        }
        throw error;
      }
      record.state = "failed";
      record.errorCode = "READINESS_FAILED";
      throw new WorkerSupervisorError(
        "READINESS_FAILED",
        "Worker did not become ready"
      );
    }
  }

  async stop(spaceId: string): Promise<WorkerRuntimeSnapshot> {
    const record = this.records.get(spaceId);
    if (record === undefined) {
      throw new WorkerSupervisorError("NOT_FOUND", "Worker Space was not found");
    }
    if (record.stopPromise !== undefined) {
      return record.stopPromise;
    }
    if (record.state === "stopped" || record.state === "crashed") {
      return snapshot(record);
    }
    if (record.state === "starting") {
      throw new WorkerSupervisorError(
        "NOT_READY",
        "Worker must be ready before it can be stopped"
      );
    }
    if (record.state === "failed" && record.writerFenced) {
      return snapshot(record);
    }

    record.stopPromise = this.stopRecord(record);
    return record.stopPromise;
  }

  get(spaceId: string): WorkerRuntimeSnapshot | undefined {
    const record = this.records.get(spaceId);
    return record === undefined ? undefined : snapshot(record);
  }

  list(): WorkerRuntimeSnapshot[] {
    return [...this.records.values()]
      .sort((left, right) => left.request.spaceId.localeCompare(right.request.spaceId))
      .map(snapshot);
  }

  private async stopRecord(record: WorkerRecord): Promise<WorkerRuntimeSnapshot> {
    record.state = "stopping";
    try {
      await record.process.fence();
      record.writerFenced = true;
    } catch {
      record.state = "failed";
      record.errorCode = "FENCE_FAILED";
      throw new WorkerSupervisorError(
        "FENCE_FAILED",
        "Worker could not be fenced before stopping"
      );
    }

    try {
      await record.process.stop();
      record.state = "stopped";
      return snapshot(record);
    } catch {
      record.state = "failed";
      record.errorCode = "STOP_FAILED";
      throw new WorkerSupervisorError("STOP_FAILED", "Worker stop failed");
    }
  }

  private handleExit(record: WorkerRecord, exit: WorkerProcessExit): void {
    if (this.records.get(record.request.spaceId) !== record) {
      return;
    }
    record.exit = { ...exit };
    if (record.state === "starting") {
      record.state = "failed";
      record.writerFenced = true;
      record.errorCode = "PROCESS_EXITED";
      record.rejectReadinessExit(
        new WorkerSupervisorError("PROCESS_EXITED", "Worker exited before readiness")
      );
      return;
    }
    if (record.state === "running") {
      record.state = "crashed";
      return;
    }
    if (record.state === "stopping") {
      return;
    }
  }

  private failedSnapshot(
    request: WorkerStartRequest,
    errorCode: WorkerSupervisorErrorCode
  ): WorkerRuntimeSnapshot {
    return {
      ...request,
      state: "failed",
      errorCode
    };
  }
}

function validateStartRequest(request: WorkerStartRequest): void {
  if (
    request.spaceId.trim().length === 0 ||
    request.profileRef.trim().length === 0 ||
    !Number.isInteger(request.generation) ||
    request.generation <= 0
  ) {
    throw new WorkerSupervisorError(
      "INVALID_REQUEST",
      "Worker start requires Space, profile, and positive generation"
    );
  }
}

function isActiveWriter(record: WorkerRecord): boolean {
  return (
    record.state === "starting" ||
    record.state === "running" ||
    record.state === "stopping" ||
    (record.state === "failed" && !record.writerFenced)
  );
}

function snapshot(record: WorkerRecord): WorkerRuntimeSnapshot {
  return {
    ...record.request,
    ...(record.process.id.length === 0 ? {} : { processId: record.process.id }),
    state: record.state,
    ...(record.exit === undefined ? {} : { exit: { ...record.exit } }),
    ...(record.errorCode === undefined ? {} : { errorCode: record.errorCode })
  };
}

function failedProcess(): WorkerProcess {
  return {
    id: "",
    start: async () => undefined,
    waitForReady: async () => undefined,
    onExit: () => undefined,
    fence: async () => undefined,
    stop: async () => undefined
  };
}

export interface FakeWorkerProcessLauncherOptions {
  readonly autoReady?: boolean;
}

export class FakeWorkerProcessLauncher implements WorkerProcessLauncher {
  readonly launches: WorkerProcessLaunchSpec[] = [];
  readonly processes: FakeWorkerProcess[] = [];
  failNextLaunch = false;
  failNextStart = false;
  failNextReadiness = false;

  constructor(private readonly options: FakeWorkerProcessLauncherOptions = {}) {}

  launch(spec: WorkerProcessLaunchSpec): WorkerProcess {
    if (this.failNextLaunch) {
      this.failNextLaunch = false;
      throw new Error("fake_launch_failed");
    }
    const process = new FakeWorkerProcess(
      "fake-worker-" + (this.processes.length + 1),
      this.options.autoReady ?? true,
      this.failNextStart,
      this.failNextReadiness
    );
    this.failNextStart = false;
    this.failNextReadiness = false;
    this.launches.push({ ...spec, args: [...spec.args] });
    this.processes.push(process);
    return process;
  }
}

export class FakeWorkerProcess implements WorkerProcess {
  readonly events: string[] = [];
  private readonly exitListeners: Array<(exit: WorkerProcessExit) => void> = [];
  private readonly readyPromise: Promise<void>;
  private resolveReady!: () => void;
  private rejectReady!: (error: Error) => void;
  private exited = false;

  constructor(
    readonly id: string,
    private readonly autoReady: boolean,
    private readonly failStart: boolean,
    private readonly failReadiness: boolean
  ) {
    this.readyPromise = new Promise<void>((resolve, reject) => {
      this.resolveReady = resolve;
      this.rejectReady = reject;
    });
  }

  async start(): Promise<void> {
    this.events.push("start");
    if (this.failStart) {
      throw new Error("fake_start_failed");
    }
    if (this.autoReady) {
      if (this.failReadiness) {
        this.rejectReady(new Error("fake_readiness_failed"));
      } else {
        this.resolveReady();
      }
    }
  }

  waitForReady(): Promise<void> {
    this.events.push("waitForReady");
    return this.readyPromise;
  }

  onExit(listener: (exit: WorkerProcessExit) => void): void {
    this.exitListeners.push(listener);
  }

  async fence(): Promise<void> {
    this.events.push("fence");
  }

  async stop(): Promise<void> {
    this.events.push("stop");
    if (!this.exited) {
      this.exit(0, null);
    }
  }

  signalReady(): void {
    this.events.push("ready");
    this.resolveReady();
  }

  failReadinessNow(): void {
    this.events.push("readinessFailed");
    this.rejectReady(new Error("fake_readiness_failed"));
  }

  exit(code: number | null = 1, signal: string | null = null): void {
    if (this.exited) {
      return;
    }
    this.exited = true;
    this.events.push("exit");
    const event: WorkerProcessExit = { code, signal };
    for (const listener of this.exitListeners) {
      listener(event);
    }
  }
}
