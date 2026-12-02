export interface NativeSpaceBinding {
  spaceId: string;
  localSpaceId: string;
  profileRef: string;
  runtimeGeneration: number;
  nativeInstanceId?: string;
  channelToken?: string;
}

export interface NativeControlTransition {
  transitionId: string;
  spaceId: string;
  holder: "human" | "agent" | "unowned";
  principalId: string;
  expectedEpoch: number;
  epoch: number;
  runtimeGeneration: number;
  expiresAtMs: number;
  revokedSubjectId?: string;
  previousPrincipalId?: string;
}

export interface NativeControlAckState {
  bindings: NativeSpaceBinding[];
  pending: NativeControlTransition[];
  completed: NativeControlTransition[];
}

/**
 * Tracks control changes that must be installed by the browser process which
 * owns a paired local profile before product control reports success.
 * Callers must authenticate and authorize the product Space before binding.
 */
export class NativeControlAckRegistry {
  private readonly bindings = new Map<string, NativeSpaceBinding>();
  private readonly pending = new Map<string, NativeControlTransition>();
  private readonly completed = new Map<string, NativeControlTransition>();
  private readonly waiters = new Map<string, Set<(acknowledged: boolean) => void>>();

  constructor(state?: NativeControlAckState) {
    for (const binding of state?.bindings ?? []) {
      this.bind(binding);
    }
    for (const transition of state?.pending ?? []) {
      this.prepare(transition);
    }
    for (const transition of state?.completed ?? []) {
      assertValidTransition(transition);
      const previous = this.completed.get(transition.transitionId);
      if (previous && !sameTransition(previous, transition)) {
        throw new Error("native_control_transition_id_conflict");
      }
      this.completed.set(transition.transitionId, { ...transition });
    }
  }

  bind(binding: NativeSpaceBinding): NativeSpaceBinding {
    if (!binding.spaceId.trim() || !binding.localSpaceId.trim() || !binding.profileRef.trim() ||
        !Number.isSafeInteger(binding.runtimeGeneration) || binding.runtimeGeneration < 1) {
      throw new Error("invalid_native_space_binding");
    }
    const current = this.bindings.get(binding.spaceId);
    if (current && (current.localSpaceId !== binding.localSpaceId ||
        current.profileRef !== binding.profileRef)) {
      throw new Error("native_space_binding_conflict");
    }
    for (const existing of this.bindings.values()) {
      if (existing.spaceId !== binding.spaceId &&
          (existing.localSpaceId === binding.localSpaceId ||
           existing.profileRef === binding.profileRef ||
           (binding.channelToken !== undefined && existing.channelToken === binding.channelToken))) {
        throw new Error("native_local_space_already_bound");
      }
    }
    if (binding.channelToken !== undefined &&
        (!binding.channelToken.trim() || binding.channelToken.length > 256)) {
      throw new Error("invalid_native_space_binding");
    }
    if (binding.nativeInstanceId !== undefined &&
        (!binding.nativeInstanceId.trim() || binding.nativeInstanceId.length > 128)) {
      throw new Error("invalid_native_space_binding");
    }
    const generationChanged = current !== undefined &&
      current.runtimeGeneration !== binding.runtimeGeneration;
    const instanceChanged = current !== undefined &&
      current.nativeInstanceId !== binding.nativeInstanceId;
    if (generationChanged || instanceChanged) {
      const retired = this.pending.get(binding.spaceId);
      if (retired) {
        this.pending.delete(binding.spaceId);
        this.wakeWaiters(retired.transitionId, false);
      }
    }
    const stored = {
      ...binding,
      channelToken: generationChanged || instanceChanged
        ? crypto.randomUUID()
        : current?.channelToken ?? binding.channelToken ?? crypto.randomUUID()
    };
    this.bindings.set(binding.spaceId, stored);
    return { ...stored };
  }

  binding(spaceId: string): NativeSpaceBinding | undefined {
    const binding = this.bindings.get(spaceId);
    return binding === undefined ? undefined : { ...binding };
  }

  pendingTransition(spaceId: string): NativeControlTransition | undefined {
    const transition = this.pending.get(spaceId);
    return transition === undefined ? undefined : { ...transition };
  }

  pendingTransitionById(transitionId: string): NativeControlTransition | undefined {
    for (const transition of this.pending.values()) {
      if (transition.transitionId === transitionId) {
        return { ...transition };
      }
    }
    return undefined;
  }

  completedTransition(transitionId: string): NativeControlTransition | undefined {
    const transition = this.completed.get(transitionId);
    return transition === undefined ? undefined : { ...transition };
  }

  prepare(transition: NativeControlTransition): "unpaired" | "pending" | "completed" {
    const result = this.validate(transition);
    if (result === "unpaired" || result === "pending" || result === "completed") {
      return result;
    }
    this.pending.set(transition.spaceId, { ...transition });
    return "pending";
  }

