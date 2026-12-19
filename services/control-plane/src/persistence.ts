import {
  ContractErrorException,
  validateControlView,
  validateSpace,
  validateTask,
  type ControlView,
  type Lease,
  type Task,
  type TransferRecord,
  type TransferResult
} from "@cloud-chrome/contracts";
import type { SpaceMembership, SpaceAuthorizationService } from "./authorization";
import type { RuntimeAllocation } from "./runtimes";
import { validateRuntimeHost, type SpaceRecord, type SpaceRegistry } from "./spaces";
import type { InMemoryStore } from "./store";
import type { NativeControlAckState } from "./native-control-ack";
import { NativeControlAckRegistry } from "./native-control-ack";

export interface ControlPlaneState {
  version: 1;
  spaces: SpaceRecord[];
  memberships: SpaceMembership[];
  leases: Lease[];
  runtimes: RuntimeAllocation[];
  tasks: Task[];
  transfers: TransferRecord[];
  nativeControl?: NativeControlAckState;
  /** Additive: control views per Space. States written before this existed have none. */
  controlViews?: ControlView[];
}

export interface ControlPlaneFileAdapter {
  read(path: string): Promise<string | undefined>;
  write(path: string, contents: string): Promise<void>;
}

export class BunControlPlaneFileAdapter implements ControlPlaneFileAdapter {
  async read(path: string): Promise<string | undefined> {
    const bun = getBun();
    try {
      return await bun.file(path).text();
    } catch (error) {
      if (isNotFound(error)) {
        return undefined;
      }
      throw error;
    }
  }

  async write(path: string, contents: string): Promise<void> {
    await getBun().write(path, contents);
  }
}

/**
 * Adapter-backed control-plane snapshot persistence.
 *
 * This is a deterministic local seam, not a database or a claim of crash-safe
 * production durability. Callers explicitly capture and restore validated
 * state so persistence does not silently bypass service invariants.
 */
export class JsonControlPlanePersistence {
  private operationTail: Promise<void> = Promise.resolve();

  constructor(
    private readonly path: string,
    private readonly adapter: ControlPlaneFileAdapter = new BunControlPlaneFileAdapter()
  ) {}

  load(): Promise<ControlPlaneState> {
    return this.enqueue(async () => this.readState());
  }

  save(state: ControlPlaneState): Promise<void> {
    return this.enqueue(async () => {
      validateState(state);
      await this.writeState(state);
    });
  }

  saveFrom(
    spaces: SpaceRegistry,
    authorization: SpaceAuthorizationService,
    store: InMemoryStore,
    nativeControl?: NativeControlAckState
  ): Promise<ControlPlaneState> {
    return this.enqueue(async () => {
      const state = captureState(spaces, authorization, store, nativeControl);
      validateState(state);
      await this.writeState(state);
      return cloneState(state);
    });
  }

  restoreInto(
    spaces: SpaceRegistry,
    authorization: SpaceAuthorizationService,
    store: InMemoryStore
  ): Promise<void> {
    return this.enqueue(async () => {
      const state = await this.readState();
      applyState(state, spaces, authorization, store);
    });
  }

  private async readState(): Promise<ControlPlaneState> {
    const raw = await this.adapter.read(this.path);
    if (raw === undefined || raw.trim().length === 0) {
      return emptyState();
    }
    let parsed: unknown;
    try {
      parsed = JSON.parse(raw);
    } catch {
      throw new ContractErrorException("INVALID_ARGUMENT", "Control-plane JSON is invalid");
    }
    if (!isStateShape(parsed)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Control-plane snapshot schema is invalid");
    }
    validateState(parsed);
    return cloneState(parsed);
  }

  private writeState(state: ControlPlaneState): Promise<void> {
    return this.adapter.write(this.path, JSON.stringify(state, null, 2) + "\n");
  }

  private enqueue<T>(operation: () => Promise<T>): Promise<T> {
    const result = this.operationTail.then(operation);
    this.operationTail = result.then(() => undefined, () => undefined);
    return result;
  }
}

