import { describe, expect, test } from "bun:test";
import {
  advanceSurfaceGeneration,
  createResyncRequiredEvent,
  createRuntimeEndedEvent,
  hasViewerCapability,
  isSurfaceGenerationCurrent,
  validateSurfaceDescriptor,
  validateViewerGrant
} from "../src/stream";
import type { SurfaceDescriptor, SurfaceEvent, ViewerGrant } from "../src/stream";

const grant: ViewerGrant = {
  viewerId: "viewer-1",
  subjectId: "user-1",
  spaceId: "space-1",
  pageId: "page-1",
  runtimeGeneration: 4,
  streamGeneration: 2,
  capabilities: ["view", "control"],
  expiresAtMs: 2_000
};

const surface: SurfaceDescriptor = {
  surfaceId: "surface-1",
  spaceId: "space-1",
  pageId: "page-1",
  runtimeGeneration: 4,
  streamGeneration: 2
};

describe("stream contract", () => {
  test("validates capability, scope, and expiry", () => {
    expect(hasViewerCapability(grant, "control", 1_999)).toBe(true);
    expect(hasViewerCapability(grant, "control", 2_000)).toBe(false);

    expect(
      validateViewerGrant(grant, {
        nowMs: 1_000,
        requiredCapability: "control",
        spaceId: "space-1",
        pageId: "page-1",
        runtimeGeneration: 4,
        streamGeneration: 2
      })
    ).toEqual({ valid: true });
    expect(validateViewerGrant(grant, 1_000, "clipboard_read")).toEqual({
      valid: false,
      reason: "missing_capability"
    });
    expect(validateViewerGrant(grant, 2_000)).toEqual({
      valid: false,
      reason: "grant_expired"
    });
  });

  test("advances stream generations and rejects stale surfaces", () => {
    expect(validateSurfaceDescriptor(surface, { streamGeneration: 2 })).toEqual({
      valid: true
    });
    expect(isSurfaceGenerationCurrent(surface, 4, 2)).toBe(true);
    expect(isSurfaceGenerationCurrent(surface, 4, 3)).toBe(false);

    const next = advanceSurfaceGeneration(surface, 5);
    expect(next).toMatchObject({ runtimeGeneration: 5, streamGeneration: 3 });
    expect(
      validateSurfaceDescriptor(surface, {
        runtimeGeneration: next.runtimeGeneration,
        streamGeneration: next.streamGeneration
      })
    ).toEqual({ valid: false, reason: "runtime_generation_mismatch" });
    expect(
      validateSurfaceDescriptor({
        ...surface,
        codec: "jpeg",
        viewport: { width: 1280, height: 800, deviceScaleFactor: 1 },
        capabilities: ["observe", "control"]
      })
    ).toEqual({ valid: true });
    expect(
      validateSurfaceDescriptor({
        ...surface,
        viewport: { width: 0, height: 800 }
      })
    ).toEqual({ valid: false, reason: "invalid_surface" });
  });

  test("models runtime end and resync as generation-aware events", () => {
    const runtimeEnded: SurfaceEvent = createRuntimeEndedEvent(surface, "worker_stopped");
    const resyncRequired: SurfaceEvent = createResyncRequiredEvent(surface, "stream_replaced", {
      runtimeGeneration: 5,
      streamGeneration: 1
    });

    expect(runtimeEnded.type).toBe("runtime_ended");
    expect(runtimeEnded.streamGeneration).toBe(2);
    expect(resyncRequired.type).toBe("resync_required");
    if (resyncRequired.type === "resync_required") {
      expect(resyncRequired.expectedRuntimeGeneration).toBe(5);
    }
  });
});
