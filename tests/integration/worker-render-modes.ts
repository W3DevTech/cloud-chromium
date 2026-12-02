import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { createStandaloneControlPlaneAsync } from "../../services/control-plane/src/standalone-server";
import { DOCUMENT_JPEG_PROTOCOL, documentJpegSize } from "../../services/control-plane/src/viewer-frame-scope";

// Run on Linux inside a disposable X display so both modes share the host and fixture.
const chrome = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
assert(chrome && process.platform === "linux" && process.env.DISPLAY, "Supply the Linux fork and an Xvfb display");
// A fixed endpoint lets a disposable network namespace shape only viewer traffic.
const controlPort = Number(process.env.CLOUD_CHROME_TEST_RENDER_CONTROL_PORT ?? 0);
assert(Number.isInteger(controlPort) && controlPort >= 0 && controlPort <= 65535, "Invalid render-test control port");
const fixture = Bun.serve({ hostname: "127.0.0.1", port: 0, fetch() {
  return new Response(`<!doctype html><meta charset=utf-8><title>Frame comparison fixture</title>
  <h1>Chromium rendering comparison</h1><canvas width=480 height=160></canvas>
  <script>const ctx=document.querySelector('canvas').getContext('2d');
  function paint(t){ctx.clearRect(0,0,480,160);ctx.fillStyle='navy';
  ctx.fillRect(Math.floor(t/8)%440,40,40,40);requestAnimationFrame(paint)}requestAnimationFrame(paint)</script>`,
  { headers: { "content-type": "text/html", "cache-control": "no-store" } });
} });
const root = await mkdtemp(join(tmpdir(), "cloud-chromium-render-modes-"));
try {
  for (const headless of [true, false]) {
    const launch = performance.now();
    const plane = await createStandaloneControlPlaneAsync({
      runtime: "chromium", hostname: "127.0.0.1", port: controlPort, authToken: crypto.randomUUID(),
      chromeBinary: chrome, userDataRoot: join(root, headless ? "headless" : "headful"),
      noSandbox: process.getuid?.() === 0, headless
    });
    let socket: WebSocket | undefined;
    try {
      const startupMs = Math.round(performance.now() - launch);
      async function post(path: string, method: string, params: object, document?: number) {
        const response = await fetch(new URL(path, plane.commandUrl), {
          method: "POST", headers: { authorization: "Bearer " + plane.authToken, "content-type": "application/json" },
          body: JSON.stringify({ protocolVersion: "v1", requestId: crypto.randomUUID(), method, params,
            spaceId: plane.spaceId, pageId: plane.pageId, expectedRuntimeGeneration: plane.runtimeGeneration,
            expectedEpoch: plane.epoch, expectedDocumentGeneration: document, deadlineMs: Date.now() + 10_000 })
        });
        assert(response.ok, method + " HTTP " + response.status);
        return response.json();
      }
      const navigate = await post(plane.commandUrl.pathname, "page.goto", { url: fixture.url.href });
      assert.equal(navigate.status, "applied");
      const state = await post("/viewer/command", "page.viewer_state", {});
      assert.equal(state.status, "applied");
      assert.equal(state.result.url, fixture.url.href);
      const resize = await post("/viewer/command", "page.viewer_resize",
        { width: 800, height: 600, surfaceRevision: state.result.surfaceRevision }, state.result.documentGeneration);
      assert.equal(resize.status, "applied");
      const start = performance.now();
      const session = await post("/viewer/session", "page.stream", { frameProtocol: DOCUMENT_JPEG_PROTOCOL });
      assert.equal(session.frameProtocol, DOCUMENT_JPEG_PROTOCOL);
      socket = new WebSocket(plane.viewerWebSocketUrl, "cloud-chrome.viewer." + session.ticket);
      socket.binaryType = "arraybuffer";
      const times: number[] = [];
      const sizes: number[] = [];
      const distinct = new Set<string>();
      await new Promise<void>((resolve, reject) => {
        const timer = setTimeout(() => reject(new Error("Timed out receiving generation-tagged frames")), 20_000);
        socket!.onerror = () => { clearTimeout(timer); reject(new Error("Viewer socket failed")); };
        socket!.onmessage = event => {
          if (!(event.data instanceof ArrayBuffer) || times.length >= 12) return;
          try {
            const packet = new Uint8Array(event.data);
            assert.equal(new DataView(event.data).getUint32(0), 0x43434631);
            const jpeg = packet.subarray(12);
            assert.deepEqual(documentJpegSize(jpeg), { width: 800, height: 600 });
            times.push(performance.now());
            sizes.push(packet.byteLength);
            distinct.add(createHash("sha256").update(jpeg).digest("hex"));
            if (times.length === 12) { clearTimeout(timer); resolve(); }
          } catch (error) { clearTimeout(timer); reject(error); }
        };
      });
      assert(distinct.size > 1, "The animated fixture produced no visible change");
      const steadyMs = times.at(-1)! - times[0]!;
      const steadyBytes = sizes.slice(1).reduce((a, b) => a + b, 0);
      console.log(JSON.stringify({ mode: headless ? "headless" : "headful-xvfb", startupMs,
        width: 800, height: 600, firstFrameMs: Math.round(times[0]! - start), packets: times.length,
        distinctImages: distinct.size, steadyIntervalMs: Math.round(steadyMs),
        steadyFramesPerSecond: Number(((times.length - 1) * 1000 / steadyMs).toFixed(2)),
        steadyPayloadKbitPerSecond: Number((steadyBytes * 8 / steadyMs).toFixed(2)) }));
    } finally { socket?.close(); await plane.stop(); }
  }
} finally { await fixture.stop(true); await rm(root, { recursive: true, force: true }); }
