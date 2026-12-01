import {
  ContractErrorException,
  PROTOCOL_VERSION,
  type CommandEnvelope,
  type ContractErrorCode,
  type TransferRecord
} from "@cloud-chrome/contracts";
import type {
  ChromiumTransferTabs,
  TransferEffectFence,
  TransferRuntimeCoordinator
} from "./chromium-transfer";
import { TransferOutcomeUnknownError, type TransferSourceTab } from "./transfers";

export interface HttpRemoteTransferRuntimeOptions {
  endpoint: string | URL;
  bearerToken: string;
  spaceId: string;
  leaseEpoch: number;
  runtimeGeneration: number;
  fetch?: (input: RequestInfo | URL, init?: RequestInit) => Promise<Response>;
  nowMs?: () => number;
  commandTimeoutMs?: number;
}

/**
 * HTTP command adapter for a remote destination Space. Each command is
 * independently checked by that host's session, ACL, lease, and generation
 * boundary. This adapter intentionally cannot close a remote source tab.
 */
export class HttpRemoteTransferTabs implements ChromiumTransferTabs {
  private readonly endpoint: URL;
  private readonly fetcher: (input: RequestInfo | URL, init?: RequestInit) => Promise<Response>;
  private readonly now: () => number;
  private readonly timeoutMs: number;
  private readonly allocated = new Map<string, string>();
  private readonly ready = new Map<string, { pageId: string; url: string; generation: number }>();

