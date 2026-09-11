import type { Lease } from "@cloud-chrome/contracts";

export interface TransferRecord {
  transferId: string;
  sourceSpaceId: string;
  destinationSpaceId: string;
  url: string;
  phase:
    | "requested"
    | "destination_allocating"
    | "opening"
    | "ready"
    | "source_close_requested"
    | "completed"
    | "failed"
    | "cancelled";
  destinationTabId?: string;
}

export class InMemoryStore {
  readonly leases = new Map<string, Lease>();
  readonly transfers = new Map<string, TransferRecord>();
}
