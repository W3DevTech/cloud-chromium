import { InMemoryStore, type TransferRecord } from "./store";

export class TransferService {
  constructor(private readonly store: InMemoryStore) {}

  request(input: {
    transferId: string;
    sourceSpaceId: string;
    destinationSpaceId: string;
    url: string;
  }): TransferRecord {
    const existing = this.store.transfers.get(input.transferId);
    if (existing) {
      return existing;
    }

    const transfer: TransferRecord = {
      transferId: input.transferId,
      sourceSpaceId: input.sourceSpaceId,
      destinationSpaceId: input.destinationSpaceId,
      url: input.url,
      phase: "requested"
    };
    this.store.transfers.set(input.transferId, transfer);
    return transfer;
  }

  advance(transferId: string, nextPhase: TransferRecord["phase"], destinationTabId?: string): TransferRecord {
    const current = this.store.transfers.get(transferId);
    if (!current) {
      throw new Error("transfer_not_found");
    }
    const updated: TransferRecord = {
      ...current,
      phase: nextPhase,
      destinationTabId: destinationTabId ?? current.destinationTabId
    };
    this.store.transfers.set(transferId, updated);
    return updated;
  }
}
