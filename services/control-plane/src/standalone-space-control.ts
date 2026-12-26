import { ContractErrorException, type Space, type SpaceLocation } from "@cloud-chrome/contracts";
import type {
  AuthorizationActor,
  SpaceAuthorizationService
} from "./authorization";
import { LeaseService } from "./leases";
import type {
  ManagedChromiumRuntime,
  SpaceRuntimeStatus
} from "./space-runtime-manager";
import { SpaceRegistry, type SpaceRecord } from "./spaces";

interface SpaceRuntimeCoordinator {
  open(space: SpaceRecord): Promise<ManagedChromiumRuntime>;
  stopSpace(spaceId: string): Promise<void>;
  get(spaceId: string): ManagedChromiumRuntime | undefined;
  status(space: SpaceRecord): SpaceRuntimeStatus;
  setUnexpectedExitHandler?(
    handler: (spaceId: string, generation: number, exitCode: number) => void
  ): void;
}

export interface StandaloneSpaceSummary {
  spaceId: string;
  profileRef: string;
  location: Space["location"];
  lifecycleState: Space["lifecycleState"];
  runtimeGeneration: number;
  runtimeState: "running" | "stopped";
  runtimeId?: string;
  lease: {
    epoch: number;
    expiresAtMs: number;
    runtimeGeneration: number;
  };
}

export class StandaloneSpaceControl {
  private readonly runtimeOperations = new Map<string, Promise<StandaloneSpaceSummary>>();

  constructor(
    private readonly spaces: SpaceRegistry,
    private readonly authorization: SpaceAuthorizationService,
    private readonly leases: LeaseService,
    private readonly runtimes: SpaceRuntimeCoordinator,
    private readonly principal: AuthorizationActor,
    private readonly options: {
      nowMs: () => number;
      leaseTtlMs: number;
      allowSpaceCreation: boolean;
      workerLocation?: SpaceLocation;
      onStateChanged?: () => void | Promise<void>;
      onRuntimeInterrupted?: (spaceId: string) => void;
      /** A browser ended without being asked to. */
      onRuntimeExited?: (spaceId: string, exitCode: number) => void;
    }
  ) {
    this.runtimes.setUnexpectedExitHandler?.((spaceId, generation, exitCode) => {
      this.options.onRuntimeExited?.(spaceId, exitCode);
      this.handleUnexpectedRuntimeExit(spaceId, generation);
    });
  }

  list(): StandaloneSpaceSummary[] {
    return this.authorization.listSpaces(this.principal)
      .map((space) => this.summarize(this.spaces.require(space.id)));
  }

  /** `profileRef` names an existing profile; without it the Space gets its own. */
  create(runtimeHost?: "native-client", profileRef?: string): StandaloneSpaceSummary {
    if (!runtimeHost && !this.options.allowSpaceCreation) {
      throw new ContractErrorException(
        "INVALID_ARGUMENT",
        "Creating additional Spaces requires CLOUD_CHROME_USER_DATA_ROOT"
      );
    }

    const suffix = crypto.randomUUID().toLowerCase();
    const nowMs = this.options.nowMs();
    const space = this.spaces.create({
      id: "space-" + suffix,
      teamId: this.principal.teamId,
      ownerId: this.principal.subjectId,
      profileRef: profileRef ?? "profile-" + suffix,
      location: runtimeHost ? "local" : this.options.workerLocation ?? "local",
      runtimeHost
    });
    if (!runtimeHost) this.spaces.transitionLifecycle(space.id, "stopped");
    this.authorization.grantOwner(space, nowMs);
    this.leases.grant({
      spaceId: space.id,
      principalId: this.principal.subjectId,
      holder: "human",
      runtimeGeneration: space.runtimeGeneration,
      nowMs,
      ttlMs: this.options.leaseTtlMs
    }, this.principal);
    return this.summarize(this.spaces.require(space.id));
  }

