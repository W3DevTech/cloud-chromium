/** Worker page for the registered viewer's trusted input and frame acceptance test. */
export const nativeViewerFixtureHtml = `<!doctype html>
<meta charset="utf-8">
<title>Native login fixture</title>
<style>
  body { margin: 0; height: 100vh; display: grid; place-items: center; background: rgb(32, 54, 180); }
  body::after { content: ""; position: absolute; top: 180vh; width: 1px; height: 1px; }
  body.edited { background: rgb(32, 180, 54); }
  input { box-sizing: border-box; width: 65vw; height: 32vh; padding: 10px; }
  #copy-source { position: fixed; top: 72px; left: 32px; box-sizing: border-box; width: 180px; height: 36px;
    padding: 0; border: 0; background: transparent; color: black; font: 28px/36px monospace; user-select: text; }
  #paste-field { position: fixed; left: 16px; top: calc(50vh - 18px); box-sizing: border-box; width: min(240px, calc(45vw - 16px)); height: 36px; }
  #remote-upload, #download { position: absolute; left: 20px; display: block; width: 240px; height: 40px; }
  #remote-upload { top: 24px; }
  #download { top: 122px; width: 96px; }
</style>
<input aria-label="Fixture text" autocomplete="off">
<input id="copy-source" aria-label="Remote text for copy" value="COPYME" readonly>
<input id="paste-field" aria-label="Fresh paste target" autocomplete="off">
<input id="remote-upload" aria-label="Remote file upload" type="file">
<a id="download" href="/download" download="fixture.bin">Download file</a>
<script>
  let scrolled = false;
  window.nativeClickCount = 0;
  window.pageClipboardEvents = {copy: 0, paste: 0};
  document.addEventListener("click", event => {
    if (event.isTrusted) window.nativeClickCount++;
  });
  document.addEventListener("copy", () => {
    window.pageClipboardEvents.copy++;
    fetch("/clipboard-events", {method: "POST", body: "copy"});
  });
  document.addEventListener("paste", () => {
    window.pageClipboardEvents.paste++;
    fetch("/clipboard-events", {method: "POST", body: "paste"});
  });
  const copySource = document.querySelector("#copy-source");
  const reportRemoteSelection = selection => {
    if (!selection) return;
    document.title = "Selected " + selection;
    fetch("/clipboard-events", {method: "POST", body: "selection:" + encodeURIComponent(selection)});
  };
  copySource.addEventListener("select", () => {
    reportRemoteSelection(copySource.value.slice(copySource.selectionStart, copySource.selectionEnd));
  });
  document.addEventListener("selectionchange", () => reportRemoteSelection(getSelection()?.toString()));
  addEventListener("load", () => fetch("/clipboard-events", {method: "POST", body: "ready"}));
  addEventListener("scroll", event => {
    scrolled = true;
    document.title = scrollY > 0 ? "Scrolled fixture [trusted " + event.isTrusted + "]" :
      "Scroll restored [trusted " + event.isTrusted + "] viewport " + innerWidth + " × " + innerHeight;
  });
  addEventListener("resize", event => {
    if (scrolled) document.title = "Resized " + innerWidth + " × " + innerHeight +
      " [trusted " + event.isTrusted + "]" +
      " content " + document.documentElement.clientWidth + " × " + document.documentElement.clientHeight;
  });
  addEventListener("pageshow", event => {
    if (event.persisted) document.title = "Native login fixture";
  });
  const field = document.querySelector("input");
  copySource.addEventListener("click", event => {
    document.title = "Copy source clicked [trusted " + event.isTrusted + "]";
  });
  field.onfocus = event => { document.title = "Fixture field focused [trusted " + event.isTrusted + "]"; };
  field.oninput = event => {
    document.title = "Typed " + field.value + " [trusted " + event.isTrusted + "]";
    const sample = /v(\\d+)x\\d{3}z{1,2}$/.exec(field.value);
    document.body.classList.toggle("edited", sample ? Number(sample[1]) % 2 === 0 : true);
  };
  const pasteField = document.querySelector("#paste-field");
  pasteField.onfocus = event => { document.title = "Paste field focused [trusted " + event.isTrusted + "]"; };
  pasteField.oninput = event => {
    document.title = "Pasted " + pasteField.value + " [trusted " + event.isTrusted + "]";
  };
  document.querySelector("#remote-upload").onchange = async (event) => {
    await fetch("/received", {method: "POST", body: event.target.files[0]});
    document.title = "Uploaded";
  };
</script>`;

export const nativeViewerGlyphFixtureHtml = `<!doctype html>
<meta charset="utf-8">
<title>R1 glyph fixture</title>
<style>html,body{margin:0;width:100%;height:100%;overflow:hidden;background:white}
  #glyph-test{position:fixed;top:0;left:0;width:321px;height:48px;display:block}</style>
<canvas id="glyph-test" width="321" height="48"></canvas>
<script>
  const glyphRun = "__GLYPH_RUN_ID__";
  if (/^[0-9a-f-]{36}$/.test(glyphRun)) {
    const canvas = document.querySelector("#glyph-test");
    const context = canvas.getContext("2d", {willReadFrequently: true});
    context.fillStyle = "white";
    context.fillRect(0, 0, canvas.width, canvas.height);
    context.fillStyle = "black";
    context.textBaseline = "alphabetic";
    context.font = "12px monospace";
    context.fillText("Il1O0 / [] {} 0123456789 " + glyphRun.slice(0, 6), 2, 14);
    context.font = "16px sans-serif";
    context.fillText("Cloud Chromium AaBb 0123456789 " + glyphRun.slice(6, 12), 2, 35);
    const nonce = glyphRun.replaceAll("-", "").slice(0, 8);
    for (let index = 0; index < 32; index++) {
      const nibble = Number.parseInt(nonce[Math.floor(index / 4)], 16);
      const bit = (nibble >> (3 - index % 4)) & 1;
      context.fillStyle = bit ? "white" : "black";
      context.fillRect(index * 4, 40, 4, 8);
    }
    const rgba = context.getImageData(0, 0, 320, 40).data;
    const luma = Uint8Array.from({length: rgba.length / 4}, (_, index) => rgba[index * 4]);
    fetch("/glyph-reference?runId=" + encodeURIComponent(glyphRun), {
      method: "POST", body: luma, cache: "no-store", credentials: "omit"
    }).then(response => { if (response.ok) document.title = "Glyph reference ready"; });
  }
</script>`;

