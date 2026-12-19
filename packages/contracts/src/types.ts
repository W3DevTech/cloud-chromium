import type { ContractErrorCode } from "./error";

export const PROTOCOL_VERSION = "v1" as const;
export type ProtocolVersion = typeof PROTOCOL_VERSION;

export type SpaceLocation = "local" | "cloud";
export type SpaceLifecycleState = "active" | "stopped" | "failed";

export interface Space {
  id: string;
  teamId: string;
  ownerId: string;
  profileRef: string;
  location: SpaceLocation;
  runtimeGeneration: number;
  lifecycleState: SpaceLifecycleState;
}

export type TaskState = "active" | "finished" | "interrupted" | "cancelled";

export interface TaskPageBinding {
  label: string;
  pageId: string;
  adopted: boolean;
  keepOnFinish: boolean;
}

export interface Task {
  id: string;
  spaceId: string;
  createdBy: string;
  state: TaskState;
  pages: Record<string, TaskPageBinding>;
  /** Short name shown in the control bar while an agent works on the Task. Optional and additive. */
  name?: string;
}

export type PageOpenedBy = "user" | "agent" | "unknown";
export type PageLifecycleState = "open" | "closed";

export interface Page {
  id: string;
  spaceId: string;
  runtimeGeneration: number;
  targetId: string;
  documentGeneration: number;
  url: string;
  title: string;
  openedBy: PageOpenedBy;
  lifecycleState: PageLifecycleState;
}

/** Public tab metadata; `pageId` is scoped to the Space runtime generation. */
export interface PageSummary {
  pageId: string;
  spaceId: string;
  runtimeGeneration: number;
  documentGeneration: number;
  /** URL-move fence that also advances on same-document navigation. */
  transferGeneration?: number;
  url: string;
  title: string;
  active: boolean;
  lifecycleState: PageLifecycleState;
}

export interface Lease {
  spaceId: string;
  holder: "human" | "agent" | "unowned";
  principalId: string;
  epoch: number;
  expiresAtMs: number;
  runtimeGeneration: number;
}

export interface CommandEnvelope<TParams = unknown> {
  protocolVersion: ProtocolVersion;
  requestId: string;
  spaceId: string;
  taskId?: string;
  pageId?: string;
  expectedEpoch: number;
  expectedRuntimeGeneration: number;
  expectedDocumentGeneration?: number;
  method: string;
  params: TParams;
  /** Absolute Unix epoch milliseconds by which the command must finish. */
  deadlineMs: number;
}

export type { ContractErrorCode };
export type { Receipt, ReceiptStatus } from "./receipt";
