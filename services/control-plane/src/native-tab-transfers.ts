import { createHash, randomUUID } from "node:crypto";
import { ContractErrorException, PROTOCOL_VERSION, type TransferRecord } from "@cloud-chrome/contracts";
import type { AuthorizationActor, SpaceAuthorizationService } from "./authorization";
import { ChromiumTransferCoordinator, type TransferRuntimeCoordinator } from "./chromium-transfer";
import type { LeaseService } from "./leases";
import type { NativeCommandBridge } from "./native-command-bridge";
import type { NativeControlAckRegistry, NativeSpaceBinding } from "./native-control-ack";
import { NativeTransferSource } from "./native-transfer-source";
import { LocalSourceRemoteDestinationCoordinator } from "./remote-transfer-runtime";
import type { SpaceRegistry } from "./spaces";
import type { TransferService } from "./transfers";

export interface NativeTabTransferInput {
  action: "start" | "retry" | "status" | "cancel";
  transferId: string;
  sourceHandle: string;
  destinationSpaceId: string;
}

interface NativeTransferContext {
  binding: NativeSpaceBinding;
  registry: NativeControlAckRegistry;
  commands: NativeCommandBridge;
  actor: AuthorizationActor;
  assertSessionActive(): void;
}

interface ActiveTransfer {
  grant: string;
  ready: Promise<TransferRecord>;
  execution: Promise<TransferRecord>;
}

/** Runs the normal URL-transfer transaction with a browser-owned source and a worker destination. */
export class NativeTabTransfers {
  private readonly active = new Map<string, ActiveTransfer>();

  constructor(
    private readonly transfers: TransferService,
    private readonly spaces: SpaceRegistry,
    private readonly authorization: SpaceAuthorizationService,
    private readonly leases: LeaseService,
    private readonly worker: TransferRuntimeCoordinator,
    private readonly now: () => number,
    private readonly persist?: () => Promise<void>
  ) {}

