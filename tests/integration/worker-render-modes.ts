import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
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
const glyphWidth = 320;
const glyphHeight = 40;
let sourceGlyphs: Uint8Array | undefined;

function compareGlyphs(jpeg: Uint8Array, source: Uint8Array) {
  const decoded = Bun.spawnSync(["ffmpeg", "-v", "error", "-threads", "1",
    "-i", "pipe:0", "-vf", `crop=${glyphWidth}:${glyphHeight}:0:0`,
    "-frames:v", "1", "-threads", "1", "-pix_fmt", "gray", "-f", "rawvideo", "pipe:1"],
    { stdin: jpeg, stdout: "pipe", stderr: "pipe", timeout: 10_000 });
  assert.equal(decoded.exitCode, 0, "Could not decode the worker text sample");
  assert.equal(decoded.stdout.length, source.length);
  let referenceInk = 0, decodedInk = 0, matchingInk = 0;
  for (let i = 0; i < source.length; i++) {
    const expected = source[i]! < 128;
    const visible = decoded.stdout[i]! < 128;
    if (expected) referenceInk++;
    if (visible) decodedInk++;
    if (expected && visible) matchingInk++;
  }
  assert(referenceInk > 200 && decodedInk > 0, "Missing reference or decoded glyphs");
  const precision = matchingInk / decodedInk;
  const recall = matchingInk / referenceInk;
  assert(precision >= 0.95 && recall >= 0.95, "Worker JPEG changed the fixture glyphs");
  return { referenceInk, decodedInk, matchingInk, precision, recall };
}

const fixture = Bun.serve({ hostname: "127.0.0.1", port: 0, async fetch(request) {
  if (new URL(request.url).pathname === "/glyphs" && request.method === "POST") {
    const pixels = new Uint8Array(await request.arrayBuffer());
    if (pixels.length !== glyphWidth * glyphHeight) return new Response(null, { status: 400 });
    sourceGlyphs = pixels;
    return new Response(null, { status: 204 });
  }
  return new Response(`<!doctype html><meta charset=utf-8><title>Frame comparison fixture</title>
  <style>body{margin:0}canvas{display:block}</style>
  <canvas id="glyphs" width=${glyphWidth} height=${glyphHeight}></canvas>
  <h1>Chromium rendering comparison</h1><canvas id="motion" width=480 height=160></canvas>
  <script>const text=document.querySelector('#glyphs').getContext('2d');
  text.fillStyle='white';text.fillRect(0,0,${glyphWidth},${glyphHeight});text.fillStyle='black';
  text.font='12px monospace';text.fillText('Il1O0 / [] {} 0123456789 small text',2,14);
  text.font='16px sans-serif';text.fillText('Cloud Chromium AaBb 0123456789',2,35);
  const rgba=text.getImageData(0,0,${glyphWidth},${glyphHeight}).data;
  const luma=Uint8Array.from({length:rgba.length/4},(_,i)=>rgba[i*4]);
  fetch('/glyphs',{method:'POST',body:luma});
  const ctx=document.querySelector('#motion').getContext('2d');
  function paint(t){ctx.clearRect(0,0,480,160);ctx.fillStyle='navy';
  ctx.fillRect(Math.floor(t/8)%440,40,40,40);requestAnimationFrame(paint)}requestAnimationFrame(paint)</script>`,
  { headers: { "content-type": "text/html", "cache-control": "no-store" } });
} });
const root = await mkdtemp(join(tmpdir(), "cloud-chromium-render-modes-"));
try {
  const pidFile = join(root, "control-plane.pid");
  await writeFile(pidFile, String(process.pid) + "\n");
  for (const headless of [true, false]) {
    sourceGlyphs = undefined;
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
      let lastJpeg: Uint8Array | undefined;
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
            lastJpeg = jpeg;
            times.push(performance.now());
            sizes.push(packet.byteLength);
            distinct.add(createHash("sha256").update(jpeg).digest("hex"));
            if (times.length === 12) { clearTimeout(timer); resolve(); }
          } catch (error) { clearTimeout(timer); reject(error); }
        };
      });
      assert(distinct.size > 1, "The animated fixture produced no visible change");
      assert(lastJpeg && sourceGlyphs, "Missing worker image or text fixture reference");
      const sample = Bun.spawnSync(["bash", join(import.meta.dir, "../../infra/ci/worker-resource-sample.sh"), pidFile],
        { stdout: "pipe", stderr: "inherit" });
      assert.equal(sample.exitCode, 0, "Could not read the rendering worker's process statistics");
      const [, processes, rss, , , , cpu] = sample.stdout.toString().trim().split("\t");
      const workerResources = { processes: Number(processes), sumRssKiB: Number(rss), sumCpuSeconds: Number(cpu) };
      assert(Object.values(workerResources).every(value => Number.isFinite(value) && value > 0),
        "No active Chromium worker resource sample was recorded");
      const sandbox = Bun.spawnSync(["python3", join(import.meta.dir, "../../infra/ci/chromium-renderer-sandbox.py"),
        join(root, headless ? "headless" : "headful")],
        { stdout: "pipe", stderr: "inherit", timeout: 10_000 });
      assert.equal(sandbox.exitCode, 0, "Could not verify Chromium renderer kernel sandbox state");
      const rendererSandbox = JSON.parse(sandbox.stdout.toString());
      const textGlyphs = compareGlyphs(lastJpeg, sourceGlyphs);
      const steadyMs = times.at(-1)! - times[0]!;
      const steadyBytes = sizes.slice(1).reduce((a, b) => a + b, 0);
      console.log(JSON.stringify({ mode: headless ? "headless" : "headful-xvfb", startupMs, rendererSandbox,
        width: 800, height: 600, textGlyphs, workerResources, firstFrameMs: Math.round(times[0]! - start), packets: times.length,
        distinctImages: distinct.size, steadyIntervalMs: Math.round(steadyMs),
        steadyFramesPerSecond: Number(((times.length - 1) * 1000 / steadyMs).toFixed(2)),
        steadyPayloadKbitPerSecond: Number((steadyBytes * 8 / steadyMs).toFixed(2)) }));
    } finally { socket?.close(); await plane.stop(); }
  }
} finally { await fixture.stop(true); await rm(root, { recursive: true, force: true }); }
