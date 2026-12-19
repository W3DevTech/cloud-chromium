import type { ControlView, Lease, Task, TransferRecord } from "@cloud-chrome/contracts";
import type { RuntimeAllocation } from "./runtimes";

export class InMemoryStore {
  readonly leases = new Map<string, Lease>();
  readonly transfers = new Map<string, TransferRecord>();
  readonly runtimes = new Map<string, RuntimeAllocation>();
  readonly tasks = new Map<string, Task>();
  /** Agent control views per Space (what a person sees while an agent works). */
  readonly controlViews = new Map<string, ControlView>();
}
