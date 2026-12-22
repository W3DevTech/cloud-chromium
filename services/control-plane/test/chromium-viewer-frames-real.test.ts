import { afterAll, beforeAll, describe, expect, test } from "bun:test";
import { documentJpegSize } from "../src/viewer-frame-scope";
import { html, viewerWorker } from "./fixtures/viewer-v2";

const enabled = process.env.CLOUD_CHROME_TEST_CHROME_BINARY !== undefined;

describe.skipIf(!enabled)("viewer v2 sizes and frames with real Chromium", () => {
  let world: Awaited<ReturnType<typeof viewerWorker>>;
  let release: () => void = () => {};
  const gate = new Promise<void>((resolve) => { release = resolve; });

  beforeAll(async () => {
    world = await viewerWorker(async (url) => {
      if (url.pathname === "/slow-image") {
        await gate;
        return new Response("", { status: 404 });
      }
      const loading = url.pathname === "/loading" ? `<img src="/slow-image">` : "";
      return html(`<title>frames</title><style>body{margin:0;height:4000px;background:linear-gradient(#c00,#00c)}</style>
<h1>Frames</h1>${loading}`);
    });
  }, 40_000);
  afterAll(async () => {
    release();
    await world.stop();
  }, 30_000);

  async function watch() {
    const session = await world.post(world.worker.viewerSessionUrl, "page.stream",
      { frameProtocol: "document-jpeg-v1" }, world.first.pageId) as unknown as { ticket: string };
    const frames: Array<{ generation: number; revision: number; width: number; height: number; bytes: number; at: number }> = [];
    const socket = new WebSocket(world.worker.viewerWebSocketUrl, "cloud-chrome.viewer." + session.ticket);
    socket.binaryType = "arraybuffer";
    socket.addEventListener("message", (event) => {
      if (!(event.data instanceof ArrayBuffer)) return;
      const header = new DataView(event.data);
      const jpeg = new Uint8Array(event.data, 12);
      frames.push({
        generation: header.getUint32(4), revision: header.getUint32(8),
        ...documentJpegSize(jpeg)!, bytes: jpeg.byteLength, at: performance.now()
      });
    });
    const until = async (matches: () => boolean) => {
      const deadline = Date.now() + 10_000;
      while (!matches()) {
        if (Date.now() > deadline) throw new Error("no matching frame: " + JSON.stringify(frames.slice(-5)));
        await Bun.sleep(30);
      }
    };
    return { frames, until, close: () => socket.close() };
  }
  const resize = async (width: number, height: number, deviceScaleFactor: number) => {
    const receipt = await world.first.viewer("page.viewer_resize", { width, height, deviceScaleFactor });
    expect(receipt.status).toBe("applied");
    return receipt.result as { deviceScaleFactor: number; viewportRevision: number };
  };

  test("takes sizes up to 3840x2160 and lowers the scale past 9.2 million pixels", async () => {
    await world.first.goto("/");
    expect((await resize(240, 160, 2)).deviceScaleFactor).toBe(2);
    expect((await resize(3840, 2160, 2)).deviceScaleFactor).toBe(1.05);
    expect((await resize(1920, 1200, 2)).deviceScaleFactor).toBe(1.99);
    for (const [width, height, scale] of [[239, 600, 1], [3841, 600, 1], [800, 2161, 1], [800, 600, 3]] as const) {
      expect(await world.first.viewer("page.viewer_resize", { width, height, deviceScaleFactor: scale }))
        .toMatchObject({ errorCode: "INVALID_ARGUMENT" });
    }
  }, 60_000);

  test("sends 1x frames, and at 2x a sharp frame once the page is still", async () => {
    await world.first.goto("/");
    await resize(800, 600, 1);
    const viewer = await watch();
    try {
      await viewer.until(() => viewer.frames.some((frame) => frame.width === 800 && frame.height === 600));
      await Bun.sleep(1_000);
      const settled = viewer.frames.length;
      await Bun.sleep(1_000);
      // A still page is not sent again.
      expect(viewer.frames.length).toBe(settled);

      await resize(800, 600, 2);
      await viewer.until(() => viewer.frames.at(-1)?.width === 1600 && viewer.frames.at(-1)?.height === 1200);
      await Bun.sleep(600);
      viewer.frames.length = 0;
      await world.evaluate(`window.moving = setInterval(() => {
        document.querySelector('h1').textContent = 'Frames ' + performance.now();
      }, 50)`);
      // While the page moves it is sent at 1x, and at full scale once it stops.
      await viewer.until(() => viewer.frames.filter((frame) => frame.width === 800 && frame.height === 600).length >= 2);
      await world.evaluate("clearInterval(window.moving)");
      await viewer.until(() => viewer.frames.at(-1)?.width === 1600);
      await Bun.sleep(1_500);
      expect(viewer.frames.at(-1)!.width).toBe(1600);
      const still = viewer.frames.length;
      await Bun.sleep(1_000);
      expect(viewer.frames.length).toBe(still);
    } finally {
      viewer.close();
    }
  }, 60_000);

  test("sends frames of the new document before it has finished loading", async () => {
    await world.first.goto("/");
    await resize(800, 600, 1);
    const viewer = await watch();
    try {
      await world.first.viewer("page.viewer_navigate", { action: "goto", url: new URL("/loading", world.site.url).href });
      const state = await world.first.until((value) => value.loading && value.url.endsWith("/loading"));
      await viewer.until(() => viewer.frames.some((frame) => frame.generation === state.documentGeneration));
      expect((await world.first.state()).loading).toBe(true);
    } finally {
      viewer.close();
    }
  }, 60_000);
});
