export type ViewerState = "connecting" | "streaming" | "reconnecting" | "expired" | "closed";

export type ViewerCapability =
  | "observe"
  | "view"
  | "control"
  | "interact"
  | "clipboard_read"
  | "clipboard_write"
  | "file_upload"
  | "file_download";

export type StreamCodec = "av1" | "h264" | "jpeg" | "vp8" | "vp9";

export interface SurfaceViewport {
  width: number;
  height: number;
  deviceScaleFactor?: number;
}

export interface ViewerGrant {
  viewerId: string;
  subjectId: string;
  spaceId: string;
  pageId: string;
  runtimeGeneration: number;
  streamGeneration: number;
  capabilities: readonly ViewerCapability[];
  expiresAtMs: number;
}

export interface SurfaceDescriptor {
  surfaceId: string;
  spaceId: string;
  pageId: string;
  runtimeGeneration: number;
  streamGeneration: number;
  codec?: StreamCodec;
  viewport?: SurfaceViewport;
  capabilities?: readonly ViewerCapability[];
}

export interface SurfaceEventBase {
  surfaceId: string;
  runtimeGeneration: number;
  streamGeneration: number;
}

export interface SurfaceReadyEvent extends SurfaceEventBase {
  type: "surface_ready";
  descriptor: SurfaceDescriptor;
}

export interface SurfaceFrameEvent extends SurfaceEventBase {
  type: "frame";
  frameId: string;
}

export interface SurfaceStateEvent extends SurfaceEventBase {
  type: "state";
  state: ViewerState;
}

export interface SurfaceGenerationChangedEvent extends SurfaceEventBase {
  type: "generation_changed";
  previousRuntimeGeneration: number;
  previousStreamGeneration: number;
}

export interface RuntimeEndedEvent extends SurfaceEventBase {
  type: "runtime_ended";
  reason?: string;
}

export interface ResyncRequiredEvent extends SurfaceEventBase {
  type: "resync_required";
  reason: string;
  expectedRuntimeGeneration?: number;
  expectedStreamGeneration?: number;
}

export type SurfaceEvent =
  | SurfaceReadyEvent
  | SurfaceFrameEvent
  | SurfaceStateEvent
  | SurfaceGenerationChangedEvent
  | RuntimeEndedEvent
  | ResyncRequiredEvent;

export interface ViewerGrantValidationContext {
  nowMs: number;
  requiredCapability?: ViewerCapability;
  spaceId?: string;
  pageId?: string;
  runtimeGeneration?: number;
  streamGeneration?: number;
}

export type ViewerGrantValidationFailure =
  | "invalid_grant"
  | "grant_expired"
  | "missing_capability"
  | "space_mismatch"
  | "page_mismatch"
  | "runtime_generation_mismatch"
  | "stream_generation_mismatch";

export type ViewerGrantValidationResult =
  | { valid: true }
  | { valid: false; reason: ViewerGrantValidationFailure };

export interface SurfaceValidationContext {
  spaceId?: string;
  pageId?: string;
  runtimeGeneration?: number;
  streamGeneration?: number;
}

export type SurfaceValidationFailure =
  | "invalid_surface"
  | "space_mismatch"
  | "page_mismatch"
  | "runtime_generation_mismatch"
  | "stream_generation_mismatch";

export type SurfaceValidationResult =
  | { valid: true }
  | { valid: false; reason: SurfaceValidationFailure };

function isPositiveGeneration(value: number): boolean {
  return Number.isInteger(value) && value > 0;
}

function normalizeGrantContext(
  contextOrNow: ViewerGrantValidationContext | number,
  requiredCapability?: ViewerCapability
): ViewerGrantValidationContext {
  return typeof contextOrNow === "number"
    ? { nowMs: contextOrNow, requiredCapability }
    : contextOrNow;
}

export function hasViewerCapability(
  grant: ViewerGrant,
  capability: ViewerCapability,
  nowMs: number
): boolean {
  return grant.expiresAtMs > nowMs && grant.capabilities.includes(capability);
}

export function validateViewerGrant(
  grant: ViewerGrant,
  context: ViewerGrantValidationContext
): ViewerGrantValidationResult;
export function validateViewerGrant(
  grant: ViewerGrant,
  nowMs: number,
  requiredCapability?: ViewerCapability
): ViewerGrantValidationResult;
export function validateViewerGrant(
  grant: ViewerGrant,
  contextOrNow: ViewerGrantValidationContext | number,
  requiredCapability?: ViewerCapability
): ViewerGrantValidationResult {
  const context = normalizeGrantContext(contextOrNow, requiredCapability);
  if (
    grant.viewerId.length === 0 ||
    grant.subjectId.length === 0 ||
    grant.spaceId.length === 0 ||
    grant.pageId.length === 0 ||
    !isPositiveGeneration(grant.runtimeGeneration) ||
    !isPositiveGeneration(grant.streamGeneration) ||
    !Number.isFinite(grant.expiresAtMs)
  ) {
    return { valid: false, reason: "invalid_grant" };
  }
  if (grant.expiresAtMs <= context.nowMs) {
    return { valid: false, reason: "grant_expired" };
  }
  if (
    context.requiredCapability !== undefined &&
    !grant.capabilities.includes(context.requiredCapability)
  ) {
    return { valid: false, reason: "missing_capability" };
  }
  if (context.spaceId !== undefined && grant.spaceId !== context.spaceId) {
    return { valid: false, reason: "space_mismatch" };
  }
  if (context.pageId !== undefined && grant.pageId !== context.pageId) {
    return { valid: false, reason: "page_mismatch" };
  }
  if (
    context.runtimeGeneration !== undefined &&
    grant.runtimeGeneration !== context.runtimeGeneration
  ) {
    return { valid: false, reason: "runtime_generation_mismatch" };
  }
  if (
    context.streamGeneration !== undefined &&
    grant.streamGeneration !== context.streamGeneration
  ) {
    return { valid: false, reason: "stream_generation_mismatch" };
  }
  return { valid: true };
}

