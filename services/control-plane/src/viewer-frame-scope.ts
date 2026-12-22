export const DOCUMENT_JPEG_PROTOCOL = "document-jpeg-v1";

const HEADER_BYTES = 12;
const MAX_PACKET_BYTES = 16 * 1024 * 1024;
/** 15 frames a second while active, then 4, then 1 once the page stays still. */
const ACTIVE_INTERVAL_MS = 1_000 / 15;
const IDLE_INTERVAL_MS = 250;
const STILL_INTERVAL_MS = 1_000;
const ACTIVE_FOR_MS = 2_000;
const STILL_AFTER_MS = 10_000;
/** How long nothing may change before the full-scale frame is taken. */
const SHARP_AFTER_MS = 200;

export function documentJpegSize(jpeg: Uint8Array): { width: number; height: number } | undefined {
  if (jpeg[0] !== 0xff || jpeg[1] !== 0xd8) {
    return undefined;
  }
  for (let offset = 2; offset + 3 < jpeg.length;) {
    const marker = jpeg[offset + 1];
    if (jpeg[offset] !== 0xff || marker === 0xda || marker === 0xd9) {
      return undefined;
    }
    const length = jpeg[offset + 2]! * 256 + jpeg[offset + 3]!;
    if (length < 2 || offset + 2 + length > jpeg.length) {
      return undefined;
    }
    if (marker === 0xc0 || marker === 0xc1 || marker === 0xc2) {
      return length >= 8 ? {
        height: jpeg[offset + 5]! * 256 + jpeg[offset + 6]!,
        width: jpeg[offset + 7]! * 256 + jpeg[offset + 8]!
      } : undefined;
    }
    offset += length + 2;
  }
  return undefined;
}

export function encodeDocumentJpeg(
  jpeg: Uint8Array,
  documentGeneration: number,
  surfaceRevision: number
): Uint8Array | undefined {
  if (
    ![documentGeneration, surfaceRevision].every((value) =>
      Number.isInteger(value) && value >= 0 && value <= 0xffffffff) ||
    surfaceRevision < documentGeneration || jpeg.length < 4 ||
    jpeg.length + HEADER_BYTES > MAX_PACKET_BYTES || jpeg[0] !== 0xff || jpeg[1] !== 0xd8
  ) {
    return undefined;
  }
  const packet = new Uint8Array(jpeg.length + HEADER_BYTES);
  const view = new DataView(packet.buffer);
  view.setUint32(0, 0x43434631); // CCF1
  view.setUint32(4, documentGeneration);
  view.setUint32(8, surfaceRevision);
  packet.set(jpeg, HEADER_BYTES);
  return packet;
}

/** `fast` is at 1x while something changes; `sharp` is at the page's full scale. */
export type ViewerFrameKind = "fast" | "sharp";
type Capture = (kind?: ViewerFrameKind) => Promise<Uint8Array | undefined>;
export type ViewerCaptureScheduler = (capture: () => Promise<Uint8Array | undefined>) =>
  Promise<Uint8Array | undefined>;

interface PageSampler {
  readonly capture: Capture;
  /** Whether the two kinds differ, which is when the page scale is above 1. */
  readonly scaled: () => boolean;
  /** Each subscriber with the frame it was last given. */
  readonly subscribers: Map<ReadableStreamDefaultController<Uint8Array>, Uint8Array | undefined>;
  timer?: ReturnType<typeof setTimeout>;
  active: boolean;
  refreshRequested: boolean;
  /** The frame viewers should be showing. */
  latest?: { kind: ViewerFrameKind; packet: Uint8Array };
  /** The page at 1x as last seen, sent or not, to tell whether it moved. */
  fast?: Uint8Array;
  changedAt: number;
  /** When the last capture began, to keep to the frame rate. */
  startedAt: number;
}

/** One scoped snapshot at a time per selected page, shared by its viewers. */
export class ViewerFrameSamplers {
  private readonly samplers = new Map<string, PageSampler>();

  open(pageId: string, capture: Capture, scaled: () => boolean = () => false): ReadableStream<Uint8Array> {
    let sampler = this.samplers.get(pageId);
    if (sampler === undefined) {
      sampler = {
        capture, scaled, subscribers: new Map(), active: false, refreshRequested: false,
        changedAt: performance.now(), startedAt: -Infinity
      };
      this.samplers.set(pageId, sampler);
    }
    const page = sampler;
    let subscriber: ReadableStreamDefaultController<Uint8Array>;
    return new ReadableStream({
      start: (controller) => {
        subscriber = controller;
        page.subscribers.set(controller, undefined);
        // A newcomer needs a current picture even of a still page.
        this.forget(page);
        this.schedule(pageId, page, 0);
      },
      cancel: () => {
        page.subscribers.delete(subscriber);
        if (page.subscribers.size === 0 && !page.active) {
          this.close(pageId);
        }
      }
    });
  }

