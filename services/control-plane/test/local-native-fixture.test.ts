import { describe, expect, test } from "bun:test";
import { createCommand } from "../../../packages/sdk/src";
import { LocalNativeFixture } from "../src";

function command(
  method: string,
  params: unknown,
  expectedDocumentGeneration = 0,
  pageId = "page-a"
) {
  return createCommand(
    {
      spaceId: "space-a",
      pageId,
      expectedEpoch: 1,
      expectedRuntimeGeneration: 2,
      expectedDocumentGeneration
    },
    method,
    params,
    { nowMs: 1_000, timeoutMs: 1_000 }
  );
}

describe("deterministic local native action fixture", () => {
  test("emits popup, dialog, chooser, and download events from click effects", () => {
    const fixture = new LocalNativeFixture(() => 1_000);
    const events: string[] = [];
    fixture.subscribe((event) => events.push(event.type));
    fixture.seedPage({
      spaceId: "space-a",
      pageId: "page-a",
      clickEffects: [
        { selector: "text:Open popup", effect: { type: "popup", url: "https://popup.test" } },
        {
          selector: "text:Ask",
          effect: { type: "dialog", dialogId: "dialog-1", kind: "confirm", message: "Continue?" }
        },
        {
          selector: "text:Choose",
          effect: { type: "file_chooser", chooserId: "chooser-1", multiple: false }
        },
        {
          selector: "text:Download",
          effect: { type: "download", downloadId: "download-1", suggestedFilename: "report.txt", totalBytes: 12 }
        }
      ]
    });

    fixture.apply(command("page.click", { selector: { kind: "text", value: "Open popup" } }));
    fixture.apply(command("page.click", { selector: { kind: "text", value: "Ask" } }));
    fixture.apply(command("page.click", { selector: { kind: "text", value: "Choose" } }));
    fixture.apply(command("page.click", { selector: { kind: "text", value: "Download" } }));

    expect(events).toEqual([
      "popup.opened",
      "dialog.opened",
      "file_chooser.opened",
      "download.started"
    ]);
    expect(fixture.events.latestCursor).toBe(4);
    expect(fixture.page("space-a", "page-a")).toMatchObject({
      pendingDialogIds: ["dialog-1"],
      pendingChooserIds: ["chooser-1"],
      pendingDownloadIds: ["download-1"]
    });
  });

  test("requires explicit dialog/chooser/download completion and invalidates old generations", () => {
    const fixture = new LocalNativeFixture(() => 1_000);
    fixture.seedPage({
      spaceId: "space-a",
      pageId: "page-a",
      clickEffects: [
        { selector: "text:Ask", effect: { type: "dialog", dialogId: "dialog-1", kind: "prompt", message: "Name?" } },
        { selector: "text:Choose", effect: { type: "file_chooser", chooserId: "chooser-1", multiple: false } },
        { selector: "text:Download", effect: { type: "download", downloadId: "download-1", suggestedFilename: "file.txt" } }
      ]
    });

    fixture.apply(command("page.click", { selector: { kind: "text", value: "Ask" } }));
    fixture.apply(command("page.dialog.accept", { dialogId: "dialog-1", promptText: "Alice" }));
    fixture.apply(command("page.click", { selector: { kind: "text", value: "Choose" } }));
    fixture.apply(command("page.file_chooser.set_files", {
      chooserId: "chooser-1",
      fileGrantIds: ["opaque-upload-grant"]
    }));
    fixture.apply(command("page.click", { selector: { kind: "text", value: "Download" } }));
    fixture.apply(command("page.download.save", {
      downloadId: "download-1",
      fileGrantId: "opaque-download-grant"
    }));

    expect(fixture.page("space-a", "page-a")).toMatchObject({
      pendingDialogIds: [],
      pendingChooserIds: [],
      pendingDownloadIds: [],
      savedDownloadIds: ["download-1"],
      uploadedFileGrantIds: ["opaque-upload-grant"]
    });
    expect(() => fixture.apply(command("page.dialog.dismiss", { dialogId: "dialog-1" }))).toThrow();

    fixture.apply(command("page.goto", { url: "https://next.test" }));
    expect(fixture.page("space-a", "page-a")?.documentGeneration).toBe(1);
    expect(() => fixture.apply(command("page.click", {
      selector: { kind: "text", value: "Download" }
    }))).toThrow("stale");
  });

  test("lists, creates, activates, and closes stable page IDs without crossing pages", () => {
    const fixture = new LocalNativeFixture(() => 1_000);
    fixture.seedPage({ spaceId: "space-a", pageId: "page-1", url: "https://one.test" });
    fixture.seedPage({ spaceId: "space-b", pageId: "page-1", url: "https://other-space.test" });

    expect(fixture.apply(command("pages.list", {}, 0, "page-1")).result).toMatchObject({
      activePageId: "page-1",
      pages: [{ pageId: "page-1", spaceId: "space-a", url: "https://one.test" }]
    });

    expect(fixture.apply(command("pages.create", { url: "https://two.test" })).result)
      .toMatchObject({
        page: { pageId: "page-2", spaceId: "space-a", active: true, url: "https://two.test" }
      });
    fixture.apply(command("page.goto", { url: "https://changed.test" }, 0, "page-2"));
    expect(fixture.page("space-a", "page-1")?.url).toBe("https://one.test");
    expect(fixture.page("space-b", "page-1")?.url).toBe("https://other-space.test");

    fixture.apply(command("page.activate", {}, 0, "page-1"));
    expect(fixture.apply(command("pages.list", {}, 0, "page-1")).result)
      .toMatchObject({ activePageId: "page-1" });
    fixture.apply(command("page.close", {}, 1, "page-2"));
    expect(fixture.page("space-a", "page-2")?.lifecycleState).toBe("closed");
    expect(() => fixture.apply(command("page.goto", { url: "https://closed.test" }, 0, "page-2")))
      .toThrow("closed");
    expect(() => fixture.apply(command("page.close", {}, 0, "page-1")))
      .toThrow("last open page");
    expect(() => fixture.apply(command("page.goto", { url: "https://unknown.test" }, 0, "unknown")))
      .toThrow("unavailable");
  });
});