  async handle(input: NativeTabTransferInput, context: NativeTransferContext): Promise<TransferRecord> {
    const { binding, actor, registry, commands, assertSessionActive } = context;
    const sourceSpaceId = binding.spaceId;
    const { destinationSpaceId, sourceHandle, transferId, action } = input;
    this.authorization.assertAuthorized({ ...actor, spaceId: sourceSpaceId, capability: "control" });
    this.authorization.assertAuthorized({ ...actor, spaceId: destinationSpaceId, capability: "control" });
    const sourceSpace = this.spaces.require(sourceSpaceId);
    const destination = this.spaces.require(destinationSpaceId);
    if (sourceSpace.runtimeHost !== "native-client" || sourceSpace.location !== "local" ||
        destination.location !== "cloud" || destination.runtimeHost === "native-client") {
      throw new ContractErrorException("INVALID_ARGUMENT", "Choose a paired native source and a cloud destination");
    }
    const sourceLease = this.leases.get(sourceSpaceId);
    const destinationLease = this.leases.get(destinationSpaceId);
    if (!sourceLease || !destinationLease) throw new ContractErrorException("LEASE_STALE", "Missing transfer lease");
    const grant = createHash("sha256").update(JSON.stringify([
      "native-tab-transfer", transferId, sourceHandle, sourceSpaceId, binding.nativeInstanceId, binding.channelToken,
      binding.runtimeGeneration, destinationSpaceId, destination.runtimeGeneration, actor.subjectId, actor.teamId,
      sourceLease.epoch, destinationLease.epoch
    ])).digest("hex");
    const deadlineMs = this.now() + 60_000;
    const assertAuthority = () => {
      assertSessionActive();
      const current = registry.binding(sourceSpaceId);
      if (!current || current.channelToken !== binding.channelToken ||
          current.nativeInstanceId !== binding.nativeInstanceId || current.runtimeGeneration !== binding.runtimeGeneration ||
          current.localSpaceId !== binding.localSpaceId || registry.isPending(sourceSpaceId)) {
        throw new ContractErrorException("RUNTIME_REPLACED", "Native source binding changed");
      }
      for (const [spaceId, epoch, generation] of [
        [sourceSpaceId, sourceLease.epoch, binding.runtimeGeneration],
        [destinationSpaceId, destinationLease.epoch, destination.runtimeGeneration]
      ] as const) {
        this.authorization.assertAuthorized({ ...actor, spaceId, capability: "control" });
        const space = this.spaces.require(spaceId);
        const lease = this.leases.get(spaceId);
        if (space.lifecycleState !== "active" || space.deletionState !== "active" ||
            space.runtimeGeneration !== generation || (spaceId === destinationSpaceId &&
              this.worker.runtimeGenerationFor(spaceId) !== generation)) {
          throw new ContractErrorException("RUNTIME_REPLACED", "Transfer runtime changed");
        }
        if (!lease || lease.epoch !== epoch || lease.runtimeGeneration !== generation ||
            lease.holder !== "human" || lease.principalId !== actor.subjectId ||
            lease.expiresAtMs <= this.now() || deadlineMs <= this.now()) {
          throw new ContractErrorException("LEASE_STALE", "Transfer requires current human control");
        }
      }
    };
    assertAuthority();
    const previous = this.transfers.get(transferId);
    const active = this.active.get(transferId);
    if ((previous && previous.idempotencyKey !== grant) || (active && active.grant !== grant)) {
      throw new ContractErrorException("NOT_AUTHORIZED", "Transfer does not match the current native selection");
    }
    if (action === "status" || (action === "cancel" && (previous || active))) {
      if (!previous && active) await active.ready;
      const current = this.transfers.get(transferId);
      assertAuthority();
      if (!current) throw new ContractErrorException("INVALID_ARGUMENT", "Unknown native transfer");
      if (action === "status") return current;
      const cancelled = this.transfers.cancel(transferId, "user_cancelled", actor, this.now());
      await this.persist?.();
      return cancelled;
    }
    if (active) return active.execution;
    if (action === "retry" && !previous) throw new ContractErrorException("INVALID_ARGUMENT", "Unknown native transfer");
    const source = new NativeTransferSource(sourceSpaceId, binding.runtimeGeneration, async (method, params, fence) => {
      fence();
      const reply = await commands.apply(binding, actor.subjectId, {
        protocolVersion: PROTOCOL_VERSION, requestId: randomUUID(), spaceId: sourceSpaceId,
        expectedEpoch: sourceLease.epoch, expectedRuntimeGeneration: binding.runtimeGeneration,
        deadlineMs, method, params: { sourceHandle, transferId, destinationSpaceId, ...params }
      }, fence);
      return reply.result;
    }, assertAuthority);
    // The coordinator supports either operand on the bridged endpoint. Only source
    // methods are exposed by this adapter. The ordinary worker still owns destination locks.
    const runtimes = new LocalSourceRemoteDestinationCoordinator(this.worker, {
      spaceId: sourceSpaceId, runtimeGeneration: binding.runtimeGeneration, tabs: source
    });
    const coordinator = new ChromiumTransferCoordinator(this.transfers, this.spaces, this.authorization,
      this.leases, runtimes, this.now, this.persist);
    const prepare = async () => {
      if (previous) return previous;
      const tab = await source.snapshot();
      if (tab?.lifecycleState !== "open") throw new ContractErrorException("REF_STALE", "Native source is closed");
      assertAuthority();
      const record = this.transfers.request({
        transferId, idempotencyKey: grant, sourceSpaceId, destinationSpaceId, sourcePageId: tab.pageId,
        sourceRuntimeGeneration: binding.runtimeGeneration, sourceTabGeneration: tab.tabGeneration,
        sourceDocumentIdentity: tab.documentIdentity, url: tab.url, actor, nowMs: this.now()
      });
      await this.persist?.();
      return record;
    };
    const ready = prepare();
    const execution = ready.then(() => {
      // Separate HTTP streams can deliver Cancel before Start. Reserve the same
      // selection and persist cancellation without performing a destination effect.
      assertAuthority();
      if (action === "cancel") {
        return this.transfers.cancel(transferId, "user_cancelled", actor, this.now());
      }
      return coordinator.execute(transferId, {
        actor, sourceEpoch: sourceLease.epoch, destinationEpoch: destinationLease.epoch,
        destinationRuntimeGeneration: destination.runtimeGeneration, deadlineMs, assertSessionActive: assertAuthority
      });
    }).then(async record => {
      await this.persist?.();
      return record;
    }).finally(() => this.active.delete(transferId));
    this.active.set(transferId, { grant, ready, execution });
    return execution;
  }
}