  constructor(private readonly options: HttpRemoteTransferRuntimeOptions) {
    this.endpoint = new URL(options.endpoint);
    const loopback = ["127.0.0.1", "localhost", "[::1]"].includes(this.endpoint.hostname);
    if ((this.endpoint.protocol !== "https:" && this.endpoint.protocol !== "http:") ||
        (this.endpoint.protocol === "http:" && !loopback) || this.endpoint.username ||
        this.endpoint.password || this.endpoint.search || this.endpoint.hash) {
      throw new ContractErrorException("INVALID_ARGUMENT",
        "Remote transfer endpoint must use HTTPS outside loopback and cannot contain credentials, query, or fragment");
    }
    if (!options.bearerToken.trim() || !options.spaceId.trim() ||
        !Number.isSafeInteger(options.leaseEpoch) || options.leaseEpoch < 0 ||
        !Number.isSafeInteger(options.runtimeGeneration) || options.runtimeGeneration < 1) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Invalid remote transfer authority");
    }
    this.fetcher = options.fetch ?? fetch;
    this.now = options.nowMs ?? Date.now;
    this.timeoutMs = options.commandTimeoutMs ?? 30_000;
    if (!Number.isSafeInteger(this.timeoutMs) || this.timeoutMs < 1 || this.timeoutMs > 60_000) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Remote command timeout must be at most one minute");
    }
  }

  async allocateTransferTab(
    transferId: string,
    fence: TransferEffectFence,
    transfer?: TransferRecord
  ): Promise<string> {
    const known = this.allocated.get(transferId);
    if (known !== undefined) {
      return known;
    }
    const receipt = await this.command(`transfer-${transferId}-allocate`, "pages.create", undefined,
      { url: "about:blank" }, fence, transfer?.createdAtMs);
    const page = asRecord(asRecord(receipt.result)?.page);
    if (page === null) {
      throw new TransferOutcomeUnknownError("remote_transfer_allocation_identity_unknown");
    }
    const pageId = page.pageId;
    if (typeof pageId !== "string" || pageId.length === 0 || page.spaceId !== this.options.spaceId ||
        page.runtimeGeneration !== this.options.runtimeGeneration) {
      throw new TransferOutcomeUnknownError("remote_transfer_allocation_identity_unknown");
    }
    this.allocated.set(transferId, pageId);
    return pageId;
  }

  async openTransferTab(transfer: TransferRecord, fence: TransferEffectFence): Promise<void> {
    const pageId = transfer.destinationTabId;
    if (pageId === undefined || this.allocated.get(transfer.transferId) !== pageId) {
      throw new ContractErrorException("REF_STALE", "Remote transfer destination identity is stale");
    }
    if (!this.ready.has(transfer.transferId)) {
      const receipt = await this.command(`transfer-${transfer.transferId}-open`, "page.goto", pageId,
        { url: transfer.url }, fence, transfer.createdAtMs);
      const page = asRecord(receipt.result);
      if (page?.pageId !== pageId || page.spaceId !== this.options.spaceId ||
          page.runtimeGeneration !== this.options.runtimeGeneration ||
          typeof page.url !== "string" || !/^https?:\/\//i.test(page.url) ||
          typeof page.transferGeneration !== "number" || !Number.isSafeInteger(page.transferGeneration)) {
        throw new TransferOutcomeUnknownError("remote_transfer_ready_snapshot_unknown");
      }
      this.ready.set(transfer.transferId, {
        pageId, url: page.url, generation: page.transferGeneration
      });
      await this.verifyTransferReady(transfer, fence);
    }
  }

  async transferDestinationReadiness(
    transfer: TransferRecord,
    fence: TransferEffectFence
  ): Promise<{ destinationTabGeneration: number; destinationUrl: string }> {
    fence();
    const ready = this.ready.get(transfer.transferId);
    if (ready === undefined) {
      throw new TransferOutcomeUnknownError("remote_transfer_ready_snapshot_unknown");
    }
    return { destinationTabGeneration: ready.generation, destinationUrl: ready.url };
  }

  async verifyTransferReady(transfer: TransferRecord, fence: TransferEffectFence): Promise<void> {
    const pageId = transfer.destinationTabId;
    if (pageId === undefined) {
      throw new ContractErrorException("REF_STALE", "Remote transfer destination identity is stale");
    }
    // A unique read prevents a cached success receipt from standing in for a
    // fresh server-side session, lease, runtime, and tab-readiness check.
    const receipt = await this.command(
      `transfer-${transfer.transferId}-verify-${crypto.randomUUID()}`,
      "pages.list", undefined, {}, fence);
    const result = asRecord(receipt.result);
    const pages = Array.isArray(result?.pages) ? result.pages : undefined;
    const page = pages?.map(asRecord).find((candidate) => candidate?.pageId === pageId);
    if (page === undefined || page === null || page.spaceId !== this.options.spaceId ||
        page.runtimeGeneration !== this.options.runtimeGeneration || page.lifecycleState !== "open" ||
        typeof page.url !== "string" || !/^https?:\/\//i.test(page.url) ||
        typeof page.transferGeneration !== "number" || !Number.isSafeInteger(page.transferGeneration)) {
      this.ready.delete(transfer.transferId);
      throw new ContractErrorException("REF_STALE", "Remote destination is no longer ready");
    }
    const previous = this.ready.get(transfer.transferId);
    const expectedUrl = transfer.destinationUrl ?? previous?.url;
    const expectedGeneration = transfer.destinationTabGeneration ?? previous?.generation;
    if (previous !== undefined &&
        (previous.pageId !== pageId || previous.url !== page.url ||
          previous.generation !== page.transferGeneration)) {
      this.ready.delete(transfer.transferId);
      throw new ContractErrorException("REF_STALE", "Remote destination changed after readiness");
    }
    if ((expectedUrl !== undefined && expectedUrl !== page.url) ||
        (expectedGeneration !== undefined && expectedGeneration !== page.transferGeneration)) {
      this.ready.delete(transfer.transferId);
      throw new ContractErrorException("REF_STALE", "Remote destination changed after readiness");
    }
    if (expectedUrl === undefined || expectedGeneration === undefined) {
      throw new TransferOutcomeUnknownError("remote_transfer_ready_baseline_unknown");
    }
    this.ready.set(transfer.transferId, {
      pageId,
      url: page.url,
      generation: page.transferGeneration
    });
  }

  async transferSourceTab(transfer: Pick<TransferRecord,
    "sourceSpaceId" | "sourceRuntimeGeneration" | "sourcePageId">): Promise<TransferSourceTab | undefined> {
    if (transfer.sourceSpaceId !== this.options.spaceId ||
        transfer.sourceRuntimeGeneration !== this.options.runtimeGeneration) {
      return undefined;
    }
    const receipt = await this.command(
      `transfer-source-snapshot-${crypto.randomUUID()}`, "pages.list", undefined, {}, () => undefined);
    const result = asRecord(receipt.result);
    const pages = Array.isArray(result?.pages) ? result.pages : undefined;
    const page = pages?.map(asRecord).find((candidate) => candidate?.pageId === transfer.sourcePageId);
    if (page === undefined || page === null) {
      return undefined;
    }
    return {
      spaceId: this.options.spaceId,
      pageId: String(page.pageId),
      runtimeGeneration: this.options.runtimeGeneration,
      tabGeneration: Number(page.transferGeneration ?? page.documentGeneration ?? 0),
      lifecycleState: page.lifecycleState === "open" ? "open" : "closed"
    };
  }

  async closeTransferSource(): Promise<void> {
    throw new ContractErrorException(
      "INVALID_ARGUMENT", "This remote adapter supports destination tabs only"
    );
  }

  private async command(
    requestId: string,
    method: string,
    pageId: string | undefined,
    params: unknown,
    fence: TransferEffectFence,
    transferCreatedAtMs?: number
  ): Promise<{ result?: unknown }> {
    const deadlineMs = transferCreatedAtMs === undefined
      ? this.now() + this.timeoutMs
      : transferCreatedAtMs + 60_000;
    if (deadlineMs <= this.now()) {
      throw new ContractErrorException("DEADLINE_EXCEEDED", "Remote transfer command deadline expired");
    }
    const command: CommandEnvelope = {
      protocolVersion: PROTOCOL_VERSION,
      requestId,
      spaceId: this.options.spaceId,
      ...(pageId === undefined ? {} : { pageId }),
      expectedEpoch: this.options.leaseEpoch,
      expectedRuntimeGeneration: this.options.runtimeGeneration,
      method,
      params,
      deadlineMs
    };
    fence();
    let response: Response;
    try {
      response = await this.fetcher(this.endpoint, {
        method: "POST",
        headers: {
          authorization: `Bearer ${this.options.bearerToken}`,
          "content-type": "application/json"
        },
        redirect: "error",
        body: JSON.stringify(command),
        signal: AbortSignal.timeout(this.timeoutMs)
      });
    } catch {
      throw new TransferOutcomeUnknownError("remote_transfer_command_reply_unknown");
    }
    const body = await response.json().catch(() => undefined) as unknown;
    const value = asRecord(body);
    if (!response.ok) {
      const code = errorCode(value?.errorCode);
      if (code !== undefined) {
        throw new ContractErrorException(code, "Remote transfer command was rejected");
      }
      throw new TransferOutcomeUnknownError("remote_transfer_command_reply_unknown");
    }
    if (value?.requestId !== requestId) {
      throw new TransferOutcomeUnknownError("remote_transfer_command_receipt_mismatch");
    }
    if (value.status !== "applied") {
      const code = errorCode(value.errorCode);
      if (code !== undefined && value.status !== "unknown" && value.status !== "accepted") {
        throw new ContractErrorException(code, "Remote transfer command was rejected");
      }
      throw new TransferOutcomeUnknownError("remote_transfer_command_outcome_unknown");
    }
    return { ...(value.result === undefined ? {} : { result: value.result }) };
  }
}

