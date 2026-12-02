import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { expect, test } from "bun:test";
import type { CommandEnvelope, Receipt } from "@cloud-chrome/contracts";
import { createStandaloneControlPlaneAsync } from "../src/standalone-server";
import { ViewerFrameSamplers } from "../src/viewer-frame-scope";

interface Scope {
  documentGeneration: number;
  surfaceRevision: number;
}

interface ViewerState extends Scope {
  title: string;
  loading: boolean;
  viewportWidth: number;
  viewportHeight: number;
}

interface ScopedFrame extends Scope {
  jpeg: Uint8Array;
}

const executablePath = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;

test("viewer refresh starts its capture before the effect receipt can return", async () => {
  const samplers = new ViewerFrameSamplers();
  let started = false;
  const stream = samplers.open("page", async () => {
    started = true;
    return new Uint8Array([0xff, 0xd8, 0xff, 0xd9]);
  });
  const reader = stream.getReader();
  try {
    samplers.refresh("page");
    expect(started).toBe(true);
  } finally {
    await reader.cancel();
    samplers.stop();
  }
});

test("accepted page effects refresh an active viewer sample without waiting for cadence", async () => {
  const samplers = new ViewerFrameSamplers();
  let releaseFirst!: () => void;
  let markSecondStarted!: () => void;
  let markFirstStarted!: () => void;
  const firstStarted = new Promise<void>((resolve) => { markFirstStarted = resolve; });
  const secondStarted = new Promise<void>((resolve) => { markSecondStarted = resolve; });
  const firstCapture = new Promise<void>((resolve) => { releaseFirst = resolve; });
  let captures = 0;
  const stream = samplers.open("page", async () => {
    captures++;
    if (captures === 1) {
      markFirstStarted();
      await firstCapture;
    } else if (captures === 2) {
      markSecondStarted();
    }
    return new Uint8Array([0xff, 0xd8, 0xff, 0xd9]);
  });
  const reader = stream.getReader();
  try {
    const firstRead = reader.read();
    await firstStarted;
    samplers.refresh("page");
    releaseFirst();
    await firstRead;
    await Promise.race([
      secondStarted,
      new Promise<never>((_, reject) => setTimeout(
        () => reject(new Error("viewer refresh waited for the normal frame cadence")), 100
      ))
    ]);
    expect(captures).toBeGreaterThanOrEqual(2);
  } finally {
    await reader.cancel();
    samplers.stop();
  }
});

