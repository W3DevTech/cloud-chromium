import type { ViewerHistoryEntry } from "@cloud-chrome/contracts";
import type { OpenGesture } from "./viewer-input";

const MAX_HISTORY_ENTRIES = 50;
const MAX_UNACKNOWLEDGED_OPENS = 8;
/** Long polls on one page; a further one makes the oldest answer early. */
const MAX_WAITERS = 16;
/** How long after a new-tab gesture an opener-less tab is attributed to the page. */
const OPEN_GESTURE_MS = 1_000;

/**
 * What a watcher of one page has to learn about. `bump` marks a change and
 * wakes long polls; the values themselves are read when the poll answers.
 */
export class ViewerPageState {
  revision = 1;
  cursor = "default";
  editable = false;
  downloads = 0;
  /** Last measured CSS viewport, used while a dialog blocks the page. */
  viewport?: { width: number; height: number };
  private readonly waiters = new Set<() => void>();
  private readonly dialogWaiters = new Set<() => void>();
  private readonly opens = new Map<string, { pageId: string; foreground: boolean }>();
  private gesture?: OpenGesture & { atMs: number };

  bump(): void {
    this.revision += 1;
    this.wake();
  }

  wake(): void {
    for (const waiter of [...this.waiters]) waiter();
  }

  /** Resolves at once when `since` is already old, else on the next change or after `waitMs`. */
  changedSince(since: number, waitMs: number): Promise<void> {
    if (since !== this.revision || waitMs <= 0) return Promise.resolve();
    if (this.waiters.size >= MAX_WAITERS) this.waiters.values().next().value!();
    return new Promise((resolve) => {
      const done = () => {
        clearTimeout(timer);
        this.waiters.delete(done);
        resolve();
      };
      const timer = setTimeout(done, waitMs);
      this.waiters.add(done);
    });
  }

  downloadStarted(): void {
    this.downloads += 1;
    this.bump();
  }

  dialogOpened(): void {
    for (const waiter of this.dialogWaiters) waiter();
    this.dialogWaiters.clear();
    this.bump();
  }

  /** Settles when the next dialog opens; call `cancel` when no longer interested. */
  nextDialog(): { promise: Promise<void>; cancel(): void } {
    let waiter!: () => void;
    const promise = new Promise<void>((resolve) => { waiter = resolve; });
    this.dialogWaiters.add(waiter);
    return { promise, cancel: () => { this.dialogWaiters.delete(waiter); } };
  }

  noteGesture(gesture: OpenGesture): void {
    this.gesture = { ...gesture, atMs: performance.now() };
  }

  recentGesture(): (OpenGesture & { atMs: number }) | undefined {
    return this.gesture !== undefined && performance.now() - this.gesture.atMs <= OPEN_GESTURE_MS
      ? this.gesture : undefined;
  }

  addOpened(pageId: string, foreground: boolean): void {
    this.opens.set(crypto.randomUUID(), { pageId, foreground });
    while (this.opens.size > MAX_UNACKNOWLEDGED_OPENS) {
      this.opens.delete(this.opens.keys().next().value!);
    }
    this.bump();
  }

  acknowledge(openIds: unknown): void {
    if (!Array.isArray(openIds)) return;
    for (const id of openIds) {
      if (typeof id === "string") this.opens.delete(id);
    }
  }

  opened(): Array<{ openId: string; pageId: string; foreground: boolean }> {
    return [...this.opens].map(([openId, entry]) => ({ openId, ...entry }));
  }

  forget(openId: string): void {
    this.opens.delete(openId);
  }
}

/** At most 50 entries around the current one, with `index` relative to them. */
export function viewerHistoryWindow(
  index: number, entries: readonly unknown[], visibleUrl: (url: string) => string
): { index: number; entries: ViewerHistoryEntry[] } {
  const start = Math.max(0, Math.min(index - MAX_HISTORY_ENTRIES / 2, entries.length - MAX_HISTORY_ENTRIES));
  return {
    index: index - start,
    entries: entries.slice(start, start + MAX_HISTORY_ENTRIES).map((raw) => {
      const entry = raw as { id?: unknown; url?: unknown; title?: unknown };
      return {
        id: Number(entry.id),
        url: visibleUrl(String(entry.url ?? "")),
        title: typeof entry.title === "string" ? entry.title.slice(0, 512) : ""
      };
    })
  };
}

/** Run in an isolated world: the cursor under the pointer and whether typing has a target. */
export function viewerFocusProbe(x: number, y: number): string {
  return `(() => {
    const editableNode = (node) => node instanceof HTMLTextAreaElement ? !node.readOnly && !node.disabled
      : node instanceof HTMLInputElement ? !node.readOnly && !node.disabled &&
        !['button','checkbox','color','file','hidden','image','radio','range','reset','submit'].includes(node.type)
      : node?.isContentEditable === true;
    let focused = document.activeElement;
    let editable = false;
    while (focused) {
      if (focused.shadowRoot?.activeElement) { focused = focused.shadowRoot.activeElement; continue; }
      if (focused instanceof HTMLIFrameElement) {
        let inner = null;
        try { inner = focused.contentDocument; } catch {}
        // A frame from another site cannot be inspected; allow typing into it.
        if (!inner) { editable = true; break; }
        focused = inner.activeElement;
        continue;
      }
      editable = editableNode(focused);
      break;
    }
    let cursor = 'default';
    const hit = document.elementFromPoint(${Number(x)}, ${Number(y)});
    if (hit) {
      const style = getComputedStyle(hit).cursor;
      if (style !== 'auto') cursor = style.includes(',') ? style.split(',').pop().trim() : style;
      else if (hit.closest('a[href]')) cursor = 'pointer';
      else if (editableNode(hit)) cursor = 'text';
      else {
        const range = document.caretRangeFromPoint?.(${Number(x)}, ${Number(y)});
        if (range?.startContainer.nodeType === Node.TEXT_NODE && range.startContainer.parentNode === hit) {
          const box = document.createRange();
          box.selectNodeContents(range.startContainer);
          if ([...box.getClientRects()].some((rect) => ${Number(x)} >= rect.left && ${Number(x)} <= rect.right &&
              ${Number(y)} >= rect.top && ${Number(y)} <= rect.bottom)) cursor = 'text';
        }
      }
    }
    return { cursor: String(cursor).slice(0, 32), editable };
  })()`;
}