/** Routes one explicitly configured remote destination through HTTP. */
export class LocalSourceRemoteDestinationCoordinator implements TransferRuntimeCoordinator {
  constructor(
    private readonly local: TransferRuntimeCoordinator,
    private readonly destination: {
      spaceId: string;
      runtimeGeneration: number;
      tabs: ChromiumTransferTabs;
    }
  ) {}

  runtimeGenerationFor(spaceId: string): number | undefined {
    return spaceId === this.destination.spaceId
      ? this.destination.runtimeGeneration
      : this.local.runtimeGenerationFor(spaceId);
  }

  withTransferRuntime<T>(
    spaceId: string,
    generation: number,
    operation: (tabs: ChromiumTransferTabs) => Promise<T>
  ): Promise<T> {
    if (spaceId !== this.destination.spaceId) {
      return this.local.withTransferRuntime(spaceId, generation, operation);
    }
    if (generation !== this.destination.runtimeGeneration) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Remote destination runtime changed");
    }
    return operation(this.destination.tabs);
  }

  withTransferRuntimes<T>(
    source: { spaceId: string; generation: number },
    destination: { spaceId: string; generation: number },
    operation: (source: ChromiumTransferTabs, destination: ChromiumTransferTabs) => Promise<T>
  ): Promise<T> {
    const sourceIsRemote = source.spaceId === this.destination.spaceId;
    const destinationIsRemote = destination.spaceId === this.destination.spaceId;
    if (sourceIsRemote === destinationIsRemote) {
      throw new ContractErrorException("INVALID_ARGUMENT", "One side must be the configured remote destination");
    }
    const remote = sourceIsRemote ? source : destination;
    if (remote.generation !== this.destination.runtimeGeneration) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Remote destination runtime changed");
    }
    const local = sourceIsRemote ? destination : source;
    return this.local.withTransferRuntime(local.spaceId, local.generation, (localTabs) =>
      sourceIsRemote
        ? operation(this.destination.tabs, localTabs)
        : operation(localTabs, this.destination.tabs));
  }
}

function asRecord(value: unknown): Record<string, unknown> | null {
  return typeof value === "object" && value !== null && !Array.isArray(value)
    ? value as Record<string, unknown>
    : null;
}

function errorCode(value: unknown): ContractErrorCode | undefined {
  const known: readonly ContractErrorCode[] = [
    "INVALID_ARGUMENT", "NOT_AUTHORIZED", "LEASE_STALE", "RUNTIME_REPLACED", "REF_STALE",
    "DEADLINE_EXCEEDED", "OUTCOME_UNKNOWN", "RESYNC_REQUIRED"
  ];
  return typeof value === "string" && known.includes(value as ContractErrorCode)
    ? value as ContractErrorCode
    : undefined;
}
