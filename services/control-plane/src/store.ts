import type { Lease, Task, TransferRecord } from "@cloud-chrome/contracts";
import type { RuntimeAllocation } from "./runtimes";

export class InMemoryStore {
  readonly leases = new Map<string, Lease>();
  readonly transfers = new Map<string, TransferRecord>();
  readonly runtimes = new Map<string, RuntimeAllocation>();
  readonly tasks = new Map<string, Task>();
}
