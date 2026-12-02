export const DOCUMENT_JPEG_PROTOCOL = "document-jpeg-v1";

const HEADER_BYTES = 12;
const MAX_PACKET_BYTES = 16 * 1024 * 1024;
const FRAME_INTERVAL_MS = 250;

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

type Capture = () => Promise<Uint8Array | undefined>;
export type ViewerCaptureScheduler = (capture: Capture) => Promise<Uint8Array | undefined>;

interface PageSampler {
  readonly capture: Capture;
  readonly subscribers: Set<ReadableStreamDefaultController<Uint8Array>>;
  timer?: ReturnType<typeof setTimeout>;
  active: boolean;
  refreshRequested: boolean;
}

/** One scoped snapshot at a time per selected page, shared by its viewers. */
export class ViewerFrameSamplers {
  private readonly samplers = new Map<string, PageSampler>();

  open(pageId: string, capture: Capture): ReadableStream<Uint8Array> {
    let sampler = this.samplers.get(pageId);
    if (sampler === undefined) {
      sampler = { capture, subscribers: new Set(), active: false, refreshRequested: false };
      this.samplers.set(pageId, sampler);
    }
    const page = sampler;
    let subscriber: ReadableStreamDefaultController<Uint8Array>;
    return new ReadableStream({
      start: (controller) => {
        subscriber = controller;
        page.subscribers.add(controller);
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
    for (const subscriber of sampler.subscribers) {
      subscriber.close();
    }
    sampler.subscribers.clear();
  }

  stop(): void {
    for (const pageId of this.samplers.keys()) {
      this.close(pageId);
    }
  }

  /** Schedule a fresh frame immediately after an accepted page effect. */
  refresh(pageId: string): void {
    const sampler = this.samplers.get(pageId);
    if (sampler === undefined) {
      return;
    }
    if (sampler.active) {
      sampler.refreshRequested = true;
      return;
    }
    if (sampler.timer !== undefined) {
      clearTimeout(sampler.timer);
      sampler.timer = undefined;
    }
    // Start the capture in this turn, before the page-effect receipt can
    // return. This lets the renderer's websocket receive the fresh frame
    // while the command caller is still waiting for its receipt.
    void this.sample(pageId, sampler);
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
    try {
      if (![...sampler.subscribers].some((subscriber) => (subscriber.desiredSize ?? 0) > 0)) {
        return;
      }
      const frame = await sampler.capture().catch(() => undefined);
      if (frame !== undefined) {
        for (const subscriber of sampler.subscribers) {
          if ((subscriber.desiredSize ?? 0) > 0) {
            subscriber.enqueue(frame);
          }
        }
      }
    } finally {
      sampler.active = false;
      if (this.samplers.get(pageId) === sampler) {
        if (sampler.subscribers.size === 0) {
          this.close(pageId);
        } else {
          const delay = sampler.refreshRequested
            ? 0
            : Math.max(0, FRAME_INTERVAL_MS - (performance.now() - startedAt));
          sampler.refreshRequested = false;
          this.schedule(pageId, sampler, delay);
        }
      }
    }
  }
}