/** Test-only instrumentation installed before the product viewer registers its WSS listener. */
export const nativeViewerFramePhaseProbeScript = `(() => {
  if (window.__cloudChromeFramePhaseProbe) return;
  const state = window.__cloudChromeFramePhaseProbe = {
    received: [], decodes: [], draws: [], sequence: 0, lastDecoded: null,
    push(list, record) { list.push(record); if (list.length > 1024) list.shift(); },
    clear() { this.received = []; this.decodes = []; this.draws = []; this.lastDecoded = null; this.sequence = 0; },
    snapshot() { return {received: this.received, decodes: this.decodes, draws: this.draws}; },
  };
  const messageByBuffer = new WeakMap();
  const frameByBlob = new WeakMap();
  const originalAdd = WebSocket.prototype.addEventListener;
  WebSocket.prototype.addEventListener = function(type, listener, options) {
    if (type !== 'message' || typeof listener !== 'function') {
      return originalAdd.call(this, type, listener, options);
    }
    const observed = function(event) {
      // The product registers listeners while CONNECTING. The negotiated
      // protocol is available when the browser actually dispatches a message.
      if (typeof this.protocol !== 'string' || !this.protocol.startsWith('cloud-chrome.viewer.')) {
        return listener.call(this, event);
      }
      const data = event.data;
      if (data instanceof ArrayBuffer && data.byteLength >= 12) {
        const header = new DataView(data, 0, 12);
        if (header.getUint32(0) === 0x43434631) {
          const record = {
            sequence: ++state.sequence,
            documentGeneration: header.getUint32(4),
            surfaceRevision: header.getUint32(8),
            packetBytes: data.byteLength,
            jpegBytes: data.byteLength - 12,
            receivedWallMs: Date.now(),
            receivedMonotonicMs: performance.now(),
          };
          messageByBuffer.set(data, record);
          state.push(state.received, record);
        }
      }
      return listener.call(this, event);
    };
    return originalAdd.call(this, type, observed, options);
  };
  const NativeBlob = window.Blob;
  window.Blob = class extends NativeBlob {
    constructor(parts, options) {
      super(parts, options);
      const part = parts && parts[0];
      if (part instanceof Uint8Array) {
        const frame = messageByBuffer.get(part.buffer);
        if (frame) frameByBlob.set(this, frame);
      }
    }
  };
  const createBitmap = window.createImageBitmap.bind(window);
  window.createImageBitmap = function(image, ...args) {
    const frame = image && typeof image === 'object' ? frameByBlob.get(image) : undefined;
    const decodeStartedWallMs = Date.now();
    const decodeStartedAt = performance.now();
    const result = createBitmap(image, ...args);
    result.then(() => {
      if (!frame) return;
      state.lastDecoded = {
        ...frame,
        decodeStartedWallMs,
        decodeCompletedWallMs: Date.now(),
        decodeMs: performance.now() - decodeStartedAt,
      };
      state.push(state.decodes, state.lastDecoded);
    }, () => {});
    return result;
  };
  const drawImage = CanvasRenderingContext2D.prototype.drawImage;
  CanvasRenderingContext2D.prototype.drawImage = function(image, ...args) {
    const drawStartedWallMs = Date.now();
    const drawStartedAt = performance.now();
    const result = drawImage.call(this, image, ...args);
    if (this.canvas?.id === 'surface' && state.lastDecoded) {
      const record = {
        ...state.lastDecoded,
        drawStartedWallMs,
        drawCompletedWallMs: Date.now(),
        drawMs: performance.now() - drawStartedAt,
      };
      state.push(state.draws, record);
      state.lastDecoded = null;
    }
    return result;
  };
})();`;

export interface NativeViewerDriver {
  traceWorkerFrames?(measure: () => Promise<NativeViewerLatencyReport>): Promise<NativeViewerLatencyReport>;
  evaluate<T>(expression: string): Promise<T>;
  installFramePhaseProbe?(): Promise<void>;
  clearFramePhaseProbe?(): Promise<void>;
  framePhaseProbeSnapshot?(): Promise<FramePhaseClientRecords>;
  serverFramePhaseCursor?(): Promise<number>;
  serverFramePhaseEventsSince?(cursor: number): Promise<Array<Record<string, unknown>>>;
  sameKernelClock?: boolean;
  workerTitle?(): Promise<string>;
  armWorkerTitleProbe?(suffix: string): Promise<void>;
  workerTitleProbe?(): Promise<number | null>;
  clickElement(selector: string): Promise<void>;
  typeText(text: string): Promise<void>;
  setComposition(text: string): Promise<void>;
  selectAll(): Promise<void>;
  clearSelectedText(): Promise<void>;
  clickRemotePoint(x: number, y: number): Promise<void>;
  dragRemote(fromX: number, fromY: number, toX: number, toY: number): Promise<void>;
  resizeClientWindow(): Promise<void>;
  scrollRemote(deltaX: number, deltaY: number): Promise<void>;
}

export interface NativeViewerLatencyReport {
  phase: string;
  window: "registered-viewer";
  thresholdMs: number;
  p50Ms: number;
  p95Ms: number;
  passed: boolean;
  framePipeline?: FramePipelineReport;
  samples: Array<{
    index: number;
    dispatchMs: number;
    trustedClickToVisibleMs: number;
    rendererTitleMs?: number;
    viewerTitleMs: number;
    visibleFrameMs: number;
    longestAnimationFrameGapMs: number;
  }>;
}

