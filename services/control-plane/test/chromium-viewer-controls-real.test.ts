import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { expect, test } from "bun:test";
import type { CommandEnvelope, Receipt } from "@cloud-chrome/contracts";
import { createStandaloneControlPlaneAsync } from "../src/standalone-server";

interface ViewerState {
  url: string;
  title: string;
  loading: boolean;
  canControl: boolean;
  canGoBack: boolean;
  canGoForward: boolean;
  documentGeneration: number;
  surfaceRevision: number;
  viewportWidth: number;
  viewportHeight: number;
}

const executablePath = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
const realTest = executablePath === undefined ? test.skip : test;

realTest("real Chromium viewer controls use the requested page, document and viewport", async () => {
  const root = await mkdtemp(join(tmpdir(), "cloud-chrome-viewer-controls-"));
  const token = crypto.randomUUID();
  let secondLoads = 0;
  const site = Bun.serve({
    hostname: "127.0.0.1",
    port: 0,
    fetch(request) {
      const headers = { "content-type": "text/html", "cache-control": "no-store" };
      if (new URL(request.url).pathname === "/second") {
        return new Response(`<title>Second ${++secondLoads}</title>`, { headers });
      }
      return new Response(`<!doctype html><title>First tab</title>
<style>body{margin:0;height:3200px}input{position:absolute;left:20px;top:20px;width:180px;height:40px}input[type=password]{top:85px}</style>
<input aria-label="Fixture input" oninput="document.title = 'Typed ' + this.value + ':' + event.inputType">
<input type="password" value="fixture-only" aria-label="Fixture password">
<script>addEventListener('scroll', () => document.title = 'Scrolled ' + Math.round(scrollY))</script>`,
      { headers });
    }
  });
  let plane: Awaited<ReturnType<typeof createStandaloneControlPlaneAsync>> | undefined;

  try {
    plane = await createStandaloneControlPlaneAsync({
      runtime: "chromium",
      hostname: "127.0.0.1",
      port: 0,
      authToken: token,
      chromeBinary: executablePath!,
      userDataRoot: join(root, "profiles"),
      noSandbox: true,
      startupTimeoutMs: 15_000
    });
    const worker = plane;
    const viewerUrl = new URL("/viewer/command", worker.commandUrl);
    const headers = { authorization: "Bearer " + token, "content-type": "application/json" };
    const command = async (
      method: string,
      params: Record<string, unknown> = {},
      overrides: Partial<CommandEnvelope> = {},
      url = viewerUrl
    ): Promise<Receipt> => {
      const response = await fetch(url, {
        method: "POST",
        headers,
        body: JSON.stringify({
          protocolVersion: "v1", requestId: crypto.randomUUID(), method, params,
          spaceId: worker.spaceId, pageId: worker.pageId, expectedEpoch: worker.epoch,
          expectedRuntimeGeneration: worker.runtimeGeneration,
          deadlineMs: Date.now() + 5_000, ...overrides
        } satisfies CommandEnvelope)
      });
      return await response.json() as Receipt;
    };
    const observe = async (predicate: (state: ViewerState) => boolean): Promise<ViewerState> => {
      const deadline = Date.now() + 5_000;
      let latest: unknown;
      for (;;) {
        const receipt = await command("page.viewer_state");
        latest = receipt.result ?? receipt.errorCode;
        if (receipt.status === "applied" && predicate(receipt.result as ViewerState)) {
          return receipt.result as ViewerState;
        }
        if (Date.now() >= deadline) {
          throw new Error("Viewer state did not reach expectation: " + JSON.stringify(latest));
        }
        await Bun.sleep(30);
      }
    };
    const effect = (state: ViewerState, method: string, params: Record<string, unknown>) =>
      command(method, { ...params, surfaceRevision: state.surfaceRevision }, {
        expectedDocumentGeneration: state.documentGeneration
      });

    const initial = await observe((state) => !state.loading);
    expect(initial.canControl).toBe(true);
    expect(initial.url).toBe("about:blank");
    expect((await effect(initial, "page.viewer_navigate", { action: "goto", url: "file:///private" }))
      .errorCode).toBe("INVALID_ARGUMENT");
    const firstUrl = site.url.href;
    const secondUrl = new URL("/second", site.url).href;
    expect((await effect(initial, "page.viewer_navigate", { action: "goto", url: firstUrl }))
      .status).toBe("applied");
    // Chromium can publish the committed URL before the target title update.
    const first = await observe((state) => state.url === firstUrl && !state.loading && state.title === "First tab");
    expect(first.canGoBack).toBe(true);
    expect(first.surfaceRevision).toBeGreaterThan(initial.surfaceRevision);
    expect((await effect(initial, "page.viewer_input", { type: "text", text: "stale" }))
      .errorCode).toBe("REF_STALE");

    expect((await effect(first, "page.viewer_input", {
      type: "click", x: 40 / first.viewportWidth, y: 30 / first.viewportHeight
    })).status).toBe("applied");
    expect((await effect(first, "page.viewer_input", { type: "text", text: "Cloud" }))
      .status).toBe("applied");
    await observe((state) => state.title === "Typed Cloud:insertText");
    expect((await effect(first, "page.viewer_input", {
      type: "select", x: 24 / first.viewportWidth, y: 38 / first.viewportHeight,
      endX: 150 / first.viewportWidth, endY: 38 / first.viewportHeight
    })).status).toBe("applied");
    expect(await effect(first, "page.viewer_clipboard", { operation: "copy" }))
      .toMatchObject({ status: "applied", result: { text: "Cloud" } });
    expect((await effect(first, "page.viewer_clipboard", { operation: "paste", text: "Local paste" }))
      .status).toBe("applied");
    await observe((state) => state.title === "Typed Local paste:insertText");
    expect((await effect(first, "page.viewer_input", {
      type: "click", x: 40 / first.viewportWidth, y: 100 / first.viewportHeight
    })).status).toBe("applied");
    expect((await effect(first, "page.viewer_clipboard", { operation: "copy" })).errorCode)
      .toBe("NOT_AUTHORIZED");
    expect((await effect(first, "page.viewer_clipboard", { operation: "paste", text: "not applied" })).errorCode)
      .toBe("NOT_AUTHORIZED");
    expect((await effect(first, "page.viewer_clipboard", { operation: "paste", text: "x".repeat(16_385) })).errorCode)
      .toBe("INVALID_ARGUMENT");
    expect((await effect(first, "page.viewer_input", {
      type: "scroll", x: 0.5, y: 0.5, deltaX: 0, deltaY: 620
    })).status).toBe("applied");
    await observe((state) => /^Scrolled [1-9]/.test(state.title));

    expect((await effect(first, "page.viewer_resize", { width: 700, height: 510 })).status)
      .toBe("applied");
    const resized = await observe((state) => state.surfaceRevision > first.surfaceRevision);
    expect(resized.viewportWidth).toBeGreaterThanOrEqual(680);
    expect(resized.viewportWidth).toBeLessThanOrEqual(700);
    expect(resized.viewportHeight).toBe(510);
    expect((await effect(first, "page.viewer_input", { type: "click", x: 0.5, y: 0.5 }))
      .errorCode).toBe("REF_STALE");

    expect((await effect(resized, "page.viewer_navigate", { action: "goto", url: secondUrl }))
      .status).toBe("applied");
    const second = await observe((state) => state.url === secondUrl && !state.loading && state.title === "Second 1");
    expect((await effect(second, "page.viewer_navigate", { action: "back" })).status).toBe("applied");
    const back = await observe((state) => state.url === firstUrl && !state.loading);
    expect(back.canGoForward).toBe(true);
    expect((await effect(back, "page.viewer_navigate", { action: "forward" })).status).toBe("applied");
    const forward = await observe((state) => state.url === secondUrl && !state.loading);
    const beforeReload = secondLoads;
    expect((await effect(forward, "page.viewer_navigate", { action: "reload" })).status).toBe("applied");
    expect((await observe((state) => state.title === `Second ${beforeReload + 1}` && !state.loading))
      .documentGeneration).toBeGreaterThan(forward.documentGeneration);

    expect((await command("page.viewer_state", {}, { expectedEpoch: worker.epoch + 1 }))
      .errorCode).toBe("LEASE_STALE");
    expect((await command("page.viewer_state", {}, { pageId: "foreign-page" }))
      .errorCode).toBe("INVALID_ARGUMENT");
  } finally {
    await plane?.stop();
    await site.stop(true);
    await rm(root, { recursive: true, force: true });
  }
}, 35_000);
