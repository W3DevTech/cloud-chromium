export type SpaceLocation = "local" | "cloud";

export interface Space {
  id: string;
  teamId: string;
  ownerId: string;
  profileRef: string;
  location: SpaceLocation;
  runtimeGeneration: number;
  lifecycleState: "active" | "stopped" | "failed";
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
  protocolVersion: "v1";
  requestId: string;
  spaceId: string;
  expectedEpoch: number;
  expectedRuntimeGeneration: number;
  method: string;
  params: TParams;
  deadlineMs: number;
}

export type ReceiptStatus = "accepted" | "applied" | "failed" | "cancelled" | "unknown";

export interface Receipt {
  requestId: string;
  status: ReceiptStatus;
  errorCode?: ContractErrorCode;
  eventCursor?: number;
  runtimeGeneration: number;
}

export type ContractErrorCode =
  | "NOT_AUTHORIZED"
  | "LEASE_STALE"
  | "RUNTIME_REPLACED"
  | "REF_STALE"
  | "DEADLINE_EXCEEDED"
  | "OUTCOME_UNKNOWN";
