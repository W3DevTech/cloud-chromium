import {
  ContractErrorException,
  PROTOCOL_VERSION,
  type TransferRecord
} from "@cloud-chrome/contracts";
import type { AuthorizationActor, SpaceAuthorizationService } from "./authorization";
import type { LeaseService } from "./leases";
import type { SpaceRegistry } from "./spaces";
import {
  TransferService,
  TransferOutcomeUnknownError,
  type TransferRequestInput,
  type TransferSourceTab
} from "./transfers";

/** Called again immediately before each browser effect, including after awaits. */
export type TransferEffectFence = () => void;

export interface ChromiumTransferTabs {
  allocateTransferTab(
    transferId: string,
    fence: TransferEffectFence,
    transfer?: TransferRecord
  ): Promise<string>;
  openTransferTab(transfer: TransferRecord, fence: TransferEffectFence): Promise<void>;
  /** Rechecks destination readiness and authority immediately before source close. */
  verifyTransferReady?(transfer: TransferRecord, fence: TransferEffectFence): Promise<void>;
  transferDestinationReadiness?(transfer: TransferRecord, fence: TransferEffectFence): Promise<{
    destinationTabGeneration: number;
    destinationUrl: string;
  }>;
  transferSourceTab(transfer: Pick<TransferRecord,
    "sourceSpaceId" | "sourceRuntimeGeneration" | "sourcePageId">): Promise<TransferSourceTab | undefined>;
  closeTransferSource(transfer: TransferRecord, fence: TransferEffectFence): Promise<void>;
}

export interface TransferRuntimeCoordinator {
  runtimeGenerationFor(spaceId: string): number | undefined;
  withTransferRuntime<T>(
    spaceId: string,
    generation: number,
    operation: (tabs: ChromiumTransferTabs) => Promise<T>
  ): Promise<T>;
  withTransferRuntimes<T>(
    source: { spaceId: string; generation: number },
    destination: { spaceId: string; generation: number },
    operation: (source: ChromiumTransferTabs, destination: ChromiumTransferTabs) => Promise<T>
  ): Promise<T>;
}

export interface ChromiumTransferAuthority {
  actor: AuthorizationActor;
  assertSessionActive?: () => void;
  sourceEpoch: number;
  destinationEpoch: number;
  destinationRuntimeGeneration: number;
  deadlineMs: number;
}

type ChromiumTransferRequest = Required<Pick<TransferRequestInput,
  "transferId" | "sourceSpaceId" | "destinationSpaceId" | "sourcePageId" |
  "sourceRuntimeGeneration" | "sourceTabGeneration" | "url">> &
  Pick<TransferRequestInput, "sourceDocumentIdentity">;

/** Local, process-lived URL moves between already-running isolated Spaces. */
export class ChromiumTransferCoordinator {
  private readonly pending = new Map<string, Promise<TransferRecord>>();

  constructor(
    private readonly transfers: TransferService,
    private readonly spaces: SpaceRegistry,
    private readonly authorization: SpaceAuthorizationService,
    private readonly leases: LeaseService,
    private readonly runtimes: TransferRuntimeCoordinator,
    private readonly nowMs: () => number = Date.now,
    private readonly checkpoint?: () => Promise<void>
  ) {}

  async requestAndExecute(
    request: ChromiumTransferRequest,
    authority: ChromiumTransferAuthority
  ): Promise<TransferRecord> {
    this.assertAuthority(request, authority);
    const existing = this.transfers.get(request.transferId);
    let sourceDocumentIdentity = existing?.sourceDocumentIdentity;
    if (existing !== undefined && request.sourceDocumentIdentity !== undefined &&
        request.sourceDocumentIdentity !== existing.sourceDocumentIdentity) {
      throw new ContractErrorException("REF_STALE", "Transfer source document changed");
    }
    if (existing === undefined) {
      const snapshot = await this.runtimes.withTransferRuntime(
        request.sourceSpaceId,
        request.sourceRuntimeGeneration,
        (tabs) => tabs.transferSourceTab(request)
      );
      if (snapshot === undefined || snapshot.tabGeneration !== request.sourceTabGeneration) {
        throw new ContractErrorException("REF_STALE", "Transfer source changed before request");
      }
      if (request.sourceDocumentIdentity !== undefined &&
          snapshot.documentIdentity !== request.sourceDocumentIdentity) {
        throw new ContractErrorException("REF_STALE", "Transfer source document changed before request");
      }
      sourceDocumentIdentity = snapshot.documentIdentity;
    }
    this.assertAuthority(request, authority);
    const transfer = this.transfers.request({
      ...request,
      actor: authority.actor,
      nowMs: this.nowMs(),
      ...(sourceDocumentIdentity === undefined
        ? {}
        : { sourceDocumentIdentity })
    });
    const result = await this.execute(transfer.transferId, authority);
    await this.checkpoint?.();
    return result;
  }