export interface FramePhaseClientRecord {
  documentGeneration: number;
  surfaceRevision: number;
  packetBytes: number;
  jpegBytes: number;
  receivedWallMs: number;
  decodeStartedWallMs?: number;
  decodeCompletedWallMs?: number;
  decodeMs?: number;
  drawStartedWallMs?: number;
  drawCompletedWallMs?: number;
  drawMs?: number;
}

export interface FramePhaseClientRecords {
  received: FramePhaseClientRecord[];
  decodes: FramePhaseClientRecord[];
  draws: FramePhaseClientRecord[];
}

export interface FramePhaseStatistic {
  count: number;
  p50Ms: number | null;
  p95Ms: number | null;
  samplesMs: number[];
}

export interface FramePipelineReport {
  workerNativeStages?: { vizCopyOutputMs: FramePhaseStatistic; jpegEncodeMs: FramePhaseStatistic };
  clockBasis: string;
  alignment: string;
  measurementLimits: {
    capture: string;
    sameHostDelivery: string;
    websocketRtt: string;
    decodeAndDraw: string;
    crossHost: string;
  };
  counts: { workerCaptures: number; workerSends: number; rendererReceives: number; imageDecodes: number; canvasDraws: number };
  captureAndChromiumJpegEncodeCdpRoundTripMs: FramePhaseStatistic;
  workerBase64DecodeMs: FramePhaseStatistic;
  workerProtocolHeaderWrapMs: FramePhaseStatistic;
  frameReadyToSocketSendMs: FramePhaseStatistic;
  socketSendWaitMs: FramePhaseStatistic;
  sameHostSendAttemptToRendererMessageMs: FramePhaseStatistic | null;
  viewerWebSocketControlRttMs: FramePhaseStatistic;
  rendererImageDecodeMs: FramePhaseStatistic;
  rendererMessageToCanvasDrawMs: FramePhaseStatistic;
  rendererCanvasDrawCallMs: FramePhaseStatistic;
}

export interface NativeViewerNetworkProfileReport {
  phase: string;
  window: "registered-viewer";
  traffic: { bytes: number; packets: number; drops: number };
  egressRateKbit: number;
  addedDelayMs: number;
  lossPercent: number;
  controlBeforeP50Ms: number;
  controlBeforeP95Ms: number;
  p50Ms: number;
  p95Ms: number;
  samplesMs: number[];
  controlAfterP50Ms: number;
  controlAfterP95Ms: number;
  recoverySamplesMs: number[];
}

async function waitForValue<T>(read: () => Promise<T | null>, description: string): Promise<T> {
  const deadline = Date.now() + 30_000;
  do {
    const value = await read();
    if (value !== null) return value;
    await Bun.sleep(125);
  } while (Date.now() < deadline);
  throw new Error("Timed out waiting for " + description);
}

export function framePhaseStatistic(values: number[]): FramePhaseStatistic {
  const sorted = [...values].sort((a, b) => a - b);
  const percentile = (fraction: number) => sorted.length === 0
    ? null : Number(sorted[Math.ceil(sorted.length * fraction) - 1]!.toFixed(3));
  return {
    count: values.length,
    p50Ms: percentile(0.5),
    p95Ms: percentile(0.95),
    samplesMs: values.map(value => Number(value.toFixed(3))),
  };
}

function phaseFrameKey(event: Record<string, unknown>): string | undefined {
  const generation = event.documentGeneration;
  const revision = event.surfaceRevision;
  const packetBytes = event.packetBytes;
  if (![generation, revision, packetBytes].every(Number.isSafeInteger)) return undefined;
  return `${generation}:${revision}:${packetBytes}`;
}

function uniqueAlignedWindow<T extends Record<string, unknown>>(
  events: T[], received: FramePhaseClientRecord[],
): T[] | undefined {
  if (received.length === 0 || events.length < received.length) return undefined;
  const wanted = received.map(event => phaseFrameKey(event as unknown as Record<string, unknown>));
  if (wanted.some(key => key === undefined)) return undefined;
  let matchAt = -1;
  for (let start = 0; start + wanted.length <= events.length; start++) {
    if (!wanted.every((key, index) => phaseFrameKey(events[start + index]!) === key)) continue;
    if (matchAt !== -1) return undefined;
    matchAt = start;
  }
  return matchAt < 0 ? undefined : events.slice(matchAt, matchAt + wanted.length);
}