  async setRuntime(
    spaceId: string,
    action: "open" | "stop",
    assertAuthority?: () => void,
    actor: AuthorizationActor = this.principal
  ): Promise<StandaloneSpaceSummary> {
    const previous = this.runtimeOperations.get(spaceId);
    const operation = (previous === undefined
      ? Promise.resolve()
      : previous.then(() => undefined, () => undefined))
      .then(() => {
        assertAuthority?.();
        return this.applyRuntimeAction(spaceId, action, actor);
      });
    this.runtimeOperations.set(spaceId, operation);
    return operation.finally(() => {
      if (this.runtimeOperations.get(spaceId) === operation) {
        this.runtimeOperations.delete(spaceId);
      }
    });
  }

  private async applyRuntimeAction(
    spaceId: string,
    action: "open" | "stop",
    actor: AuthorizationActor
  ): Promise<StandaloneSpaceSummary> {
    this.authorization.assertAuthorized({
      spaceId,
      subjectId: actor.subjectId,
      teamId: actor.teamId,
      capability: "manage"
    });
    const space = this.spaces.require(spaceId);
    if (space.runtimeHost === "native-client") {
      throw new ContractErrorException("NOT_AUTHORIZED", "The local browser manages this Space runtime");
    }
    if (space.deletionState !== "active") {
      throw new ContractErrorException("NOT_AUTHORIZED", "Space is pending deletion");
    }

    if (action === "open") {
      const runtime = await this.runtimes.open(space);
      const current = this.spaces.require(spaceId);
      if (
        this.runtimes.status(current).state !== "running" ||
        this.runtimes.get(spaceId) !== runtime
      ) {
        throw new ContractErrorException(
          "RUNTIME_REPLACED",
          "The Chromium process exited while its Space was opening"
        );
      }
      if (current.lifecycleState !== "active") {
        this.spaces.transitionLifecycle(spaceId, "active");
      }
    } else if (this.runtimes.get(spaceId) !== undefined) {
      const fenced = this.spaces.advanceRuntimeGeneration(
        spaceId,
        space.runtimeGeneration + 1
      );
      this.leases.grant({
        spaceId,
        principalId: actor.subjectId,
        holder: "human",
        runtimeGeneration: fenced.runtimeGeneration,
        nowMs: this.options.nowMs(),
        ttlMs: this.options.leaseTtlMs
      }, actor);
      this.spaces.transitionLifecycle(spaceId, "stopped");
      this.options.onRuntimeInterrupted?.(spaceId);
      await this.runtimes.stopSpace(spaceId);
    }
    return this.summarize(this.spaces.require(spaceId));
  }

  private summarize(space: SpaceRecord): StandaloneSpaceSummary {
    const lease = this.leases.get(space.id);
    if (lease === undefined) {
      throw new ContractErrorException("NOT_AUTHORIZED", "Space lease is unavailable");
    }
    const runtime = this.runtimes.status(space);
    return {
      spaceId: space.id,
      profileRef: space.profileRef,
      location: space.location,
      lifecycleState: space.lifecycleState,
      runtimeGeneration: space.runtimeGeneration,
      runtimeState: runtime.state,
      ...(runtime.runtimeId === undefined ? {} : { runtimeId: runtime.runtimeId }),
      lease: {
        epoch: lease.epoch,
        expiresAtMs: lease.expiresAtMs,
        runtimeGeneration: lease.runtimeGeneration
      }
    };
  }

  private handleUnexpectedRuntimeExit(spaceId: string, generation: number): void {
    const current = this.spaces.get(spaceId);
    if (current === undefined || current.runtimeGeneration !== generation) {
      return;
    }
    const nextGeneration = this.spaces.advanceRuntimeGeneration(
      spaceId,
      generation + 1
    );
    this.leases.grant({
      spaceId,
      principalId: this.principal.subjectId,
      holder: "human",
      runtimeGeneration: nextGeneration.runtimeGeneration,
      nowMs: this.options.nowMs(),
      ttlMs: this.options.leaseTtlMs
    }, this.principal);
    this.spaces.transitionLifecycle(spaceId, "stopped");
    this.options.onRuntimeInterrupted?.(spaceId);
    void Promise.resolve(this.options.onStateChanged?.()).catch((error: unknown) => {
      console.error("standalone_state_persist_after_runtime_exit_failed", error);
    });
  }
}