test.skipIf(!executablePath)("tagged viewer JPEGs follow real document and viewport changes", async () => {
  const root = await mkdtemp(join(tmpdir(), "cloud-chrome-frame-scope-"));
  const site = Bun.serve({
    hostname: "127.0.0.1",
    port: 0,
    fetch(request) {
      const path = new URL(request.url).pathname;
      const title = path === "/b" ? "blue" : path === "/other" ? "green" : "red";
      return new Response(
        `<!doctype html><title>${title}</title>
        <style>html {background: ${title};} body {margin: 0; height: 100vh;}</style>
        <body onclick="document.title = '${title} clicked'"></body>`,
        { headers: { "content-type": "text/html", "cache-control": "no-store" } }
      );
    }
  });
  let plane: Awaited<ReturnType<typeof createStandaloneControlPlaneAsync>> | undefined;
  let socket: WebSocket | undefined;
  try {
    const token = crypto.randomUUID();
    const worker = await createStandaloneControlPlaneAsync({
      runtime: "chromium",
      hostname: "127.0.0.1",
      port: 0,
      authToken: token,
      chromeBinary: executablePath!,
      userDataRoot: join(root, "profiles"),
      noSandbox: true,
      startupTimeoutMs: 15_000
    });
    plane = worker;
    const viewerCommandUrl = new URL("/viewer/command", worker.commandUrl);
    const send = (url: URL, method: string, params: unknown = {}, scope?: Scope) => fetch(url, {
      method: "POST",
      headers: { authorization: "Bearer " + token, "content-type": "application/json" },
      body: JSON.stringify({
        protocolVersion: "v1",
        requestId: crypto.randomUUID(),
        spaceId: worker.spaceId,
        pageId: worker.pageId,
        expectedEpoch: worker.epoch,
        expectedRuntimeGeneration: worker.runtimeGeneration,
        method, params,
        deadlineMs: Date.now() + 7_000,
        ...(scope === undefined ? {} : { expectedDocumentGeneration: scope.documentGeneration })
      } satisfies CommandEnvelope)
    });
    const receipt = async (method: string, params: Record<string, unknown> = {}, scope?: Scope): Promise<Receipt> =>
      (await send(viewerCommandUrl, method, scope === undefined ? params :
        { ...params, surfaceRevision: scope.surfaceRevision }, scope)).json();
    const observe = async (matches: (state: ViewerState) => boolean): Promise<ViewerState> => {
      const until = Date.now() + 6_000;
      do {
        const current = await receipt("page.viewer_state");
        const state = current.result as ViewerState;
        if (current.status === "applied" && !state.loading && matches(state)) {
          return state;
        }
        await Bun.sleep(40);
      } while (Date.now() < until);
      throw new Error("Viewer metadata did not settle");
    };
    const url = (path: string) => new URL(path, site.url).href;
    expect(await (await send(worker.commandUrl, "page.goto", { url: url("/a") })).json())
      .toMatchObject({ status: "applied" });
    const red = await observe((state) => state.title === "red");

    const other = await (await send(worker.commandUrl, "pages.create", { url: url("/other") })).json();
    expect(other.status).toBe("applied");
    const selected = async () => (await (await send(worker.commandUrl, "pages.list", {})).json()).result.activePageId;
    const foreground = await selected();
    expect(typeof foreground).toBe("string");
    expect(foreground).not.toBe(worker.pageId);
    expect((await send(worker.viewerSessionUrl, "page.stream", { frameProtocol: "unknown" })).status).toBe(400);
    const offered = await send(worker.viewerSessionUrl, "page.stream", { frameProtocol: "document-jpeg-v1" });
    expect(offered.status).toBe(201);
    const session = await offered.json() as { frameProtocol: string; ticket: string };
    expect(session.frameProtocol).toBe("document-jpeg-v1");
    socket = new WebSocket(worker.viewerWebSocketUrl, "cloud-chrome.viewer." + session.ticket);
    socket.binaryType = "arraybuffer";
    let newest: ScopedFrame | undefined;
    socket.addEventListener("message", (event) => {
      if (!(event.data instanceof ArrayBuffer)) return;
      const header = new DataView(event.data);
      if (header.byteLength >= 16 && header.getUint32(0) === 0x43434631) {
        newest = {
          documentGeneration: header.getUint32(4),
          surfaceRevision: header.getUint32(8),
          jpeg: new Uint8Array(event.data, 12)
        };
      }
    });
    const displayed = async (state: Scope): Promise<ScopedFrame> => {
      const until = Date.now() + 6_000;
      do {
        if (newest?.documentGeneration === state.documentGeneration &&
            newest.surfaceRevision === state.surfaceRevision) return newest;
        await Bun.sleep(30);
      } while (Date.now() < until);
      throw new Error("No scoped JPEG matched the latest viewer metadata");
    };
    const redFrame = await displayed(red);
    expect(await selected()).toBe(foreground);
    const redRgb = meanRgb(redFrame.jpeg);
    expect(redRgb[0]).toBeGreaterThan(redRgb[2]! + 100);

    expect((await receipt("page.viewer_navigate", { action: "goto", url: url("/b") }, redFrame)).status)
      .toBe("applied");
    const blue = await observe((state) => state.title === "blue");
    expect(blue.documentGeneration).toBeGreaterThan(redFrame.documentGeneration);
    const click = { type: "click", x: 0.5, y: 0.5 };
    expect(await receipt("page.viewer_input", click, redFrame))
      .toMatchObject({ status: "failed", errorCode: "REF_STALE" });
    const blueFrame = await displayed(blue);
    const blueRgb = meanRgb(blueFrame.jpeg);
    expect(blueRgb[2]).toBeGreaterThan(blueRgb[0]! + 100);

    expect(await selected()).toBe(foreground);
    expect((await (await send(worker.commandUrl, "page.activate", {})).json()).status).toBe("applied");
    expect((await receipt("page.viewer_resize", { width: 620, height: 430 }, blueFrame)).status)
      .toBe("applied");
    const resized = await observe((state) => state.viewportWidth === 620 && state.viewportHeight === 430);
    expect(resized.documentGeneration).toBe(blueFrame.documentGeneration);
    expect(resized.surfaceRevision).toBeGreaterThan(blueFrame.surfaceRevision);
    expect(await receipt("page.viewer_input", click, blueFrame))
      .toMatchObject({ status: "failed", errorCode: "REF_STALE" });
    const resizedFrame = await displayed(resized);
    expect(jpegSize(resizedFrame.jpeg)).toEqual([620, 430]);
    expect((await receipt("page.viewer_input", click, resizedFrame)).status).toBe("applied");
    expect((await observe((state) => state.title === "blue clicked")).title).toBe("blue clicked");
  } finally {
    socket?.close();
    await plane?.stop();
    site.stop(true);
    await rm(root, { recursive: true, force: true });
  }
}, 60_000);

function meanRgb(jpeg: Uint8Array): Uint8Array {
  const result = Bun.spawnSync(["ffmpeg", "-v", "error", "-threads", "1",
    "-filter_threads", "1", "-f", "mjpeg", "-i", "pipe:0", "-vf", "scale=1:1",
    "-frames:v", "1", "-pix_fmt", "rgb24", "-f", "rawvideo", "pipe:1"], {
    stdin: jpeg, stdout: "pipe", stderr: "pipe", timeout: 3_000
  });
  if (!result.success || result.stdout.length !== 3) {
    throw new Error("Cannot decode scoped viewer JPEG");
  }
  return result.stdout;
}

function jpegSize(jpeg: Uint8Array): number[] {
  const result = Bun.spawnSync(["ffprobe", "-v", "error", "-f", "mjpeg", "-i", "pipe:0",
    "-show_entries", "stream=width,height", "-of", "csv=p=0"], {
    stdin: jpeg, stdout: "pipe", stderr: "pipe", timeout: 3_000
  });
  if (!result.success) {
    throw new Error("Cannot derive scoped JPEG dimensions");
  }
  return result.stdout.toString().trim().split(",").map(Number);
}