function buildFramePipelineReport(
  client: FramePhaseClientRecords,
  serverEvents: Array<Record<string, unknown>>,
  sameKernelClock: boolean,
): FramePipelineReport {
  const captures = serverEvents.filter(event => event.phase === "worker-capture-screenshot-roundtrip");
  const sends = serverEvents.filter(event => event.phase === "server-websocket-send-accepted");
  const websocketRtt = serverEvents.filter(event =>
    event.phase === "viewer-websocket-control-rtt" && event.outcome === "pong" &&
    typeof event.applicationRttMs === "number");
  const alignedCaptures = uniqueAlignedWindow(captures, client.received);
  const alignedSends = uniqueAlignedWindow(sends, client.received);
  const aligned = alignedCaptures !== undefined && alignedSends !== undefined;
  const captureValues = (field: string) => (alignedCaptures ?? []).flatMap(event =>
    typeof event[field] === "number" ? [event[field] as number] : []);
  const decodeValues = client.decodes.flatMap(event => typeof event.decodeMs === "number" ? [event.decodeMs] : []);
  const messageToDraw = client.draws.flatMap(event => event.drawCompletedWallMs !== undefined
    ? [event.drawCompletedWallMs - event.receivedWallMs] : []);
  const drawValues = client.draws.flatMap(event => typeof event.drawMs === "number" ? [event.drawMs] : []);
  const sendWaitValues = (alignedSends ?? []).flatMap(event =>
    typeof event.sendWaitMs === "number" ? [event.sendWaitMs] : []);
  const readyToSendValues = alignedCaptures && alignedSends
    ? alignedCaptures.flatMap((capture, index) => {
      const frameReadyAt = capture.frameReadyAtEpochMs;
      const sendStartedAt = alignedSends[index]?.sendStartedAtEpochMs;
      if (typeof frameReadyAt !== "number" || typeof sendStartedAt !== "number") return [];
      const elapsed = sendStartedAt - frameReadyAt;
      return Number.isFinite(elapsed) && elapsed >= 0 && elapsed <= 10_000 ? [elapsed] : [];
    }) : [];
  let sameHostDelivery: number[] = [];
  if (sameKernelClock && alignedSends) {
    sameHostDelivery = alignedSends.flatMap((event, index) => {
      const sentAt = event.sendStartedAtEpochMs;
      const receivedAt = client.received[index]?.receivedWallMs;
      if (typeof sentAt !== "number" || typeof receivedAt !== "number") return [];
      const elapsed = receivedAt - sentAt;
      return Number.isFinite(elapsed) && elapsed >= 0 && elapsed <= 10_000 ? [elapsed] : [];
    });
    if (sameHostDelivery.length !== client.received.length) sameHostDelivery = [];
  }
  return {
    clockBasis: sameKernelClock
      ? "Server and renderer wall timestamps share one Linux kernel clock."
      : "Server and client clocks are independent; cross-host one-way delay is omitted.",
    alignment: aligned
      ? "Unique ordered frame window matched by document generation, surface revision, and packet byte length."
      : "Server frame stages could not be uniquely aligned to all renderer receives; server-to-client interval omitted.",
    measurementLimits: {
      capture: "Page.captureScreenshot timing includes tab capture, Chromium JPEG encoding, and the CDP round trip; workerNativeStages separately times successful Viz copy-output requests and Chromium JPEG encoding when native tracing is enabled. These are independent stage distributions.",
      sameHostDelivery: "The interval is server send-attempt start to renderer WebSocket message callback. It includes socket buffering/backpressure, transport, OS scheduling, and renderer dispatch; it is not pure wire time.",
      websocketRtt: "Server-monotonic ping-send to matching automatic browser pong callback on the authenticated media WebSocket. This is application-level round-trip time including transport and socket scheduling/queueing, not one-way or network-only transit.",
      decodeAndDraw: "Image decode is createImageBitmap completion. Canvas draw is the synchronous drawImage call, not compositor presentation; input-to-visible-pixel timing is reported separately.",
      crossHost: "Client and worker wall clocks are independent on the hosted Mac/Linux path, so one-way send-to-receive delay is omitted.",
    },
    counts: {
      workerCaptures: alignedCaptures?.length ?? captures.length,
      workerSends: alignedSends?.length ?? sends.length,
      rendererReceives: client.received.length,
      imageDecodes: client.decodes.length,
      canvasDraws: client.draws.length,
    },
    captureAndChromiumJpegEncodeCdpRoundTripMs: framePhaseStatistic(captureValues("captureScreenshotRoundTripMs")),
    workerBase64DecodeMs: framePhaseStatistic(captureValues("base64DecodeMs")),
    workerProtocolHeaderWrapMs: framePhaseStatistic(captureValues("packetWrapMs")),
    frameReadyToSocketSendMs: framePhaseStatistic(readyToSendValues),
    socketSendWaitMs: framePhaseStatistic(sendWaitValues),
    sameHostSendAttemptToRendererMessageMs: sameHostDelivery.length > 0
      ? framePhaseStatistic(sameHostDelivery) : null,
    viewerWebSocketControlRttMs: framePhaseStatistic(websocketRtt.flatMap(event =>
      typeof event.applicationRttMs === "number" ? [event.applicationRttMs] : [])),
    rendererImageDecodeMs: framePhaseStatistic(decodeValues),
    rendererMessageToCanvasDrawMs: framePhaseStatistic(messageToDraw),
    rendererCanvasDrawCallMs: framePhaseStatistic(drawValues),
  };
}