function captureState(
  spaces: SpaceRegistry,
  authorization: SpaceAuthorizationService,
  store: InMemoryStore,
  nativeControl?: NativeControlAckState
): ControlPlaneState {
  return {
    version: 1,
    spaces: spaces.snapshot(),
    memberships: authorization.snapshot(),
    leases: [...store.leases.values()].map(cloneLease),
    runtimes: [...store.runtimes.values()].map(cloneRuntime),
    tasks: [...store.tasks.values()].map(cloneTask),
    transfers: [...store.transfers.values()].map(cloneTransfer),
    ...(nativeControl === undefined ? {} : { nativeControl }),
    ...controlViewsOf(spaces, store)
  };
}

/** Views of Spaces that still exist and have (or had) an agent session; an empty list is left out. */
function controlViewsOf(spaces: SpaceRegistry, store: InMemoryStore): { controlViews?: ControlView[] } {
  const views = [...store.controlViews.values()]
    .filter((view) => view.phase !== "none" && spaces.get(view.spaceId) !== undefined)
    .map((view) => structuredClone(view));
  return views.length === 0 ? {} : { controlViews: views };
}

function applyState(
  state: ControlPlaneState,
  spaces: SpaceRegistry,
  authorization: SpaceAuthorizationService,
  store: InMemoryStore
): void {
  validateState(state);
  spaces.restore(state.spaces);
  authorization.restore(state.memberships);
  store.leases.clear();
  store.runtimes.clear();
  store.tasks.clear();
  store.transfers.clear();
  for (const lease of state.leases) {
    store.leases.set(lease.spaceId, cloneLease(lease));
  }
  for (const runtime of state.runtimes) {
    store.runtimes.set(runtime.spaceId, cloneRuntime(runtime));
  }
  for (const task of state.tasks) {
    store.tasks.set(task.id, cloneTask(task));
  }
  for (const transfer of state.transfers) {
    store.transfers.set(transfer.transferId, cloneTransfer(transfer));
  }
  store.controlViews.clear();
  for (const view of state.controlViews ?? []) {
    store.controlViews.set(view.spaceId, structuredClone(view));
  }
}