  validate(transition: NativeControlTransition): "unpaired" | "ready" | "pending" | "completed" {
    assertValidTransition(transition);
    const binding = this.bindings.get(transition.spaceId);
    if (binding === undefined) {
      return "unpaired";
    }
    if (binding.runtimeGeneration !== transition.runtimeGeneration) {
      throw new Error("native_control_runtime_replaced");
    }
    for (const [spaceId, pending] of this.pending) {
      if (spaceId !== transition.spaceId && pending.transitionId === transition.transitionId) {
        throw new Error("native_control_transition_id_conflict");
      }
    }
    const completedById = this.completed.get(transition.transitionId);
    if (completedById && completedById.spaceId !== transition.spaceId) {
      throw new Error("native_control_transition_id_conflict");
    }
    const current = this.pending.get(transition.spaceId);
    if (current) {
      if (current.transitionId === transition.transitionId &&
          sameTransition(current, transition)) {
        return "pending";
      }
      throw new Error("native_control_transition_pending");
    }
    const completed = this.completed.get(transition.transitionId);
    if (completed) {
      if (sameTransition(completed, transition)) {
        return "completed";
      }
      throw new Error("native_control_transition_id_conflict");
    }
    return "ready";
  }

  next(
    channelToken: string,
    localSpaceId: string,
    profileRef: string
  ): NativeControlTransition[] {
    return [...this.pending.values()]
      .filter((transition) => {
        const binding = this.bindings.get(transition.spaceId);
        return binding?.channelToken === channelToken &&
          binding.localSpaceId === localSpaceId && binding.profileRef === profileRef;
      })
      .map((transition) => ({ ...transition }));
  }

  acknowledge(
    channelToken: string,
    localSpaceId: string,
    profileRef: string,
    transitionId: string
  ): "applied" | "idempotent" | "stale" {
    const transition = [...this.pending.entries()].find(([, candidate]) =>
      candidate.transitionId === transitionId);
    if (transition === undefined) {
      const completed = this.completed.get(transitionId);
      if (completed === undefined) {
        return "stale";
      }
      const binding = this.bindings.get(completed.spaceId);
      return binding?.channelToken === channelToken &&
        binding.localSpaceId === localSpaceId && binding.profileRef === profileRef &&
        binding.runtimeGeneration === completed.runtimeGeneration
        ? "idempotent" : "stale";
    }
    const [spaceId] = transition;
    const binding = this.bindings.get(spaceId);
    if (binding?.channelToken !== channelToken ||
        binding.localSpaceId !== localSpaceId || binding.profileRef !== profileRef) {
      return "stale";
    }
    this.pending.delete(spaceId);
    this.completed.set(transitionId, { ...transition[1] });
    this.wakeWaiters(transitionId, true);
    return "applied";
  }

  isPending(spaceId: string): boolean {
    return this.pending.has(spaceId);
  }

  waitForAcknowledgement(transitionId: string, timeoutMs: number): Promise<boolean> {
    if (this.completed.has(transitionId)) {
      return Promise.resolve(true);
    }
    if (![...this.pending.values()].some((item) => item.transitionId === transitionId)) {
      return Promise.resolve(false);
    }
    return new Promise((resolve) => {
      const finish = (acknowledged: boolean) => {
        clearTimeout(timeout);
        const waiters = this.waiters.get(transitionId);
        waiters?.delete(onAcknowledged);
        if (waiters?.size === 0) {
          this.waiters.delete(transitionId);
        }
        resolve(acknowledged);
      };
      const onAcknowledged = (acknowledged: boolean) => finish(acknowledged);
      const timeout = setTimeout(() => finish(false), timeoutMs);
      const waiters = this.waiters.get(transitionId) ?? new Set<(acknowledged: boolean) => void>();
      waiters.add(onAcknowledged);
      this.waiters.set(transitionId, waiters);
    });
  }

  private wakeWaiters(transitionId: string, acknowledged: boolean): void {
    for (const wake of this.waiters.get(transitionId) ?? []) {
      wake(acknowledged);
    }
    this.waiters.delete(transitionId);
  }

  snapshot(): NativeControlAckState {
    return {
      bindings: [...this.bindings.values()].map((item) => ({ ...item })),
      pending: [...this.pending.values()].map((item) => ({ ...item })),
      completed: [...this.completed.values()].map((item) => ({ ...item }))
    };
  }
}

function sameTransition(
  left: NativeControlTransition,
  right: NativeControlTransition
): boolean {
  return left.transitionId === right.transitionId && left.spaceId === right.spaceId &&
    left.holder === right.holder && left.principalId === right.principalId &&
    left.expectedEpoch === right.expectedEpoch && left.epoch === right.epoch &&
    left.runtimeGeneration === right.runtimeGeneration &&
    left.expiresAtMs === right.expiresAtMs &&
    left.revokedSubjectId === right.revokedSubjectId &&
    left.previousPrincipalId === right.previousPrincipalId;
}

function assertValidTransition(transition: NativeControlTransition): void {
  if (!transition.transitionId?.trim() || !transition.spaceId?.trim() ||
      !transition.principalId?.trim() ||
      !["human", "agent", "unowned"].includes(transition.holder) ||
      !Number.isSafeInteger(transition.epoch) || transition.epoch < 1 ||
      !Number.isSafeInteger(transition.expectedEpoch) || transition.expectedEpoch < 0 ||
      !Number.isSafeInteger(transition.runtimeGeneration) || transition.runtimeGeneration < 1 ||
      !Number.isFinite(transition.expiresAtMs) || transition.expiresAtMs <= 0 ||
      (transition.revokedSubjectId !== undefined && !transition.revokedSubjectId.trim()) ||
      (transition.previousPrincipalId !== undefined && !transition.previousPrincipalId.trim())) {
    throw new Error("invalid_native_control_transition");
  }
}