export function assertViewerGrant(
  grant: ViewerGrant,
  context: ViewerGrantValidationContext
): void;
export function assertViewerGrant(
  grant: ViewerGrant,
  nowMs: number,
  requiredCapability?: ViewerCapability
): void;
export function assertViewerGrant(
  grant: ViewerGrant,
  contextOrNow: ViewerGrantValidationContext | number,
  requiredCapability?: ViewerCapability
): void {
  const result =
    typeof contextOrNow === "number"
      ? validateViewerGrant(grant, contextOrNow, requiredCapability)
      : validateViewerGrant(grant, contextOrNow);
  if (!result.valid) {
    throw new Error(result.reason);
  }
}

export function validateSurfaceDescriptor(
  surface: SurfaceDescriptor,
  context: SurfaceValidationContext = {}
): SurfaceValidationResult {
  if (
    surface.surfaceId.length === 0 ||
    surface.spaceId.length === 0 ||
    surface.pageId.length === 0 ||
    !isPositiveGeneration(surface.runtimeGeneration) ||
    !isPositiveGeneration(surface.streamGeneration)
  ) {
    return { valid: false, reason: "invalid_surface" };
  }
  if (
    surface.codec !== undefined &&
    !["av1", "h264", "jpeg", "vp8", "vp9"].includes(surface.codec)
  ) {
    return { valid: false, reason: "invalid_surface" };
  }
  if (
    surface.viewport !== undefined &&
    (!Number.isInteger(surface.viewport.width) ||
      surface.viewport.width <= 0 ||
      !Number.isInteger(surface.viewport.height) ||
      surface.viewport.height <= 0 ||
      (surface.viewport.deviceScaleFactor !== undefined &&
        (!Number.isFinite(surface.viewport.deviceScaleFactor) ||
          surface.viewport.deviceScaleFactor <= 0)))
  ) {
    return { valid: false, reason: "invalid_surface" };
  }
  if (context.spaceId !== undefined && surface.spaceId !== context.spaceId) {
    return { valid: false, reason: "space_mismatch" };
  }
  if (context.pageId !== undefined && surface.pageId !== context.pageId) {
    return { valid: false, reason: "page_mismatch" };
  }
  if (
    context.runtimeGeneration !== undefined &&
    surface.runtimeGeneration !== context.runtimeGeneration
  ) {
    return { valid: false, reason: "runtime_generation_mismatch" };
  }
  if (
    context.streamGeneration !== undefined &&
    surface.streamGeneration !== context.streamGeneration
  ) {
    return { valid: false, reason: "stream_generation_mismatch" };
  }
  return { valid: true };
}

export function isSurfaceGenerationCurrent(
  surface: SurfaceDescriptor,
  runtimeGeneration: number,
  streamGeneration: number
): boolean {
  return (
    surface.runtimeGeneration === runtimeGeneration &&
    surface.streamGeneration === streamGeneration
  );
}

export function nextStreamGeneration(streamGeneration: number): number {
  if (!isPositiveGeneration(streamGeneration)) {
    throw new RangeError("invalid_stream_generation");
  }
  return streamGeneration + 1;
}

export function advanceSurfaceGeneration(
  surface: SurfaceDescriptor,
  runtimeGeneration = surface.runtimeGeneration
): SurfaceDescriptor {
  if (!isPositiveGeneration(runtimeGeneration)) {
    throw new RangeError("invalid_runtime_generation");
  }
  return {
    ...surface,
    runtimeGeneration,
    streamGeneration: nextStreamGeneration(surface.streamGeneration)
  };
}

export function createRuntimeEndedEvent(
  surface: SurfaceDescriptor,
  reason?: string
): RuntimeEndedEvent {
  return {
    type: "runtime_ended",
    surfaceId: surface.surfaceId,
    runtimeGeneration: surface.runtimeGeneration,
    streamGeneration: surface.streamGeneration,
    ...(reason === undefined ? {} : { reason })
  };
}

export function createResyncRequiredEvent(
  surface: SurfaceDescriptor,
  reason: string,
  expected?: {
    runtimeGeneration?: number;
    streamGeneration?: number;
  }
): ResyncRequiredEvent {
  return {
    type: "resync_required",
    surfaceId: surface.surfaceId,
    runtimeGeneration: surface.runtimeGeneration,
    streamGeneration: surface.streamGeneration,
    reason,
    ...(expected?.runtimeGeneration === undefined
      ? {}
      : { expectedRuntimeGeneration: expected.runtimeGeneration }),
    ...(expected?.streamGeneration === undefined
      ? {}
      : { expectedStreamGeneration: expected.streamGeneration })
  };
}