export async function exerciseNativeViewerPage(
  driver: NativeViewerDriver,
  recordLatencyFailure: (failure: Error) => void,
  recordLatencyReport?: (report: NativeViewerLatencyReport) => Promise<void>,
): Promise<void> {
  const evaluateViewer = driver.evaluate;
  const title = "document.querySelector('#remote-title').textContent";
  const ready = "!document.querySelector('#go').disabled";
  const interactive = "document.querySelector('#stage').dataset.interactive === 'true'";
  const pixel = "document.querySelector('#surface').getContext('2d').getImageData(4, 4, 1, 1).data";
  const waitFor = (expression: string, description: string) =>
    waitForValue(async () => await evaluateViewer(expression) ? true : null, description);

  const latencyReport = await measureNativeViewerInputLatency(driver, "initial-visible-input");
  await recordLatencyReport?.(latencyReport);
  if (latencyReport.p95Ms > latencyReport.thresholdMs) {
    recordLatencyFailure(new Error(`Input-to-visible-update p95 ${latencyReport.p95Ms.toFixed(1)} ms exceeded ${latencyReport.thresholdMs} ms`));
  }
  // Drive Blink's composition path and observe input on the remote fixture separately.
  const beforeComposition = await evaluateViewer<string>(title);
  const titleSuffix = " [trusted true]";
  if (!beforeComposition.startsWith("Typed ") || !beforeComposition.endsWith(titleSuffix)) {
    throw new Error("Missing trusted remote text before composition");
  }
  await driver.clickElement("#remote-text");
  await driver.setComposition("かり");
  await waitFor("document.querySelector('#remote-text').value === 'かり'", "marked input text");
  await driver.setComposition("");
  await waitFor("document.querySelector('#remote-text').value === ''", "cancelled composition");
  await driver.setComposition("にほん");
  await driver.typeText("日本");
  await waitFor("document.querySelector('#remote-text').value === '日本'", "committed local text");
  if (await evaluateViewer<string>(title) !== beforeComposition) {
    throw new Error("Composing text changed the remote page before Send");
  }
  await driver.clickElement("#insert-text");
  const expectedTitle = beforeComposition.slice(0, -titleSuffix.length) + "日本" + titleSuffix;
  await waitFor(title + " === " + JSON.stringify(expectedTitle), "exact committed text in the remote input");
  console.log("PASS cancelled composition stayed local and the remote field received the committed text once");

  await waitFor(ready, "clipboard controls");
  await driver.clickElement("#clipboard-controls summary");
  const firstUrlForClipboard = await evaluateViewer<string>("document.querySelector('#remote-url').value");
  const clipboardEventsUrl = new URL("/clipboard-events", firstUrlForClipboard);
  let probeReady = false;
  const probeReadyDeadline = Date.now() + 10_000;
  while (Date.now() < probeReadyDeadline && !probeReady) {
    const probe = await (await fetch(clipboardEventsUrl)).json() as {
      ready: boolean; copy: number; paste: number;
    };
    probeReady = probe.ready;
    if (!probeReady) await Bun.sleep(75);
  }
  if (!probeReady) throw new Error("Worker clipboard event probe never received its ready marker");
  const clipboardSentinel = `native-viewer-sentinel-${Date.now()}`;
  const readDeviceClipboard = () => evaluateViewer<string>("navigator.clipboard.readText()");
  try {
    await driver.clickElement("#clipboard-text");
    await driver.typeText(clipboardSentinel);
    await driver.clickElement("#clipboard-copy-local");
    await waitFor("document.querySelector('#clipboard-status').textContent === 'Copied to this device.'",
      "synthetic clipboard sentinel copied by the native viewer control");
    if (await readDeviceClipboard() !== clipboardSentinel) {
      throw new Error("Could not seed the isolated device clipboard sentinel through the viewer copy control");
    }
    await driver.clickElement("#clipboard-text");
    await driver.selectAll();
    await driver.clearSelectedText();
    await driver.clickRemotePoint(50, 88);
    await waitFor(`${title} === "Copy source clicked [trusted true]"`, "native click on remote copy text");
    await driver.dragRemote(33, 88, 140, 88);
    const selectionDeadline = Date.now() + 10_000;
    let remoteSelection = "";
    while (Date.now() < selectionDeadline && remoteSelection !== "COPYME") {
      const probe = await (await fetch(clipboardEventsUrl)).json() as {
        ready: boolean; copy: number; paste: number; selection: string;
      };
      remoteSelection = probe.selection;
      if (remoteSelection !== "COPYME") await Bun.sleep(75);
    }
    if (remoteSelection !== "COPYME") {
      console.error("Remote selection diagnostics", {
        copySourceFocused: await evaluateViewer(`${title} === "Copy source clicked [trusted true]"`),
        clipboardBufferEmpty: await evaluateViewer("document.querySelector('#clipboard-text').value.length === 0"),
        canvas: await evaluateViewer("(() => {const e=document.querySelector('#surface'); const r=e.getBoundingClientRect();return {width:e.width,height:e.height,rect:{x:r.x,y:r.y,width:r.width,height:r.height}}})()"),
      });
      throw new Error("Trusted remote drag did not select COPYME in the worker page");
    }
    await waitFor("!document.querySelector('#clipboard-read').disabled", "remote selection");
    await driver.clickElement("#clipboard-read");
    await waitFor("document.querySelector('#clipboard-text').value === 'COPYME'", "remote text selection copy");
    if (await readDeviceClipboard() !== clipboardSentinel) {
      throw new Error("Selecting and reading remote text overwrote the device clipboard before copy");
    }
    await driver.clickElement("#clipboard-copy-local");
    await waitFor("document.querySelector('#clipboard-status').textContent === 'Copied to this device.'",
      "explicit text copied to the device clipboard");
    if (await readDeviceClipboard() !== "COPYME") {
      throw new Error("Explicit copy did not place the selected bytes on the device clipboard");
    }
    const pasted = `p${Date.now().toString().slice(-5)}`;
    await driver.clickElement("#clipboard-text");
    await driver.selectAll();
    await driver.typeText(pasted);
    if (await evaluateViewer<string>("document.querySelector('#clipboard-text').value") !== pasted) {
      throw new Error("Select all did not replace the local clipboard buffer before paste");
    }
    const pasteViewport = await evaluateViewer<string>("document.querySelector('#remote-viewport').textContent");
    const [, pasteHeight] = pasteViewport.split(" × ").map(Number);
    await driver.clickRemotePoint(136, Math.round(pasteHeight / 2));
    await waitFor(`${title} === "Paste field focused [trusted true]"`, "fresh editable remote paste field");
    await waitFor("!document.querySelector('#clipboard-paste').disabled", "viewer paste control enabled");
    await driver.clickElement("#clipboard-paste");
    await waitFor(`${title} === ${JSON.stringify(`Pasted ${pasted} [trusted true]`)}`,
      "explicit paste reached the remote page");
    await waitFor("document.querySelector('#clipboard-text').value === ''",
      "explicit paste cleared the local buffer");
    if (await readDeviceClipboard() !== "COPYME") {
      throw new Error("Typing and pasting into the remote page changed the device clipboard");
    }
    let workerClipboardEvents = { copy: 0, paste: 0 };
    const quietUntil = Date.now() + 750;
    while (Date.now() < quietUntil) {
      const eventProbe = await (await fetch(clipboardEventsUrl)).json() as typeof workerClipboardEvents & {ready: boolean};
      if (!eventProbe.ready) throw new Error("Worker clipboard event probe lost its ready marker");
      workerClipboardEvents = eventProbe;
      if (workerClipboardEvents.copy !== 0 || workerClipboardEvents.paste !== 0) break;
      await Bun.sleep(75);
    }
    if (workerClipboardEvents.copy !== 0 || workerClipboardEvents.paste !== 0) {
      throw new Error("Viewer clipboard flow leaked copy/paste events to the worker page");
    }
  } finally {
    await evaluateViewer("navigator.clipboard.writeText('')");
  }
  await waitFor(ready, "reload control");
  await driver.clickElement("#reload");
  await waitFor(`${interactive} && ${title} === "Native login fixture" && ${pixel}[2] > 140 && ${pixel}[1] < 95`,
    "original fixture after remote reload");
  await driver.scrollRemote(0, 420);
  await waitFor(`${ready} && ${title} === "Scrolled fixture [trusted true]"`, "worker scrolled down");
  await driver.scrollRemote(0, -1100);
  const marker = "Scroll restored [trusted true] viewport ";
  await waitFor(`${ready} && ${title}.startsWith(${JSON.stringify(marker)})`, "worker scrolled back to the top");
  // The content viewport can exclude a scrollbar. Only the worker's actual
  // window dimensions establish whether a resize event should fire.
  const workerSize = (await evaluateViewer<string>(title)).slice(marker.length);
  const viewport = "document.querySelector('#remote-viewport').textContent";
  const before = await evaluateViewer(viewport);
  const targetSize = `(() => {
    const stage = document.querySelector('#stage');
    return Math.min(1920, Math.max(240, Math.round(stage.clientWidth))) + ' × ' +
      Math.min(1080, Math.max(160, Math.round(stage.clientHeight)));
  })()`;
  if (await evaluateViewer<string>(targetSize) === workerSize) {
    await driver.resizeClientWindow();
    await waitForValue(async () => {
      const current = await evaluateViewer<string>(targetSize);
      return current === workerSize ? null : current;
    }, "a client window size distinct from the worker");
  }
  // The OS window can still be laying out the sidebar after setWindowBounds.
  // Read the stage at the trusted click, when the product takes its size.
  await evaluateViewer(`(() => {
    window.__nativeResizeRequest = null;
    document.querySelector('#resize').addEventListener('click', event => {
      if (event.isTrusted) window.__nativeResizeRequest = ${targetSize};
    }, {capture: true, once: true});
    return true;
  })()`);
  await driver.clickElement("#resize");
  const desired = await waitForValue(() => evaluateViewer<string | null>(
    "window.__nativeResizeRequest"), "trusted viewer resize click");
  if (desired === workerSize) throw new Error("Trusted resize click requested the existing worker size");
  await waitFor(`${ready} && ${title} === ${JSON.stringify("Resized " + desired + " [trusted true] content ")} + ${viewport}`,
    "requested window size and synchronized content viewport").catch(async error => {
    console.error("Resize observations", { before, workerSize, desired, reported: await evaluateViewer(viewport),
      fixtureSize: await evaluateViewer(`${title}.match(/^Resized [0-9 ×]+ \\[trusted true\\] content [0-9 ×]+$/)?.[0]`) });
    throw error;
  });
  const url = "document.querySelector('#remote-url').value";
  const firstUrl = await evaluateViewer(url);
  if (typeof firstUrl !== "string") throw new Error("Missing initial worker page URL");
  const secondUrl = new URL("/second", firstUrl).href;
  await driver.clickElement("#remote-url");
  await driver.selectAll();
  await driver.typeText(secondUrl);
  await driver.clickElement("#go");
  await waitFor(`${ready} && ${title} === "Second document" && !document.querySelector('#back').disabled`, "new history entry");
  for (const [button, href, pageTitle] of [
    ["back", firstUrl, "Native login fixture"], ["forward", secondUrl, "Second document"],
    ["back", firstUrl, "Native login fixture"],
  ] as const) {
    await waitFor(`!document.querySelector('#${button}').disabled`, "history control");
    await driver.clickElement(`#${button}`);
    await waitFor(`${ready} && ${url} === ${JSON.stringify(href)} && ${title} === ${JSON.stringify(pageTitle)}`,
      "worker URL and title after " + button);
  }
  const loadingUrl = new URL("/loading", firstUrl).href;
  await driver.clickElement("#remote-url");
  await driver.selectAll();
  await driver.typeText(loadingUrl);
  await driver.clickElement("#go");
  try {
    await waitFor(`${url} === ${JSON.stringify(loadingUrl)} && document.querySelector('#remote-status').textContent ===
      'Loading remote page' && document.querySelector('#go').disabled`, "loading indicator and input fence");
  } finally {
    const released = await fetch(new URL("/release-resource", firstUrl), { method: "POST" });
    if (!released.ok) throw new Error("Worker fixture did not hold the loading resource");
  }
  await waitFor(`${ready} && ${title} === "Loading fixture"`, "worker load completed");
  await driver.clickElement("#back");
  await waitFor(`${ready} && ${url} === ${JSON.stringify(firstUrl)} && ${title} === "Native login fixture"`,
    "restored fixture after loading check");
  const runId = crypto.randomUUID();
  const glyphUrl = new URL("/glyph-test", firstUrl);
  glyphUrl.searchParams.set("glyphRun", runId);
  await driver.clickElement("#remote-url");
  await driver.selectAll();
  await driver.typeText(glyphUrl.href);
  await driver.clickElement("#go");
  await waitFor(`${interactive} && ${url} === ${JSON.stringify(glyphUrl.href)} && ${title} === "Glyph reference ready"`,
    "worker published its synthetic text raster");
  const referenceUrl = new URL("/glyph-reference", firstUrl);
  referenceUrl.searchParams.set("runId", runId);
  const response = await fetch(referenceUrl, {
    credentials: "omit", redirect: "error", cache: "no-store", signal: AbortSignal.timeout(8000),
  });
  if (!response.ok || response.headers.get("x-glyph-reference-run-id") !== runId) {
    throw new Error("Missing worker glyph reference for the current document");
  }
  const reference = new Uint8Array(await response.arrayBuffer());
  const nonce = Number.parseInt(runId.slice(0, 8), 16);
  const raster = await waitForValue(() => evaluateViewer<number[] | null>(`(() => {
    const surface = document.querySelector('#surface');
    if (surface.hidden || surface.width < 321 || surface.height < 48) return null;
    const rgba = surface.getContext('2d').getImageData(0, 0, 321, 48).data;
    let marker = 0;
    for (let bit = 0; bit < 32; bit++) {
      const sample = rgba[(44 * 321 + 4 * bit + 2) * 4];
      marker = marker * 2 + Number(sample >= 128);
    }
    if (marker !== ${nonce}) return null;
    return Array.from({length: 321 * 40}, (_, index) => rgba[index * 4]);
  })()`), "registered viewer pixels from the current glyph document");
  verifyGlyphQuality(reference, raster);
  await driver.clickElement("#back");
  await waitFor(`${interactive} && ${url} === ${JSON.stringify(firstUrl)} && ${title} === "Native login fixture" &&
    ${pixel}[2] > 140 && ${pixel}[1] < 95`, "original interactive fixture after measuring text");
  console.log("PASS in-flight worker loading state disables viewer commands until the resource completes");
  console.log("PASS trusted canvas click, keyboard typing, scroll, resize, and synchronized history");
  console.log("PASS explicit copy wrote the selected bytes to the device clipboard; typed paste left it unchanged");
  console.log("PASS worker page received no host clipboard copy/paste events");
}

