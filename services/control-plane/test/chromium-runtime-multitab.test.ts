import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { expect, test } from "bun:test";
import type { CommandEnvelope, PageSummary } from "@cloud-chrome/contracts";
import { ChromiumRuntime } from "../src/chromium-runtime";

const executablePath = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;

if (executablePath !== undefined) {
  test("an empty tab checkpoint starts above its saved page-ID high-water mark", async () => {
    const userDataDir = await mkdtemp(join(tmpdir(), "cloud-chrome-empty-tabs-test-"));
    let runtime: ChromiumRuntime | undefined;
    try {
      runtime = await ChromiumRuntime.launch({
        executablePath,
        userDataDir,
        cdpPort: 0,
        headless: true,
        noSandbox: true,
        viewportWidth: 960,
        viewportHeight: 720,
        startupTimeoutMs: 15_000,
        restoreTabs: {
          spaceId: "empty-tabs-test",
          profileRef: "empty-tabs-profile",
          runtimeGeneration: 2,
          pages: [],
          activePageId: null,
          nextPageNumber: 8
        }
      });
      const restored = await runtime.apply(command("pages.list", undefined, {}, "list-empty-restore"));
      expect(pageList(restored.result).pages.map(({ pageId }) => pageId)).toEqual(["page-8"]);
      const created = await runtime.apply(command("pages.create", undefined, {}, "create-after-empty"));
      expect((created.result as { page: PageSummary }).page.pageId).toBe("page-9");
    } finally {
      await runtime?.stop();
      await rm(userDataDir, { recursive: true, force: true });
    }
  }, 30_000);

  test("real Chromium multi-tab commands stay scoped to stable page IDs", async () => {
    const userDataDir = await mkdtemp(join(tmpdir(), "cloud-chrome-multitab-test-"));
    let runtime: ChromiumRuntime | undefined;
    try {
      runtime = await ChromiumRuntime.launch({
        executablePath,
        userDataDir,
        cdpPort: 0,
        headless: true,
        noSandbox: true,
        viewportWidth: 960,
        viewportHeight: 720,
        startupTimeoutMs: 15_000
      });

      const initial = await runtime.apply(command("pages.list", undefined, {}, "list-initial"));
      const initialPages = pageList(initial.result).pages;
      expect(initialPages).toHaveLength(1);
      expect(initialPages[0]?.pageId).toBe("page-1");

      const created = await runtime.apply(command(
        "pages.create",
        undefined,
        { url: "about:blank" },
        "create-page"
      ));
      const secondPage = (created.result as { page: PageSummary }).page;
      expect(secondPage.pageId).toBe("page-2");

      await runtime.apply(command("page.goto", "page-1", {
        url: "data:text/html,<title>first-tab</title><body>first</body>"
      }, "goto-first"));
      const secondHtml = "<title>second-start</title><input id=name>" +
        "<button id=go onclick=\"document.title=this.previousElementSibling.value\">Go</button>";
      const secondUrl = "data:text/html;base64," + btoa(secondHtml);
      await runtime.apply(command("page.goto", secondPage.pageId, { url: secondUrl }, "goto-second"));
      await runtime.apply(command("page.fill", secondPage.pageId, {
        selector: { kind: "css", value: "#name" },
        value: "second-tab-input"
      }, "fill-second"));
      await runtime.apply(command("page.click", secondPage.pageId, {
        selector: { kind: "css", value: "#go" }
      }, "click-second"));

      const afterInput = await runtime.apply(command("pages.list", undefined, {}, "list-after-input"));
      const listedPages = pageList(afterInput.result).pages;
      expect(listedPages).toHaveLength(2);
      expect(listedPages.find((page) => page.pageId === "page-1")?.title).toBe("first-tab");
      expect(listedPages.find((page) => page.pageId === secondPage.pageId)?.title)
        .toBe("second-tab-input");
      await expect(runtime.apply(command("page.evaluate", secondPage.pageId, {
        expression: "document.title"
      }, "stale-document", 0))).rejects.toMatchObject({ code: "REF_STALE" });

      const currentGeneration = listedPages.find((page) => page.pageId === secondPage.pageId)
        ?.documentGeneration;
      expect(currentGeneration).toBeGreaterThan(0);
      await runtime.apply(command("page.goto", secondPage.pageId, { url: secondUrl }, "same-url-reload", currentGeneration));
      const afterReload = await runtime.apply(command("pages.list", undefined, {}, "list-after-reload"));
      expect(pageList(afterReload.result).pages.find((page) => page.pageId === secondPage.pageId)
        ?.documentGeneration).toBeGreaterThan(currentGeneration!);

      await runtime.apply(command("page.screenshot", "page-1", {}, "screenshot-first"));
      await runtime.apply(command("page.screenshot", secondPage.pageId, {}, "screenshot-second"));
      expect(runtime.artifactFor("screenshot-first")?.data.byteLength).toBeGreaterThan(100);
      expect(runtime.artifactFor("screenshot-second")?.data.byteLength).toBeGreaterThan(100);

      await runtime.apply(command("page.stream", secondPage.pageId, {}, "stream-second"));
      const stream = await runtime.openMjpegStream("multitab-test", secondPage.pageId, 1);
      expect(stream).toBeDefined();
      const reader = stream!.getReader();
      const firstFrame = await readWithTimeout(reader);
      expect(firstFrame.done).toBe(false);
      expect(firstFrame.value?.byteLength).toBeGreaterThan(100);
      const repeatedFramesStart = Date.now();
      for (let frameIndex = 0; frameIndex < 2; frameIndex += 1) {
        const frame = await readWithTimeout(reader);
        expect(frame.done).toBe(false);
        expect(frame.value?.byteLength).toBeGreaterThan(100);
      }
      expect(Date.now() - repeatedFramesStart).toBeLessThan(1_000);
      await runtime.apply(command("page.evaluate", secondPage.pageId, {
        expression: "document.body.innerHTML=\"<h1>changed frame</h1>\";" +
          "document.body.style.backgroundColor=\"black\""
      }, "change-second-frame"));
      const secondFrame = await readWithTimeout(reader);
      expect(secondFrame.done).toBe(false);
      expect(secondFrame.value?.byteLength).toBeGreaterThan(100);
      await reader.cancel();

      await runtime.apply(command("page.activate", "page-1", {}, "activate-first"));
      await runtime.apply(command("page.activate", secondPage.pageId, {}, "reactivate-second"));
      const closed = await runtime.apply(command("page.close", secondPage.pageId, {}, "close-second"));
      expect((closed.result as PageSummary).lifecycleState).toBe("closed");
      const remaining = await runtime.apply(command("pages.list", undefined, {}, "list-after-close"));
      expect(pageList(remaining.result)).toMatchObject({
        activePageId: "page-1",
        pages: [{ pageId: "page-1", active: true }]
      });
      // Closing the last page leaves a blank one in its place.
      await runtime.apply(command("page.close", "page-1", {}, "close-last"));
      const blank = await runtime.apply(command("pages.list", undefined, {}, "list-after-last-close"));
      expect(pageList(blank.result).pages).toMatchObject([{ url: "about:blank", active: true }]);
      expect(pageList(blank.result).pages[0]!.pageId).not.toBe("page-1");
    } finally {
      try {
        await runtime?.stop();
      } finally {
        await rm(userDataDir, { recursive: true, force: true });
      }
    }
  }, 60_000);
}

function command(
  method: string,
  pageId: string | undefined,
  params: unknown,
  requestId: string,
  expectedDocumentGeneration?: number
): CommandEnvelope {
  return {
    protocolVersion: "v1",
    requestId,
    spaceId: "multitab-test",
    ...(pageId === undefined ? {} : { pageId }),
    expectedEpoch: 1,
    expectedRuntimeGeneration: 1,
    ...(expectedDocumentGeneration === undefined ? {} : { expectedDocumentGeneration }),
    method,
    params,
    deadlineMs: Date.now() + 30_000
  };
}

function pageList(result: unknown): { pages: PageSummary[]; activePageId: string | null } {
  return result as { pages: PageSummary[]; activePageId: string | null };
}

function readWithTimeout(
  reader: ReadableStreamDefaultReader<Uint8Array>
): ReturnType<ReadableStreamDefaultReader<Uint8Array>["read"]> {
  return new Promise((resolve, reject) => {
    const timeout = setTimeout(() => reject(new Error("chromium_screencast_frame_timeout")), 8_000);
    reader.read().then(
      (value) => {
        clearTimeout(timeout);
        resolve(value);
      },
      (error: unknown) => {
        clearTimeout(timeout);
        reject(error);
      }
    );
  });
}
