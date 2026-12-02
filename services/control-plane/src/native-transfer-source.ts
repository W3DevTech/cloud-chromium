import { ContractErrorException, type TransferRecord } from "@cloud-chrome/contracts";
import type { ChromiumTransferTabs, TransferEffectFence } from "./chromium-transfer";
import { TransferOutcomeUnknownError, type TransferSourceTab } from "./transfers";

export interface NativeTabSnapshot {
  lifecycleState: "open" | "closed";
  pageId: string;
  tabGeneration: number;
  documentIdentity: string;
  url: string;
}

export type NativeTransferCommand = (
  method: "transfer.sourceSnapshot" | "transfer.closeIfUnchanged",
  params: Record<string, unknown>, assertAuthority: TransferEffectFence
) => Promise<unknown>;

/** A browser-issued transfer handle can read or close only its original document. */
export class NativeTransferSource implements ChromiumTransferTabs {
  constructor(
    private readonly spaceId: string,
    private readonly generation: number,
    private readonly send: NativeTransferCommand,
    private readonly assertAuthority: TransferEffectFence
  ) {}

  async snapshot(): Promise<NativeTabSnapshot | undefined> {
    this.assertAuthority();
    const result = await this.send("transfer.sourceSnapshot", {}, this.assertAuthority);
    this.assertAuthority();
    if (!result || typeof result !== "object") throw new TransferOutcomeUnknownError();
    const row = result as Record<string, unknown>;
    if (row.lifecycleState === "closed" && row.pageId === undefined) return undefined;
    if ((row.lifecycleState !== "open" && row.lifecycleState !== "closed") ||
        typeof row.pageId !== "string" || !row.pageId || row.pageId.length > 256 ||
        typeof row.tabGeneration !== "number" || !Number.isSafeInteger(row.tabGeneration) || row.tabGeneration < 0 ||
        typeof row.documentIdentity !== "string" || !row.documentIdentity || row.documentIdentity.length > 256 ||
        typeof row.url !== "string" || row.url.length > 4096 || !URL.canParse(row.url)) {
      throw new TransferOutcomeUnknownError("invalid_native_transfer_snapshot");
    }
    const url = new URL(row.url);
    if (!["http:", "https:"].includes(url.protocol) || url.username || url.password) {
      throw new ContractErrorException("INVALID_ARGUMENT", "Choose an HTTP or HTTPS website tab");
    }
    return { lifecycleState: row.lifecycleState, pageId: row.pageId, tabGeneration: row.tabGeneration, documentIdentity: row.documentIdentity, url: row.url };
  }

  async transferSourceTab(transfer: Pick<TransferRecord, "sourceSpaceId" | "sourceRuntimeGeneration" | "sourcePageId"> &
    Partial<Pick<TransferRecord, "url">>):
    Promise<TransferSourceTab | undefined> {
    this.assertBinding(transfer);
    const snapshot = await this.snapshot();
    if (!snapshot) return undefined;
    if (snapshot.pageId !== transfer.sourcePageId || (transfer.url !== undefined && snapshot.url !== transfer.url)) {
      throw new ContractErrorException("REF_STALE", "Native transfer tab changed");
    }
    return { spaceId: this.spaceId, pageId: snapshot.pageId, runtimeGeneration: this.generation,
      tabGeneration: snapshot.tabGeneration, documentIdentity: snapshot.documentIdentity, lifecycleState: snapshot.lifecycleState };
  }

  async closeTransferSource(transfer: TransferRecord, fence: TransferEffectFence): Promise<void> {
    this.assertBinding(transfer);
    if (!transfer.sourcePageId || !transfer.sourceDocumentIdentity) {
      throw new ContractErrorException("REF_STALE", "Missing native source document identity");
    }
    const check = () => { this.assertAuthority(); fence(); };
    check();
    const result = await this.send("transfer.closeIfUnchanged", {
      pageId: transfer.sourcePageId, tabGeneration: transfer.sourceTabGeneration,
      documentIdentity: transfer.sourceDocumentIdentity, url: transfer.url
    }, check);
    if (!result || typeof result !== "object" || !("closed" in result) || result.closed !== true) {
      throw new TransferOutcomeUnknownError("native_transfer_close_unconfirmed");
    }
  }

  async allocateTransferTab(): Promise<string> {
    throw new ContractErrorException("INVALID_ARGUMENT", "A native transfer source cannot allocate a destination");
  }

  async openTransferTab(): Promise<void> {
    throw new ContractErrorException("INVALID_ARGUMENT", "A native transfer source cannot open a destination");
  }

  private assertBinding(transfer: Pick<TransferRecord, "sourceSpaceId" | "sourceRuntimeGeneration">): void {
    if (transfer.sourceSpaceId !== this.spaceId || transfer.sourceRuntimeGeneration !== this.generation) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Native transfer source binding changed");
    }
  }
}
