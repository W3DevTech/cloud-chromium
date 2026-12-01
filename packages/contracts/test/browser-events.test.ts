import { describe, expect, test } from "bun:test";
import {
  EventLog,
  isBrowserEventType,
  type BrowserEventPayloadMap,
  type FileGrantRef
} from "../src";

describe("browser-owned event and file-grant contracts", () => {
  test("keeps popup, dialog, chooser, and download payloads typed and scoped", () => {
    const popup: BrowserEventPayloadMap["popup.opened"] = {
      pageId: "page-a",
      documentGeneration: 4,
      openerPageId: "page-a",
      popupPageId: "page-popup",
      url: "https://example.test/popup"
    };
    const dialog: BrowserEventPayloadMap["dialog.opened"] = {
      pageId: "page-a",
      documentGeneration: 4,
      dialogId: "dialog-1",
      kind: "confirm",
      message: "Continue?"
    };
    const download: BrowserEventPayloadMap["download.completed"] = {
      pageId: "page-a",
      documentGeneration: 4,
      downloadId: "download-1",
      artifactId: "artifact-1",
      suggestedFilename: "report.txt",
      bytes: 12
    };

    const log = new EventLog<BrowserEventPayloadMap[keyof BrowserEventPayloadMap]>({
      maxRecords: 10,
      spaceId: "space-a",
      runtimeGeneration: 2,
      nowMs: () => 1_000
    });
    log.append("popup.opened", popup);
    log.append("dialog.opened", dialog);
    const record = log.append("download.completed", download);

    expect(record.payload).toEqual(download);
    expect(record.spaceId).toBe("space-a");
    expect(record.runtimeGeneration).toBe(2);
  });

  test("recognizes only declared browser event types and keeps grants opaque", () => {
    const upload: FileGrantRef = { grantId: "grant-upload", direction: "upload" };
    const download: FileGrantRef = { grantId: "grant-download", direction: "download" };

    expect(isBrowserEventType("popup.opened")).toBe(true);
    expect(isBrowserEventType("file_chooser.opened")).toBe(true);
    expect(isBrowserEventType("page.snapshot")).toBe(false);
    expect(upload).not.toHaveProperty("path");
    expect(download).not.toHaveProperty("path");
  });
});