function validateState(state: ControlPlaneState): void {
  if (state.version !== 1) {
    throw new ContractErrorException("INVALID_ARGUMENT", "Unsupported control-plane snapshot version");
  }
  if (
    !Array.isArray(state.spaces) ||
    !Array.isArray(state.memberships) ||
    !Array.isArray(state.leases) ||
    !Array.isArray(state.runtimes) ||
    !Array.isArray(state.tasks) ||
    !Array.isArray(state.transfers)
  ) {
    throw new ContractErrorException("INVALID_ARGUMENT", "Control-plane snapshot arrays are invalid");
  }

  const spaceIds = new Set<string>();
  const spaceTeams = new Map<string, string>();
  for (const space of state.spaces) {
    validateSpaceRecord(space);
    if (spaceIds.has(space.id)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Duplicate Space in snapshot");
    }
    spaceIds.add(space.id);
    spaceTeams.set(space.id, space.teamId);
  }

  const membershipKeys = new Set<string>();
  for (const membership of state.memberships) {
    validateMembership(membership);
    const key = membership.spaceId + "\u0000" + membership.subjectId;
    if (
      membershipKeys.has(key) ||
      !spaceIds.has(membership.spaceId) ||
      spaceTeams.get(membership.spaceId) !== membership.teamId
    ) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Membership scope is invalid");
    }
    membershipKeys.add(key);
  }

  const leaseSpaces = new Set<string>();
  for (const lease of state.leases) {
    validateLease(lease);
    if (leaseSpaces.has(lease.spaceId) || !spaceIds.has(lease.spaceId)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Lease scope is invalid");
    }
    leaseSpaces.add(lease.spaceId);
  }

  const runtimeSpaces = new Set<string>();
  for (const runtime of state.runtimes) {
    validateRuntime(runtime);
    if (runtimeSpaces.has(runtime.spaceId) || !spaceIds.has(runtime.spaceId)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Runtime scope is invalid");
    }
    runtimeSpaces.add(runtime.spaceId);
  }

  const taskIds = new Set<string>();
  for (const task of state.tasks) {
    if (typeof task !== "object" || task === null) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Task snapshot is invalid");
    }
    try {
      validateTask(task);
    } catch {
      throw new ContractErrorException("INVALID_ARGUMENT", "Task snapshot is invalid");
    }
    if (taskIds.has(task.id) || !spaceIds.has(task.spaceId)) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Task scope is invalid");
    }
    taskIds.add(task.id);
  }

  const transferIds = new Set<string>();
  const idempotencyKeys = new Set<string>();
  for (const transfer of state.transfers) {
    validateTransfer(transfer);
    if (
      transferIds.has(transfer.transferId) ||
      idempotencyKeys.has(transfer.idempotencyKey) ||
      !spaceIds.has(transfer.sourceSpaceId) ||
      !spaceIds.has(transfer.destinationSpaceId) ||
      transfer.sourceSpaceId === transfer.destinationSpaceId
    ) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Transfer scope is invalid");
    }
    transferIds.add(transfer.transferId);
    idempotencyKeys.add(transfer.idempotencyKey);
  }
  if (state.controlViews !== undefined) {
    const seen = new Set<string>();
    try {
      if (!Array.isArray(state.controlViews)) throw new Error("control_views_not_array");
      for (const view of state.controlViews) {
        validateControlView(view);
        if (seen.has(view.spaceId) || !spaceIds.has(view.spaceId)) throw new Error("control_view_scope");
        seen.add(view.spaceId);
      }
    } catch {
      throw new ContractErrorException("INVALID_ARGUMENT", "Control view snapshot is invalid");
    }
  }
  if (state.nativeControl !== undefined) {
    try {
      new NativeControlAckRegistry(state.nativeControl);
      for (const binding of state.nativeControl.bindings) {
        const pairedSpace = state.spaces.find((space) => space.id === binding.spaceId);
        if (!pairedSpace || pairedSpace.location !== "local") {
          throw new Error("native_binding_unknown_space");
        }
      }
    } catch {
      throw new ContractErrorException("INVALID_ARGUMENT", "Native control snapshot is invalid");
    }
  }
}

function validateSpaceRecord(space: SpaceRecord): void {
  if (
    typeof space !== "object" ||
    space === null ||
    typeof space.id !== "string" ||
    typeof space.teamId !== "string" ||
    typeof space.ownerId !== "string" ||
    typeof space.profileRef !== "string" ||
    (space.deletionState !== "active" && space.deletionState !== "deletion_requested")
  ) {
    throw new ContractErrorException("INVALID_ARGUMENT", "Space snapshot is invalid");
  }
  validateSpace(space);
  validateRuntimeHost(space);
  if (space.deletionRequestedAtMs !== undefined && !Number.isFinite(space.deletionRequestedAtMs)) {
    throw new ContractErrorException("INVALID_ARGUMENT", "Space deletion time is invalid");
  }
}

function validateMembership(membership: SpaceMembership): void {
  if (
    typeof membership !== "object" ||
    membership === null ||
    typeof membership.spaceId !== "string" ||
    membership.spaceId.trim().length === 0 ||
    typeof membership.subjectId !== "string" ||
    membership.subjectId.trim().length === 0 ||
    typeof membership.teamId !== "string" ||
    membership.teamId.trim().length === 0 ||
    !["owner", "member", "agent"].includes(membership.role) ||
    !Array.isArray(membership.capabilities) ||
    membership.capabilities.some((capability) => !["observe", "control", "manage"].includes(capability)) ||
    !Number.isFinite(membership.grantedAtMs)
  ) {
    throw new ContractErrorException("INVALID_ARGUMENT", "Membership snapshot is invalid");
  }
}

