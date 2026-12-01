import { describe, expect, test } from "bun:test";
import { EventLog, type BrowserEvent } from "@cloud-chrome/contracts";
import { BrowserEventWaitRegistry, EventCursorConsumer, EventWaitRegistry } from "../src";

describe("SDK event consumption", () => {
  test("does not silently continue after an expired cursor", async () => {
    const log = new EventLog<{ value: number }>({ maxRecords: 2, nowMs: () => 1_000 });
    log.append("page.opened", { value: 1 });
    log.append("page.opened", { value: 2 });
    log.append("page.opened", { value: 3 });

    let replayCalls = 0;
    const source = {
      replay: async (cursor: number) => {
        replayCalls += 1;
        return log.replay(cursor);
      }
    };
    const consumer = new EventCursorConsumer<{ value: number }>();

    const first = await consumer.consume(source);
    const second = await consumer.consume(source);
    expect(first.status).toBe("resync_required");
    expect(second).toEqual(first);
    expect(replayCalls).toBe(1);
    expect(consumer.currentCursor).toBe(0);

    consumer.resumeFrom(2);
    const resumed = await consumer.consume(source);
    expect(resumed.status).toBe("ok");
    if (resumed.status === "ok") {
      expect(resumed.events.map((event) => event.cursor)).toEqual([3]);
    }
    expect(consumer.currentCursor).toBe(3);
  });

  test("requires event waits to be armed before publishing matching events", async () => {
    const waits = new EventWaitRegistry<{ pageId: string }>();
    waits.publish({
      cursor: 1,
      type: "popup.opened",
      payload: { pageId: "old-page" },
      createdAtMs: 1_000
    });

    const armed = waits.arm((event) => event.type === "popup.opened");
    waits.publish({
      cursor: 2,
      type: "popup.opened",
      payload: { pageId: "new-page" },
      createdAtMs: 1_001
    });

    await expect(armed.promise).resolves.toMatchObject({
      cursor: 2,
      payload: { pageId: "new-page" }
    });
  });

  test("rejects a transport that regresses or skips event cursors", async () => {
    const consumer = new EventCursorConsumer<{ value: number }>(2);
    const source = {
      replay: async () => ({
        status: "ok" as const,
        requestedCursor: 2,
        events: [{
          cursor: 4,
          type: "page.opened",
          payload: { value: 4 },
          createdAtMs: 1_000
        }],
        latestCursor: 4
      })
    };

    await expect(consumer.consume(source)).rejects.toThrow("event_cursor_non_contiguous");
    expect(consumer.currentCursor).toBe(2);
  });

  test("filters typed browser-owned waits by page and requires the wait first", async () => {
    const waits = new BrowserEventWaitRegistry();
    const popup = waits.armPopup("page-a");
    const wrongPage: BrowserEvent<"popup.opened"> = {
      cursor: 1,
      spaceId: "space-a",
      type: "popup.opened",
      payload: {
        pageId: "page-b",
        documentGeneration: 0,
        openerPageId: "page-b",
        popupPageId: "popup-wrong",
        url: "https://wrong.test"
      },
      runtimeGeneration: 1,
      createdAtMs: 1_000
    };
    waits.publish(wrongPage);

    waits.publish({
      cursor: 2,
      spaceId: "space-a",
      type: "popup.opened",
      payload: {
        pageId: "page-a",
        documentGeneration: 3,
        openerPageId: "page-a",
        popupPageId: "popup-a",
        url: "https://popup.test"
      },
      runtimeGeneration: 1,
      createdAtMs: 1_001
    });

    await expect(popup.promise).resolves.toMatchObject({
      payload: { pageId: "page-a", popupPageId: "popup-a" }
    });
    expect(waits.cancel(999)).toBe(false);
  });

  test("supports dialog, chooser, and download wait helpers", async () => {
    const waits = new BrowserEventWaitRegistry();
    const dialog = waits.armDialog("page-a");
    const chooser = waits.armFileChooser("page-a");
    const download = waits.armDownloadCompleted("page-a");

    waits.publish({
      cursor: 1,
      type: "dialog.opened",
      payload: {
        pageId: "page-a",
        documentGeneration: 0,
        dialogId: "dialog-1",
        kind: "prompt",
        message: "Name?"
      },
      createdAtMs: 1
    });
    waits.publish({
      cursor: 2,
      type: "file_chooser.opened",
      payload: { pageId: "page-a", documentGeneration: 0, chooserId: "chooser-1", multiple: false },
      createdAtMs: 2
    });
    waits.publish({
      cursor: 3,
      type: "download.completed",
      payload: {
        pageId: "page-a",
        documentGeneration: 0,
        downloadId: "download-1",
        artifactId: "artifact-1",
        suggestedFilename: "file.txt",
        bytes: 4
      },
      createdAtMs: 3
    });

    await expect(dialog.promise).resolves.toMatchObject({ payload: { dialogId: "dialog-1" } });
    await expect(chooser.promise).resolves.toMatchObject({ payload: { chooserId: "chooser-1" } });
    await expect(download.promise).resolves.toMatchObject({ payload: { artifactId: "artifact-1" } });
  });
});
