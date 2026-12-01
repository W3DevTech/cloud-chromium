import type {
  BrowserEvent,
  BrowserEventPayloadMap,
  BrowserEventType,
  EventCursor,
  EventRecord,
  EventReplayResult
} from "@cloud-chrome/contracts";

type BrowserEventPayload = BrowserEventPayloadMap[BrowserEventType];

export interface EventSource<TPayload = unknown> {
  replay(afterCursor: EventCursor): Promise<EventReplayResult<TPayload>>;
}

export class EventCursorConsumer<TPayload = unknown> {
  private resyncRequired?: Extract<EventReplayResult<TPayload>, { status: "resync_required" }>;

  constructor(private cursor: EventCursor = 0) {
    assertCursor(cursor);
  }

  get currentCursor(): EventCursor {
    return this.cursor;
  }

  async consume(source: EventSource<TPayload>): Promise<EventReplayResult<TPayload>> {
    if (this.resyncRequired !== undefined) {
      return this.resyncRequired;
    }

    const result = await source.replay(this.cursor);
    if (result.status === "resync_required") {
      validateResync(result, this.cursor);
      this.resyncRequired = result;
      return result;
    }

    validateReplay(result, this.cursor);
    this.cursor = result.latestCursor;
    return result;
  }

  resumeFrom(cursor: EventCursor): void {
    assertCursor(cursor);
    this.cursor = cursor;
    this.resyncRequired = undefined;
  }
}

export type EventPredicate<TPayload> = (event: EventRecord<TPayload>) => boolean;

interface PendingEventWait<TPayload> {
  predicate: EventPredicate<TPayload>;
  resolve: (event: EventRecord<TPayload>) => void;
  reject: (error: Error) => void;
}

export class EventWaitRegistry<TPayload = unknown> {
  private nextWaitId = 1;
  private readonly pending = new Map<number, PendingEventWait<TPayload>>();

  arm(predicate: EventPredicate<TPayload>): { waitId: number; promise: Promise<EventRecord<TPayload>> } {
    const waitId = this.nextWaitId++;
    let resolve!: (event: EventRecord<TPayload>) => void;
    let reject!: (error: Error) => void;
    const promise = new Promise<EventRecord<TPayload>>((resolvePromise, rejectPromise) => {
      resolve = resolvePromise;
      reject = rejectPromise;
    });
    this.pending.set(waitId, { predicate, resolve, reject });
    return { waitId, promise };
  }

  publish(event: EventRecord<TPayload>): void {
    for (const [waitId, wait] of this.pending) {
      if (!wait.predicate(event)) {
        continue;
      }
      this.pending.delete(waitId);
      wait.resolve(event);
    }
  }

  cancel(waitId: number): boolean {
    const wait = this.pending.get(waitId);
    if (wait === undefined) {
      return false;
    }
    this.pending.delete(waitId);
    wait.reject(new Error("event_wait_cancelled"));
    return true;
  }
}

/**
 * Typed waits for browser-owned surfaces that are not guaranteed to be in
 * page pixels. Callers arm these waits before the triggering action.
 */
export class BrowserEventWaitRegistry {
  private readonly waits = new EventWaitRegistry<BrowserEventPayload>();

  arm<TType extends BrowserEventType>(
    type: TType,
    pageId?: string
  ): { waitId: number; promise: Promise<BrowserEvent<TType>> } {
    const armed = this.waits.arm((event) => {
      if (event.type !== type) {
        return false;
      }
      if (pageId === undefined) {
        return true;
      }
      return isPageEventPayload(event.payload) && event.payload.pageId === pageId;
    });
    return {
      waitId: armed.waitId,
      promise: armed.promise.then((event) => event as unknown as BrowserEvent<TType>)
    };
  }

  armPopup(pageId?: string): ReturnType<BrowserEventWaitRegistry["arm"]> {
    return this.arm("popup.opened", pageId);
  }

  armDialog(pageId?: string): ReturnType<BrowserEventWaitRegistry["arm"]> {
    return this.arm("dialog.opened", pageId);
  }

  armFileChooser(pageId?: string): ReturnType<BrowserEventWaitRegistry["arm"]> {
    return this.arm("file_chooser.opened", pageId);
  }

  armDownloadStarted(pageId?: string): ReturnType<BrowserEventWaitRegistry["arm"]> {
    return this.arm("download.started", pageId);
  }

  armDownloadCompleted(pageId?: string): ReturnType<BrowserEventWaitRegistry["arm"]> {
    return this.arm("download.completed", pageId);
  }

  publish(event: BrowserEvent): void {
    this.waits.publish(event as unknown as EventRecord<BrowserEventPayload>);
  }

  cancel(waitId: number): boolean {
    return this.waits.cancel(waitId);
  }
}

function assertCursor(cursor: EventCursor): void {
  if (!Number.isInteger(cursor) || cursor < 0) {
    throw new RangeError("invalid_event_cursor");
  }
}

function validateReplay<TPayload>(
  result: Extract<EventReplayResult<TPayload>, { status: "ok" }>,
  cursor: EventCursor
): void {
  assertCursor(result.latestCursor);
  if (result.latestCursor < cursor) {
    throw new Error("event_cursor_regressed");
  }
  let expectedCursor = cursor + 1;
  for (const event of result.events) {
    assertCursor(event.cursor);
    if (event.cursor !== expectedCursor || event.cursor > result.latestCursor) {
      throw new Error("event_cursor_non_contiguous");
    }
    expectedCursor += 1;
  }
  if (
    (result.events.length === 0 && result.latestCursor !== cursor) ||
    (result.events.length > 0 && result.events[result.events.length - 1]?.cursor !== result.latestCursor)
  ) {
    throw new Error("event_cursor_latest_mismatch");
  }
}

function validateResync<TPayload>(
  result: Extract<EventReplayResult<TPayload>, { status: "resync_required" }>,
  cursor: EventCursor
): void {
  assertCursor(result.requestedCursor);
  assertCursor(result.oldestCursor);
  assertCursor(result.latestCursor);
  if (
    result.requestedCursor !== cursor ||
    result.oldestCursor > result.latestCursor ||
    result.requestedCursor >= result.oldestCursor
  ) {
    throw new Error("event_resync_cursor_invalid");
  }
}

function isPageEventPayload(value: unknown): value is { pageId: string } {
  return (
    typeof value === "object" &&
    value !== null &&
    !Array.isArray(value) &&
    typeof (value as { pageId?: unknown }).pageId === "string"
  );
}