export async function measureNativeViewerInputLatency(
  driver: NativeViewerDriver,
  phase: string,
): Promise<NativeViewerLatencyReport> {
  const measure = () => measureViewerFrames(driver, phase);
  return driver.traceWorkerFrames ? driver.traceWorkerFrames(measure) : measure();
}

async function measureViewerFrames(driver: NativeViewerDriver, phase: string): Promise<NativeViewerLatencyReport> {
  const evaluateViewer = driver.evaluate;
  const title = "document.querySelector('#remote-title').textContent";
  const ready = "!document.querySelector('#go').disabled";
  const interactive = "document.querySelector('#stage').dataset.interactive === 'true'";
  const pixel = "document.querySelector('#surface').getContext('2d').getImageData(4, 4, 1, 1).data";
  const waitFor = (expression: string, description: string) =>
    waitForValue(async () => await evaluateViewer(expression) ? true : null, description);

  await waitFor(`${interactive} && ${pixel}[2] > 140 && ${pixel}[1] < 95`, "current interactive blue fixture frame");
  const viewportText = await evaluateViewer<string>("document.querySelector('#remote-viewport').textContent");
  const [remoteWidth, remoteHeight] = viewportText.split(" × ").map(Number);
  if (!remoteWidth || !remoteHeight) throw new Error("Missing remote viewport size");
  await driver.clickRemotePoint(remoteWidth / 2, remoteHeight / 2);
  await waitFor(`${ready} && ${title} === "Fixture field focused [trusted true]"`,
    "trusted click focused the remote input");

  let framePipeline: FramePipelineReport | undefined;
  let framePhaseCursor: number | undefined;
  if (driver.installFramePhaseProbe && driver.clearFramePhaseProbe &&
      driver.framePhaseProbeSnapshot && driver.serverFramePhaseCursor &&
      driver.serverFramePhaseEventsSince) {
    await driver.installFramePhaseProbe();
    framePhaseCursor = await driver.serverFramePhaseCursor();
    await driver.clearFramePhaseProbe();
  }

  const dispatchLatencies: number[] = [];
  const trustedClickToVisibleLatencies: number[] = [];
  const rendererTitleLatencies: number[] = [];
  const viewerTitleLatencies: number[] = [];
  const visibleFrameLatencies: number[] = [];
  const longestViewerFrameGaps: number[] = [];
  const p95Limit = Number(Bun.env.CLOUD_CHROME_TEST_INPUT_P95_LIMIT_MS ?? "1000");
  if (!Number.isFinite(p95Limit) || p95Limit <= 0) throw new Error("Invalid input p95 limit");
  for (let sample = 0; sample < 7; sample++) {
    const text = `v${sample}x${Date.now().toString().slice(-3)}${sample % 2 === 0 ? "z" : "zz"}`;
    await driver.clickElement("#remote-text");
    await driver.selectAll();
    await driver.typeText(text);
    const suffix = `${text} [trusted true]`;
    const viewerTitleBefore = await evaluateViewer<string>(title);
    const workerTitleBefore = driver.workerTitle ? await driver.workerTitle() : undefined;
    const priorPixel = await evaluateViewer<number[]>(
      "Array.from(document.querySelector('#surface').getContext('2d').getImageData(4,4,1,1).data)");
    const expectGreen = sample % 2 === 0;
    const baselineIsBlue = priorPixel[2]! > 140 && priorPixel[1]! < 95;
    const baselineIsGreen = priorPixel[1]! > 140 && priorPixel[2]! < 95;
    if ((expectGreen ? !baselineIsBlue : !baselineIsGreen) || viewerTitleBefore.endsWith(suffix) ||
        workerTitleBefore?.endsWith(suffix)) {
      throw new Error("Text/pixel latency probe was already in its target state before dispatch");
    }
    // Arm observers inside the renderers before dispatch. This avoids repeated
    // DevTools polling competing with the input command or missing a fast frame.
    await evaluateViewer(`(() => {
      const state = window.__nativeViewerLatency = {
        titleAt: null, frameAt: null, clickTime: null, frameTime: null, longestFrameGap: 0
      };
      document.querySelector('#insert-text').addEventListener('click', event => {
        if (event.isTrusted) state.clickTime = performance.now();
      }, {capture: true, once: true});
      let previousFrame = performance.now();
      const matchesTitle = () => document.querySelector('#remote-title').textContent.endsWith(${JSON.stringify(suffix)});
      const titleObserver = new MutationObserver(() => {
        if (matchesTitle()) {
          state.titleAt = Date.now();
          titleObserver.disconnect();
        }
      });
      titleObserver.observe(document.querySelector('#remote-title'), {childList:true, characterData:true, subtree:true});
      const expectedGreen = ${expectGreen};
      const sample = () => {
        const now = performance.now();
        state.longestFrameGap = Math.max(state.longestFrameGap, now - previousFrame);
        previousFrame = now;
        if (state.frameAt === null) {
          const color = document.querySelector('#surface').getContext('2d').getImageData(4,4,1,1).data;
          if (expectedGreen ? color[1] > 140 && color[2] < 95 : color[2] > 140 && color[1] < 95) {
            state.frameTime = performance.now();
            state.frameAt = Date.now();
          }
        }
        if (state.frameAt === null) requestAnimationFrame(sample);
      };
      requestAnimationFrame(sample);
      return true;
    })()`);
    await driver.armWorkerTitleProbe?.(suffix);
    const started = Date.now();
    await driver.clickElement("#insert-text");
    dispatchLatencies.push(Date.now() - started);
    const viewerTitleAt = await waitForValue(async () => evaluateViewer<number | null>(
      "window.__nativeViewerLatency.titleAt"), "viewer title observation");
    const frameAt = await waitForValue(async () => evaluateViewer<number | null>(
      "window.__nativeViewerLatency.frameAt"), "visible frame observation");
    const workerTitleAt = driver.workerTitleProbe
      ? await waitForValue(() => driver.workerTitleProbe!(), "worker title observation")
      : undefined;
    if (frameAt < started || viewerTitleAt < started ||
        (typeof workerTitleAt === "number" && workerTitleAt < started)) {
      throw new Error("A latency probe recorded its target before the input was dispatched");
    }
    viewerTitleLatencies.push(viewerTitleAt - started);
    visibleFrameLatencies.push(frameAt - started);
    const timing = await evaluateViewer<{
      clickTime: number | null; frameTime: number | null; longestFrameGap: number;
    }>("window.__nativeViewerLatency");
    if (timing.clickTime === null || timing.frameTime === null || timing.frameTime < timing.clickTime) {
      throw new Error("Missing ordered trusted click and visible frame in the client renderer");
    }
    trustedClickToVisibleLatencies.push(Math.round(timing.frameTime - timing.clickTime));
    longestViewerFrameGaps.push(Math.round(timing.longestFrameGap));
    if (typeof workerTitleAt === "number") rendererTitleLatencies.push(workerTitleAt - started);
  }
  const percentile = (values: number[], fraction: number) => {
    const ordered = [...values].sort((a, b) => a - b);
    return ordered[Math.ceil(ordered.length * fraction) - 1]!;
  };
  const p50 = percentile(visibleFrameLatencies, 0.5);
  const p95 = percentile(visibleFrameLatencies, 0.95);
  if (framePhaseCursor !== undefined && driver.framePhaseProbeSnapshot && driver.serverFramePhaseEventsSince) {
    const [clientRecords, serverEvents] = await Promise.all([
      driver.framePhaseProbeSnapshot(),
      driver.serverFramePhaseEventsSince(framePhaseCursor),
    ]);
    framePipeline = buildFramePipelineReport(clientRecords, serverEvents, driver.sameKernelClock === true);
  }
  const latencyReport: NativeViewerLatencyReport = {
    phase,
    window: "registered-viewer",
    thresholdMs: p95Limit,
    p50Ms: p50,
    p95Ms: p95,
    passed: p95 <= p95Limit,
    ...(framePipeline === undefined ? {} : { framePipeline }),
    samples: visibleFrameLatencies.map((visibleFrameMs, index) => ({
      index: index + 1,
      dispatchMs: dispatchLatencies[index]!,
      trustedClickToVisibleMs: trustedClickToVisibleLatencies[index]!,
      ...(rendererTitleLatencies.length > 0 ? { rendererTitleMs: rendererTitleLatencies[index]! } : {}),
      viewerTitleMs: viewerTitleLatencies[index]!,
      visibleFrameMs,
      longestAnimationFrameGapMs: longestViewerFrameGaps[index]!,
    })),
  };
  console.log(`Input latency ms (p50/p95, n=${visibleFrameLatencies.length}): ` +
    `dispatch ${percentile(dispatchLatencies, 0.5).toFixed(1)}/${percentile(dispatchLatencies, 0.95).toFixed(1)}, ` +
    (rendererTitleLatencies.length > 0
      ? `renderer-title ${percentile(rendererTitleLatencies, 0.5).toFixed(1)}/${percentile(rendererTitleLatencies, 0.95).toFixed(1)}, `
      : "") +
    `viewer-title ${percentile(viewerTitleLatencies, 0.5).toFixed(1)}/${percentile(viewerTitleLatencies, 0.95).toFixed(1)}, ` +
    `visible-frame ${p50.toFixed(1)}/${p95.toFixed(1)} ms`);
  console.log(`Input latency samples ms: ${JSON.stringify({
    dispatch: dispatchLatencies,
    trustedClickToVisible: trustedClickToVisibleLatencies,
    rendererTitle: rendererTitleLatencies,
    viewerTitle: viewerTitleLatencies,
    visibleFrame: visibleFrameLatencies,
    longestViewerAnimationFrameGap: longestViewerFrameGaps,
  })}`);
  return latencyReport;
}

function verifyGlyphQuality(reference: Uint8Array, raster: number[]): void {
  if (reference.length !== 320 * 40 || raster.length !== 321 * 40) throw new Error("Invalid glyph crop dimensions");
  const sourceInk = reference.reduce((count, value) => count + Number(value < 128), 0);
  if (sourceInk < 200) throw new Error("Worker glyph reference is blank");
  function compare(horizontalOffset: number) {
    let decodedInk = 0;
    let match = 0;
    for (let y = 0; y < 40; y++) {
      for (let x = 0; x < 320; x++) {
        if (raster[y * 321 + x + horizontalOffset]! >= 128) continue;
        decodedInk++;
        if (reference[y * 320 + x]! < 128) match++;
      }
    }
    return {decodedInk, match, precision: match / Math.max(1, decodedInk), recall: match / sourceInk};
  }
  const normal = compare(0);
  const shifted = compare(1);
  console.log("Registered viewer glyph comparison", JSON.stringify({sourceInk, normal, shifted}));
  if (normal.precision < 0.95 || normal.recall < 0.95) throw new Error("Decoded viewer text failed its 95% threshold");
  if (shifted.precision >= 0.95 && shifted.recall >= 0.95) throw new Error("One-pixel offset passed the text threshold");
}