function validateLease(lease: Lease): void {
  if (
    typeof lease !== "object" ||
    lease === null ||
    typeof lease.spaceId !== "string" ||
    lease.spaceId.trim().length === 0 ||
    typeof lease.principalId !== "string" ||
    lease.principalId.trim().length === 0 ||
    !["human", "agent", "unowned"].includes(lease.holder) ||
    !Number.isInteger(lease.epoch) ||
    lease.epoch <= 0 ||
    !Number.isFinite(lease.expiresAtMs) ||
    !Number.isInteger(lease.runtimeGeneration) ||
    lease.runtimeGeneration < 0
  ) {
    throw new ContractErrorException("INVALID_ARGUMENT", "Lease snapshot is invalid");
  }
}

function validateRuntime(runtime: RuntimeAllocation): void {
  if (
    typeof runtime !== "object" ||
    runtime === null ||
    typeof runtime.spaceId !== "string" ||
    runtime.spaceId.trim().length === 0 ||
    typeof runtime.runtimeId !== "string" ||
    runtime.runtimeId.trim().length === 0 ||
    typeof runtime.workerId !== "string" ||
    typeof runtime.profileRef !== "string" ||
    runtime.profileRef.trim().length === 0 ||
    !["starting", "running", "disconnected", "stopped", "failed"].includes(runtime.state) ||
    !Number.isInteger(runtime.generation) ||
    runtime.generation < 0 ||
    !Number.isFinite(runtime.lastHeartbeatMs)
  ) {
    throw new ContractErrorException("INVALID_ARGUMENT", "Runtime snapshot is invalid");
  }
}

function validateTransfer(transfer: TransferRecord): void {
  if (
    typeof transfer !== "object" ||
    transfer === null ||
    typeof transfer.transferId !== "string" ||
    transfer.transferId.trim().length === 0 ||
    typeof transfer.idempotencyKey !== "string" ||
    transfer.idempotencyKey.trim().length === 0 ||
    typeof transfer.url !== "string" ||
    transfer.url.trim().length === 0 ||
    !["requested", "destination_allocating", "opening", "ready", "source_close_requested", "completed", "failed", "cancelled"].includes(transfer.phase) ||
    !Number.isInteger(transfer.sourceRuntimeGeneration) ||
    transfer.sourceRuntimeGeneration <= 0 ||
    !Number.isInteger(transfer.sourceTabGeneration) ||
    transfer.sourceTabGeneration < 0 ||
    (transfer.sourceDocumentIdentity !== undefined &&
      (typeof transfer.sourceDocumentIdentity !== "string" ||
        transfer.sourceDocumentIdentity.length === 0 ||
        transfer.sourceDocumentIdentity.length > 256)) ||
    (transfer.destinationRuntimeGeneration !== undefined &&
      (!Number.isInteger(transfer.destinationRuntimeGeneration) || transfer.destinationRuntimeGeneration <= 0)) ||
    (transfer.destinationTabGeneration !== undefined &&
      (!Number.isInteger(transfer.destinationTabGeneration) || transfer.destinationTabGeneration < 0)) ||
    (transfer.destinationUrl !== undefined &&
      (typeof transfer.destinationUrl !== "string" || transfer.destinationUrl.length === 0 ||
        transfer.destinationUrl.length > 4_096)) ||
    !isTransferResult(transfer.result) ||
    !Number.isFinite(transfer.createdAtMs) ||
    !Number.isFinite(transfer.updatedAtMs) ||
    (transfer.failureReason !== undefined && typeof transfer.failureReason !== "string") ||
    (transfer.cancellationReason !== undefined && typeof transfer.cancellationReason !== "string")
  ) {
    throw new ContractErrorException("INVALID_ARGUMENT", "Transfer snapshot is invalid");
  }
}

