import { ContractErrorException, type Space } from "@cloud-chrome/contracts";
import type { RuntimeGenerationSink } from "./spaces";
import type { InMemoryStore } from "./store";

export type RuntimeAllocationState =
  | "starting"
  | "running"
  | "disconnected"
  | "stopped"
  | "failed";

export interface RuntimeAllocation {
  spaceId: string;
  runtimeId: string;
  workerId: string;
  generation: number;
  profileRef: string;
  state: RuntimeAllocationState;
  lastHeartbeatMs: number;
}

export interface RuntimeLaunchInput {
  spaceId: string;
  profileRef: string;
  generation: number;
}

export interface RuntimeLaunchResult {
  runtimeId: string;
  workerId: string;
}

export interface RuntimeProvider {
  launch(input: RuntimeLaunchInput): RuntimeLaunchResult;
  /** Returns only after the provider has rejected writes from this runtime. */
  fence(runtimeId: string): void;
  stop(runtimeId: string): void;
}

export class FakeRuntimeProvider implements RuntimeProvider {
  private nextId = 1;
  readonly launches: RuntimeLaunchInput[] = [];
  readonly fencedRuntimeIds: string[] = [];
  readonly stoppedRuntimeIds: string[] = [];
  failNextLaunch = false;

  launch(input: RuntimeLaunchInput): RuntimeLaunchResult {
    if (this.failNextLaunch) {
      this.failNextLaunch = false;
      throw new Error("runtime_launch_failed");
    }

    this.launches.push({ ...input });
    const suffix = this.nextId++;
    return {
      runtimeId: "runtime-" + suffix,
      workerId: "worker-" + suffix
    };
  }

  fence(runtimeId: string): void {
    this.fencedRuntimeIds.push(runtimeId);
  }

  stop(runtimeId: string): void {
    this.stoppedRuntimeIds.push(runtimeId);
  }
}

export class RuntimeService {
  constructor(
    private readonly store: InMemoryStore,
    private readonly provider: RuntimeProvider,
    private readonly heartbeatTimeoutMs = 30_000,
    private readonly generationSink?: RuntimeGenerationSink
  ) {
    if (!Number.isInteger(heartbeatTimeoutMs) || heartbeatTimeoutMs <= 0) {
      throw new RangeError("invalid_heartbeat_timeout");
    }
  }

  allocate(space: Pick<Space, "id" | "profileRef" | "runtimeGeneration">, nowMs: number): RuntimeAllocation {
    const current = this.store.runtimes.get(space.id);
    if (
      current &&
      current.profileRef === space.profileRef &&
      current.generation === space.runtimeGeneration
    ) {
      if (current.state === "running") {
        return cloneAllocation(current);
      }
      if (current.state === "disconnected") {
        const reconnected = {
          ...current,
          state: "running" as const,
          lastHeartbeatMs: nowMs
        };
        this.store.runtimes.set(space.id, reconnected);
        return cloneAllocation(reconnected);
      }
    }
    if (
      current &&
      (current.state === "running" || current.state === "disconnected") &&
      current.generation > space.runtimeGeneration
    ) {
      throw new ContractErrorException(
        "RUNTIME_REPLACED",
        "Space runtime generation is stale"
      );
    }
    if (current?.state === "running" || current?.state === "disconnected") {
      this.retire(current);
    }

    const generation = current
      ? Math.max(current.generation + 1, space.runtimeGeneration)
      : Math.max(space.runtimeGeneration, 1);
    return this.start(space.id, space.profileRef, generation, nowMs);
  }

  replace(spaceId: string, nowMs: number): RuntimeAllocation {
    const current = this.store.runtimes.get(spaceId);
    if (!current) {
      throw new Error("runtime_not_found");
    }

    if (current.state !== "running" && current.state !== "disconnected") {
      throw new ContractErrorException("RUNTIME_REPLACED", "Runtime is not replaceable");
    }
    this.retire(current);
    return this.start(current.spaceId, current.profileRef, current.generation + 1, nowMs);
  }

