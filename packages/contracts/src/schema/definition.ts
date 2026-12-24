export const protocolSchemaV1 = {
  protocolVersion: "v1",
  entities: {
    Space: [
      "id",
      "teamId",
      "ownerId",
      "profileRef",
      "location",
      "runtimeGeneration",
      "lifecycleState"
    ],
    Task: ["id", "spaceId", "createdBy", "state", "pages", "name"],
    Page: [
      "id",
      "spaceId",
      "runtimeGeneration",
      "targetId",
      "documentGeneration",
      "url",
      "title",
      "openedBy",
      "lifecycleState"
    ],
    PageSummary: [
      "pageId",
      "spaceId",
      "runtimeGeneration",
      "documentGeneration",
      "url",
      "title",
      "active",
      "lifecycleState"
    ],
    Lease: ["spaceId", "holder", "principalId", "epoch", "expiresAtMs", "runtimeGeneration"],
    CommandEnvelope: [
      "protocolVersion",
      "requestId",
      "spaceId",
      "taskId",
      "pageId",
      "expectedEpoch",
      "expectedRuntimeGeneration",
      "expectedDocumentGeneration",
      "method",
      "params",
      "deadlineMs"
    ],
    Receipt: ["requestId", "status", "errorCode", "eventCursor", "result", "runtimeGeneration", "refusal", "failure"],
    ViewerGrant: [
      "viewerId",
      "subjectId",
      "spaceId",
      "pageId",
      "runtimeGeneration",
      "streamGeneration",
      "capabilities",
      "expiresAtMs"
    ],
    ControlView: [
      "spaceId",
      "phase",
      "sequence",
      "leaseEpoch",
      "runtimeGeneration",
      "agentPrincipalId",
      "taskId",
      "taskName",
      "action",
      "inFlight",
      "clickWasInFlight",
      "snapshotRequired",
      "pausedTaskIds",
      "updatedAtMs"
    ],
    ControlRefusal: ["reason", "message", "retryable", "nextStep", "currentEpoch"],
    EventRecord: ["cursor", "spaceId", "type", "payload", "runtimeGeneration", "createdAtMs"],
    BrowserEvent: ["cursor", "spaceId", "type", "payload", "runtimeGeneration", "createdAtMs"],
    FileGrantRef: ["grantId", "direction"],
    SurfaceDescriptor: [
      "surfaceId",
      "spaceId",
      "pageId",
      "runtimeGeneration",
      "streamGeneration",
      "codec",
      "viewport",
      "capabilities"
    ],
    TransferRecord: [
      "transferId",
      "idempotencyKey",
      "sourceSpaceId",
      "destinationSpaceId",
      "sourcePageId",
      "sourceTabGeneration",
      "sourceDocumentIdentity",
      "destinationTabId",
      "destinationTabGeneration",
      "destinationUrl",
      "url",
      "sourceRuntimeGeneration",
      "destinationRuntimeGeneration",
      "phase",
      "result",
      "createdAtMs",
      "updatedAtMs",
      "failureReason",
      "cancellationReason"
    ],
    TransferResult: [
      "outcome",
      "retryable",
      "destinationReady",
      "destinationState",
      "sourceCloseRequested",
      "sourceClosed",
      "sourceRetained",
      "sourceState",
      "partial",
      "destinationTabId",
      "reason"
    ]
  },
  enums: {
    spaceLocation: ["local", "cloud"],
    spaceLifecycleState: ["active", "stopped", "failed"],
    taskState: ["active", "finished", "interrupted", "cancelled"],
    pageOpenedBy: ["user", "agent", "unknown"],
    pageLifecycleState: ["open", "closed"],
    controlPhase: ["none", "agent", "takeover_requested", "click_in_flight", "person", "handed_back"],
    controlRefusalReason: ["takeover_pending", "person_in_control", "snapshot_required"],
    receiptStatus: ["accepted", "applied", "failed", "cancelled", "unknown"],
    transferPhase: [
      "requested",
      "destination_allocating",
      "opening",
      "ready",
      "source_close_requested",
      "completed",
      "failed",
      "cancelled"
    ],
    transferOutcome: [
      "pending",
      "completed",
      "partial",
      "failed",
      "cancelled",
      "uncertain"
    ],
    transferSourceState: ["open", "closed", "unknown"],
    transferDestinationState: [
      "not_started",
      "allocating",
      "opening",
      "ready",
      "unknown"
    ],
    viewerState: ["connecting", "streaming", "reconnecting", "expired", "closed"],
    viewerCapability: [
      "observe",
      "view",
      "control",
      "interact",
      "clipboard_read",
      "clipboard_write",
      "file_upload",
      "file_download"
    ],
    streamCodec: ["av1", "h264", "jpeg", "vp8", "vp9"],
    browserEventType: [
      "popup.opened",
      "dialog.opened",
      "dialog.closed",
      "file_chooser.opened",
      "download.started",
      "download.completed",
      "download.failed"
    ],
    dialogKind: ["alert", "confirm", "prompt", "beforeunload"],
    dialogAction: ["accept", "dismiss"],
    fileGrantDirection: ["upload", "download"],
    errorCode: [
      "NOT_AUTHORIZED",
      "LEASE_STALE",
      "RUNTIME_REPLACED",
      "REF_STALE",
      "DEADLINE_EXCEEDED",
      "OUTCOME_UNKNOWN",
      "INVALID_ARGUMENT",
      "RESYNC_REQUIRED"
    ]
  }
} as const;

export type ProtocolSchemaV1 = typeof protocolSchemaV1;

export function serializeProtocolSchema(): string {
  return JSON.stringify(protocolSchemaV1, null, 2) + "\n";
}