  async cancel(
    request: ChromiumTransferRequest, authority: ChromiumTransferAuthority
  ): Promise<TransferRecord | undefined> {
    const current = this.read(request.transferId, authority.actor);
    if (current === undefined) return undefined;
    this.assertAuthority(current, authority);
    if (current.destinationRuntimeGeneration !== undefined &&
        current.destinationRuntimeGeneration !== authority.destinationRuntimeGeneration) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Transfer destination was replaced");
    }
    // Reuse the normal idempotency checks before mutating this exact transfer.
    this.transfers.request({
      ...request, actor: authority.actor,
      sourceDocumentIdentity: request.sourceDocumentIdentity ?? current.sourceDocumentIdentity
    });
    const result = this.transfers.cancel(current.transferId, "user_cancelled", authority.actor, this.nowMs());
    await this.checkpoint?.();
    return result;
  }

  read(transferId: string, actor: AuthorizationActor): TransferRecord | undefined {
    const transfer = this.transfers.get(transferId);
    if (transfer === undefined) {
      return undefined;
    }
    for (const spaceId of [transfer.sourceSpaceId, transfer.destinationSpaceId]) {
      this.authorization.assertAuthorized({ spaceId, ...actor, capability: "control" });
    }
    return transfer;
  }

  sourceSpaceFor(transferId: string): string | undefined {
    return this.transfers.get(transferId)?.sourceSpaceId;
  }

  execute(transferId: string, authority: ChromiumTransferAuthority): Promise<TransferRecord> {
    const transfer = this.transfers.get(transferId);
    if (transfer === undefined) {
      return Promise.reject(new Error("transfer_not_found"));
    }
    if (transfer.phase === "cancelled") {
      this.assertAuthority(transfer, authority);
      return Promise.resolve(transfer);
    }
    const fence = (): void => {
      if (this.transfers.get(transferId)?.phase === "cancelled") {
        throw new ContractErrorException("INVALID_ARGUMENT", "Transfer was cancelled");
      }
      this.assertAuthority(transfer, authority);
      if (transfer.destinationRuntimeGeneration !== undefined &&
        transfer.destinationRuntimeGeneration !== authority.destinationRuntimeGeneration) {
        throw new ContractErrorException("RUNTIME_REPLACED", "Transfer destination was replaced");
      }
    };
    // Even a duplicate caller must be authorized before observing in-flight work.
    fence();
    const existing = this.pending.get(transferId);
    if (existing !== undefined) {
      return existing;
    }
    const destination = <T>(operation: (tabs: ChromiumTransferTabs) => Promise<T>): Promise<T> => {
      fence();
      return this.runtimes.withTransferRuntime(transfer.destinationSpaceId,
        authority.destinationRuntimeGeneration, async (tabs) => {
          fence();
          return operation(tabs);
        });
    };
    const source = <T>(operation: (tabs: ChromiumTransferTabs) => Promise<T>): Promise<T> => {
      fence();
      return this.runtimes.withTransferRuntime(transfer.sourceSpaceId,
        transfer.sourceRuntimeGeneration, async (tabs) => {
          fence();
          return operation(tabs);
        });
    };
    const allocate = async (): Promise<{
      destinationRuntimeGeneration: number;
      destinationTabId: string;
    }> => {
      await this.checkpointBeforeEffect();
      return {
        destinationRuntimeGeneration: authority.destinationRuntimeGeneration,
        destinationTabId: await destination((tabs) => tabs.allocateTransferTab(transferId, fence, transfer))
      };
    };
    const operation = this.transfers.executeAsync(transferId, {
      allocateDestination: allocate,
      reconcileDestination: allocate,
      openDestination: async ({ transfer: current }) => {
        await this.checkpointBeforeEffect();
        await destination((tabs) => tabs.openTransferTab(current, fence));
        fence();
        const readiness = await destination(async (tabs) =>
          tabs.transferDestinationReadiness === undefined
            ? undefined
            : tabs.transferDestinationReadiness(current, fence));
        fence();
        return {
          destinationTabId: current.destinationTabId!,
          destinationRuntimeGeneration: authority.destinationRuntimeGeneration,
          ...(readiness ?? {})
        };
      },
      sourceTab: ({ transfer: current }) => source((tabs) => tabs.transferSourceTab(current)),
      closeSource: async ({ transfer: current }) => {
        await this.checkpointBeforeEffect();
        // Serialize final readiness and close against mediated actions in both Spaces.
        await this.runtimes.withTransferRuntimes(
          { spaceId: transfer.sourceSpaceId, generation: transfer.sourceRuntimeGeneration },
          { spaceId: transfer.destinationSpaceId, generation: authority.destinationRuntimeGeneration },
          async (sourceTabs, destinationTabs) => {
            fence();
            await destinationTabs.openTransferTab(current, fence);
            fence();
            await destinationTabs.verifyTransferReady?.(current, fence);
            fence();
            await sourceTabs.closeTransferSource(current, fence);
          }
        );
      }
    }, authority.actor, this.nowMs());
    this.pending.set(transferId, operation);
    return operation.finally(() => {
      if (this.pending.get(transferId) === operation) {
        this.pending.delete(transferId);
      }
    });
  }

  private async checkpointBeforeEffect(): Promise<void> {
    try {
      await this.checkpoint?.();
    } catch {
      throw new TransferOutcomeUnknownError("transfer_checkpoint_unavailable");
    }
  }

  private assertAuthority(
    transfer: Pick<TransferRecord, "transferId" | "sourceSpaceId" | "destinationSpaceId" |
      "sourceRuntimeGeneration" | "url">,
    authority: ChromiumTransferAuthority
  ): void {
    authority.assertSessionActive?.();
    let url: URL;
    try {
      url = new URL(transfer.url);
    } catch {
      throw new ContractErrorException("INVALID_ARGUMENT", "Transfer URL is invalid");
    }
    if (!["http:", "https:"].includes(url.protocol) || url.username || url.password) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Transfer requires an HTTP URL without embedded credentials");
    }
    if (!Number.isSafeInteger(authority.deadlineMs) || this.nowMs() >= authority.deadlineMs) {
      throw new ContractErrorException("DEADLINE_EXCEEDED", "Transfer deadline expired");
    }
    for (const [spaceId, generation, epoch] of [
      [transfer.sourceSpaceId, transfer.sourceRuntimeGeneration, authority.sourceEpoch],
      [transfer.destinationSpaceId, authority.destinationRuntimeGeneration, authority.destinationEpoch]
    ] as const) {
      this.authorization.assertAuthorized({ spaceId, ...authority.actor, capability: "control" });
      const space = this.spaces.require(spaceId);
      if (space.deletionState !== "active" || space.lifecycleState !== "active" ||
        space.runtimeGeneration !== generation ||
        this.runtimes.runtimeGenerationFor(spaceId) !== generation) {
        throw new ContractErrorException("RUNTIME_REPLACED", "Transfer runtime is unavailable");
      }
      const receipt = this.leases.evaluateAuthorized({
        protocolVersion: PROTOCOL_VERSION,
        requestId: transfer.transferId,
        spaceId,
        expectedEpoch: epoch,
        expectedRuntimeGeneration: generation,
        deadlineMs: authority.deadlineMs,
        method: "transfer.url",
        params: {}
      }, authority.actor, this.nowMs());
      if (receipt.status !== "applied") {
        throw new ContractErrorException(receipt.errorCode ?? "NOT_AUTHORIZED", "Transfer authority is stale");
      }
    }
  }
}