  heartbeat(spaceId: string, runtimeId: string, nowMs: number): RuntimeAllocation {
    const current = this.requireCurrent(spaceId, runtimeId);
    if (current.state !== "running" && current.state !== "disconnected") {
      throw new ContractErrorException("RUNTIME_REPLACED", "Runtime is not accepting heartbeats");
    }
    const updated = {
      ...current,
      state: "running" as const,
      lastHeartbeatMs: nowMs
    };
    this.store.runtimes.set(spaceId, updated);
    return cloneAllocation(updated);
  }

  disconnect(spaceId: string, runtimeId: string): RuntimeAllocation {
    const current = this.requireCurrent(spaceId, runtimeId);
    const updated = { ...current, state: "disconnected" as const };
    this.store.runtimes.set(spaceId, updated);
    return cloneAllocation(updated);
  }

  stop(spaceId: string): RuntimeAllocation {
    const current = this.store.runtimes.get(spaceId);
    if (!current) {
      throw new Error("runtime_not_found");
    }
    if (current.state === "stopped") {
      return cloneAllocation(current);
    }
    if (current.state === "running" || current.state === "disconnected") {
      this.provider.fence(current.runtimeId);
    }
    this.provider.stop(current.runtimeId);
    const updated = { ...current, state: "stopped" as const };
    this.store.runtimes.set(spaceId, updated);
    return cloneAllocation(updated);
  }

  reconcile(nowMs: number): RuntimeAllocation[] {
    const stopped: RuntimeAllocation[] = [];
    for (const allocation of this.store.runtimes.values()) {
      if (
        allocation.state === "running" &&
        nowMs - allocation.lastHeartbeatMs > this.heartbeatTimeoutMs
      ) {
        this.retire(allocation);
        stopped.push(cloneAllocation(this.store.runtimes.get(allocation.spaceId)!));
      }
    }
    return stopped;
  }

  get(spaceId: string): RuntimeAllocation | undefined {
    const allocation = this.store.runtimes.get(spaceId);
    return allocation === undefined ? undefined : cloneAllocation(allocation);
  }

  assertCurrent(
    spaceId: string,
    runtimeId: string,
    generation: number
  ): RuntimeAllocation {
    const current = this.requireCurrent(spaceId, runtimeId);
    if (current.generation !== generation) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Runtime generation is stale");
    }
    return cloneAllocation(current);
  }

  private start(
    spaceId: string,
    profileRef: string,
    generation: number,
    nowMs: number
  ): RuntimeAllocation {
    this.generationSink?.advanceRuntimeGeneration(spaceId, generation);
    let launched: RuntimeLaunchResult;
    try {
      launched = this.provider.launch({ spaceId, profileRef, generation });
    } catch {
      const failed: RuntimeAllocation = {
        spaceId,
        runtimeId: "failed:" + spaceId + ":" + generation,
        workerId: "",
        generation,
        profileRef,
        state: "failed",
        lastHeartbeatMs: nowMs
      };
      this.store.runtimes.set(spaceId, failed);
      return cloneAllocation(failed);
    }

    const started: RuntimeAllocation = {
      spaceId,
      runtimeId: launched.runtimeId,
      workerId: launched.workerId,
      generation,
      profileRef,
      state: "running",
      lastHeartbeatMs: nowMs
    };
    this.store.runtimes.set(spaceId, started);
    return cloneAllocation(started);
  }

  private retire(allocation: RuntimeAllocation): void {
    this.provider.fence(allocation.runtimeId);
    this.provider.stop(allocation.runtimeId);
    this.store.runtimes.set(allocation.spaceId, {
      ...allocation,
      state: "stopped"
    });
  }

  private requireCurrent(spaceId: string, runtimeId: string): RuntimeAllocation {
    const current = this.store.runtimes.get(spaceId);
    if (!current || current.runtimeId !== runtimeId) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Runtime is not current");
    }
    return current;
  }
}

function cloneAllocation(allocation: RuntimeAllocation): RuntimeAllocation {
  return { ...allocation };
}