  close(pageId: string): void {
    const sampler = this.samplers.get(pageId);
    if (sampler === undefined) {
      return;
    }
    this.samplers.delete(pageId);
    clearTimeout(sampler.timer);
    for (const subscriber of sampler.subscribers.keys()) {
      subscriber.close();
    }
    sampler.subscribers.clear();
  }

  stop(): void {
    for (const pageId of this.samplers.keys()) {
      this.close(pageId);
    }
  }

  /** Take a fresh frame after an accepted page effect, at once unless one was just taken. */
  refresh(pageId: string): void {
    const sampler = this.samplers.get(pageId);
    if (sampler === undefined) {
      return;
    }
    sampler.changedAt = performance.now();
    if (sampler.active) {
      sampler.refreshRequested = true;
      return;
    }
    if (sampler.timer !== undefined) {
      clearTimeout(sampler.timer);
      sampler.timer = undefined;
    }
    const tooSoon = sampler.startedAt + ACTIVE_INTERVAL_MS - performance.now();
    if (tooSoon > 0) {
      this.schedule(pageId, sampler, tooSoon);
      return;
    }
    // Start the capture in this turn, before the page-effect receipt can
    // return. This lets the renderer's websocket receive the fresh frame
    // while the command caller is still waiting for its receipt.
    void this.sample(pageId, sampler);
  }

  private forget(sampler: PageSampler): void {
    sampler.latest = undefined;
    sampler.fast = undefined;
  }

  private schedule(pageId: string, sampler: PageSampler, delayMs: number): void {
    if (sampler.timer !== undefined || sampler.active) {
      return;
    }
    sampler.timer = setTimeout(() => {
      sampler.timer = undefined;
      void this.sample(pageId, sampler);
    }, delayMs);
  }

  private async sample(pageId: string, sampler: PageSampler): Promise<void> {
    sampler.active = true;
    const startedAt = performance.now();
    sampler.startedAt = startedAt;
    try {
      if (![...sampler.subscribers.keys()].some((subscriber) => (subscriber.desiredSize ?? 0) > 0)) {
        return;
      }
      const kind: ViewerFrameKind =
        sampler.scaled() && startedAt - sampler.changedAt < SHARP_AFTER_MS ? "fast" : "sharp";
      const frame = await sampler.capture(kind).catch(() => undefined);
      const outcome = frame === undefined ? undefined : this.accept(sampler, kind, frame);
      if (outcome !== undefined && sampler.scaled() && !sampler.refreshRequested) {
        // Remember how the new sharp picture looks at 1x, so only a later
        // movement sends a fast frame.
        sampler.fast = await sampler.capture("fast").catch(() => undefined) ?? sampler.fast;
        // The quiet time starts now, or a page that keeps moving is never seen as fast.
        if (outcome === "moved") sampler.changedAt = performance.now();
      }
      const latest = sampler.latest?.packet;
      for (const [subscriber, delivered] of sampler.subscribers) {
        if (latest !== undefined && delivered !== latest && (subscriber.desiredSize ?? 0) > 0) {
          subscriber.enqueue(latest);
          sampler.subscribers.set(subscriber, latest);
        }
      }
    } finally {
      sampler.active = false;
      if (this.samplers.get(pageId) === sampler) {
        if (sampler.subscribers.size === 0) {
          this.close(pageId);
        } else {
          const quiet = performance.now() - sampler.changedAt;
          const interval = quiet < ACTIVE_FOR_MS ? ACTIVE_INTERVAL_MS
            : quiet < STILL_AFTER_MS ? IDLE_INTERVAL_MS : STILL_INTERVAL_MS;
          const delay = Math.max(0, (sampler.refreshRequested ? ACTIVE_INTERVAL_MS : interval) -
            (performance.now() - startedAt));
          sampler.refreshRequested = false;
          this.schedule(pageId, sampler, delay);
        }
      }
    }
  }

  /**
   * Decide whether a capture replaces the shown frame. Says whether it is a new
   * sharp one, and `moved` when the page changed while it was thought still.
   */
  private accept(sampler: PageSampler, kind: ViewerFrameKind, packet: Uint8Array): "new" | "moved" | undefined {
    if (kind === "fast") {
      if (!sameBytes(packet, sampler.fast)) {
        sampler.fast = packet;
        sampler.latest = { kind, packet };
        sampler.changedAt = performance.now();
      }
      return undefined;
    }
    let outcome: "new" | "moved" = "new";
    if (sampler.latest?.kind === "sharp") {
      if (sameBytes(packet, sampler.latest.packet)) return undefined;
      sampler.changedAt = performance.now();
      outcome = "moved";
    }
    sampler.latest = { kind, packet };
    return outcome;
  }
}

function sameBytes(left: Uint8Array, right: Uint8Array | undefined): boolean {
  return right !== undefined && Buffer.from(left.buffer, left.byteOffset, left.byteLength)
    .equals(Buffer.from(right.buffer, right.byteOffset, right.byteLength));
}