function isTransferResult(value: unknown): value is TransferResult {
  if (typeof value !== "object" || value === null) {
    return false;
  }
  const result = value as Partial<TransferResult>;
  return (
    ["pending", "completed", "partial", "failed", "cancelled", "uncertain"].includes(
      result.outcome ?? ""
    ) &&
    typeof result.retryable === "boolean" &&
    typeof result.destinationReady === "boolean" &&
    ["not_started", "allocating", "opening", "ready", "unknown"].includes(
      result.destinationState ?? ""
    ) &&
    typeof result.sourceCloseRequested === "boolean" &&
    typeof result.sourceClosed === "boolean" &&
    typeof result.sourceRetained === "boolean" &&
    ["open", "closed", "unknown"].includes(result.sourceState ?? "") &&
    typeof result.partial === "boolean" &&
    (result.destinationTabId === undefined || typeof result.destinationTabId === "string") &&
    (result.reason === undefined || typeof result.reason === "string")
  );
}

function isStateShape(value: unknown): value is ControlPlaneState {
  if (typeof value !== "object" || value === null) {
    return false;
  }
  const candidate = value as Partial<ControlPlaneState>;
  return candidate.version === 1 &&
    Array.isArray(candidate.spaces) &&
    Array.isArray(candidate.memberships) &&
    Array.isArray(candidate.leases) &&
    Array.isArray(candidate.runtimes) &&
    Array.isArray(candidate.tasks) &&
    Array.isArray(candidate.transfers) &&
    (candidate.nativeControl === undefined || isNativeControlState(candidate.nativeControl)) &&
    (candidate.controlViews === undefined || Array.isArray(candidate.controlViews));
}

function isNativeControlState(value: unknown): value is NativeControlAckState {
  if (typeof value !== "object" || value === null || Array.isArray(value)) return false;
  const state = value as Record<string, unknown>;
  return Array.isArray(state.bindings) && Array.isArray(state.pending) && Array.isArray(state.completed);
}

function emptyState(): ControlPlaneState {
  return {
    version: 1,
    spaces: [],
    memberships: [],
    leases: [],
    runtimes: [],
    tasks: [],
    transfers: []
  };
}

function cloneState(state: ControlPlaneState): ControlPlaneState {
  return {
    version: 1,
    spaces: state.spaces.map((space) => ({ ...space })),
    memberships: state.memberships.map((membership) => ({
      ...membership,
      capabilities: [...membership.capabilities]
    })),
    leases: state.leases.map(cloneLease),
    runtimes: state.runtimes.map(cloneRuntime),
    tasks: state.tasks.map(cloneTask),
    transfers: state.transfers.map(cloneTransfer),
    ...(state.nativeControl === undefined ? {} : { nativeControl: cloneNativeControl(state.nativeControl) }),
    ...(state.controlViews === undefined ? {} : {
      controlViews: state.controlViews.map((view) => structuredClone(view))
    })
  };
}

function cloneNativeControl(state: NativeControlAckState): NativeControlAckState {
  return {
    bindings: state.bindings.map((item) => ({ ...item })),
    pending: state.pending.map((item) => ({ ...item })),
    completed: state.completed.map((item) => ({ ...item }))
  };
}

function cloneLease(lease: Lease): Lease {
  return { ...lease };
}

function cloneRuntime(runtime: RuntimeAllocation): RuntimeAllocation {
  return { ...runtime };
}

function cloneTask(task: Task): Task {
  return {
    ...task,
    pages: Object.fromEntries(
      Object.entries(task.pages).map(([label, binding]) => [label, { ...binding }])
    )
  };
}

function cloneTransfer(transfer: TransferRecord): TransferRecord {
  return {
    ...transfer,
    result: { ...transfer.result }
  };
}

interface BunFile {
  text(): Promise<string>;
}

interface BunRuntime {
  file(path: string): BunFile;
  write(path: string, contents: string): Promise<number>;
}

function getBun(): BunRuntime {
  const runtime = (globalThis as { Bun?: BunRuntime }).Bun;
  if (runtime === undefined) {
    throw new Error("bun_runtime_required");
  }
  return runtime;
}

function isNotFound(error: unknown): boolean {
  return typeof error === "object" && error !== null && "code" in error && error.code === "ENOENT";
}
