import { connectCdp, CdpProtocolError, type CdpConnection, waitFor, withTimeout } from "../fixtures/native-cdp";
import { withWorkerFrameTrace } from "../fixtures/native-worker-frame-trace";
import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { mkdir, mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { createServer } from "node:net";
import { fileURLToPath } from "node:url";
import { createStandaloneControlPlaneAsync } from "../../services/control-plane/src/standalone-server";
import {
  createNativeBridgeSecretFile, readNativeBridgeSecretFile,
} from "../../services/control-plane/src/native-bridge-secret";
import { OpenIdLoginProvider, type LoginStart, type ProductSession } from "../../packages/identity/src";
import { CloudChromeClient, HttpCommandTransport, PageHandle, SpaceHandle } from "../../packages/sdk/src";
import { authorizeDex, dexCallback, redirectUri, type FixtureLogin } from "../fixtures/dex-login";
import { serveNativeViewerFixture } from "../fixtures/native-viewer-server";
import {
  exerciseNativeViewerPage, measureNativeViewerInputLatency,
  nativeViewerFramePhaseProbeScript, type NativeViewerDriver, type NativeViewerLatencyReport,
  type NativeViewerNetworkProfileReport, type FramePhaseClientRecords,
} from "../fixtures/native-viewer-page";
import {
  sshNativeCommandGate, serveNativeCommandGate,
  type NativeCommandGateControl, type NativeCommandGateServer,
} from "../fixtures/native-command-gate";
import { activateBeforeUnloadFixture, spaceWindowInput } from "../fixtures/space-window-input";
import { cancelMacSavePanel, macosBrowserInput, promptForMacDownloads } from "../fixtures/macos-input";
import {
  createLocalSpaceFromSidebar, exerciseNativeTwoSpaceJourney, signInAndPairNativeProfile,
  exerciseNativeCrossSpaceDrag, exerciseNativeRegisteredSpaceTabReorderAndClose,
} from "../fixtures/native-two-space-journey";

const browserBinary = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
const workerBinary = process.env.CLOUD_CHROME_TEST_WORKER_BINARY ?? browserBinary;
const issuerText = process.env.CLOUD_CHROME_TEST_DEX_ISSUER;
const credentialsPath = process.env.CLOUD_CHROME_TEST_DEX_CREDENTIALS;
const issuerCertificate = process.env.CLOUD_CHROME_TEST_DEX_CA;
const clientOnly = process.argv.includes("--client-only");
const framePhaseProbeEnabled = process.env.CLOUD_CHROME_TEST_FRAME_PHASE_TIMING === "1";
const sidebarTabCheck = process.argv.includes("--sidebar-tab-check");
const twoSpaceSmoke = process.argv.includes("--two-space-smoke");
const crossSpaceDragSmoke = process.argv.includes("--cross-space-drag-smoke");
const registeredTabSmoke = process.argv.includes("--registered-tab-smoke");
const localMoveUiSmoke = process.argv.includes("--local-move-ui-smoke");
if (localMoveUiSmoke) {
  assert((!clientOnly && process.platform === "linux") ||
    (clientOnly && process.platform === "darwin" && process.env.GITHUB_ACTIONS === "true"),
  "Local-to-Cloud UI acceptance requires isolated Linux or hosted packaged-fork Mac");
  if (clientOnly) assert(process.env.CLOUD_CHROME_TEST_BRIDGE_FILE,
    "Hosted native pairing requires its private SSH-provisioned bridge-token file");
}
const legacyViewerTestAdapter = process.env.CLOUD_CHROME_TEST_LEGACY_VIEWER_ADAPTER === "1";
assert(!legacyViewerTestAdapter || (process.platform === "linux" && !clientOnly),
  "Legacy bearer test adapter is restricted to the disposable Linux renderer harness");
assert(browserBinary && issuerText && credentialsPath,
  "Set native Chrome, Go Dex issuer, and fixture credentials");
assert(clientOnly || (workerBinary && issuerCertificate),
  "Standalone mode also needs a worker binary and Dex CA path");
if (process.platform === "darwin") {
  assert(process.env.CLOUD_CHROME_TEST_EPHEMERAL_RUNNER === "1",
    "macOS clipboard acceptance writes, reads, and clears the pasteboard; run only on an ephemeral runner");
}
if (clientOnly) {
  for (const name of ["CLOUD_CHROME_TEST_SPACE_ID", "CLOUD_CHROME_TEST_PAGE_ID", "CLOUD_CHROME_TEST_REMOTE_URL"]) {
    assert(process.env[name], `Client-only mode requires ${name}`);
  }
}

const scratch = await mkdtemp(join(tmpdir(), "cloud-chrome-native-login-"));
const caddyName = `cloud-chrome-login-${crypto.randomUUID().slice(0, 8)}`;
const remoteGatewayContainer = process.env.CLOUD_CHROME_TEST_GATEWAY_CONTAINER ??
  "cloud-chromium-native-login-gateway";
assert(remoteGatewayContainer === "cloud-chromium-native-login-gateway" ||
  /^cloud-chromium-native-login-[a-f0-9]{16}$/.test(remoteGatewayContainer),
"Hosted gateway restart requires the fixture's validated container identifier");
const caddyImage = "caddy@sha256:5f5c8640aae01df9654968d946d8f1a56c497f1dd5c5cda4cf95ab7c14d58648";
const caddyPort = clientOnly ? undefined : await freePort();
const configuredOrigin = process.env.CLOUD_CHROME_TEST_PRODUCT_ORIGIN ??
  process.env.CLOUD_CHROME_TEST_WORKER_ORIGIN;
let localWorkerCertificate: Bun.BunFile | undefined;
let localWorkerCertificatePath: string | undefined;
const gatewayOrigin = clientOnly
  ? configuredOrigin
  : `https://127.0.0.1:${caddyPort}`;
assert(gatewayOrigin && new URL(gatewayOrigin).origin === gatewayOrigin,
  "Product/worker origin must be an origin with no path");
const localWorkerOrigin = clientOnly ? undefined : gatewayOrigin;
const gatewayFetch = Object.assign((input: RequestInfo | URL, init?: RequestInit | BunFetchRequestInit) => {
  const requestUrl = input instanceof Request ? input.url : String(input);
  const localTlsRequest = localWorkerOrigin !== undefined && new URL(requestUrl).origin === localWorkerOrigin;
  return fetch(input, localTlsRequest && localWorkerCertificate
    ? { ...init, tls: { ca: localWorkerCertificate } }
    : init);
}, { preconnect: fetch.preconnect });
if (clientOnly) {
  assert.equal(new URL(gatewayOrigin!).protocol, "https:",
    "Client-only mode requires a configured HTTPS product/worker origin");
  assert.equal(process.env.CLOUD_CHROME_TEST_WORKER_ORIGIN ?? gatewayOrigin, gatewayOrigin,
    "Product origin must match the pinned worker origin");
}
const issuer = new URL(issuerText);
const credentials = await Bun.file(credentialsPath).json() as FixtureLogin[];
assert(credentials[0], "Dex owner fixture is missing");
if (twoSpaceSmoke) {
  assert((!clientOnly && process.platform === "linux") || (clientOnly && process.platform === "darwin" &&
    process.env.GITHUB_ACTIONS === "true"), "Two-Space acceptance requires isolated Linux or a hosted Mac");
  assert(credentials[1], "Two-Space acceptance requires a distinct Dex agent fixture");
  if (clientOnly) assert(process.env.CLOUD_CHROME_TEST_BRIDGE_FILE,
    "Hosted native pairing requires its private SSH-provisioned bridge-token file");
}
if (crossSpaceDragSmoke) {
  assert((clientOnly && process.platform === "darwin" && process.env.GITHUB_ACTIONS === "true") ||
    (!clientOnly && process.platform === "linux"),
  "Cross-Space confirmation acceptance requires an isolated Linux journey or hosted packaged-fork Mac journey");
  assert(credentials[1], "Cross-Space acceptance requires a distinct Dex agent fixture");
  if (clientOnly) assert(process.env.CLOUD_CHROME_TEST_BRIDGE_FILE,
    "Hosted native pairing requires its private SSH-provisioned bridge-token file");
}
if (registeredTabSmoke) {
  assert(!clientOnly && process.platform === "linux",
    "Registered-Space reorder/close acceptance requires the isolated Linux product fixture");
  assert(credentials[1], "Registered-Space acceptance requires a distinct Dex fixture account");
}
const nativeSpaceJourney = twoSpaceSmoke || crossSpaceDragSmoke || registeredTabSmoke || localMoveUiSmoke;

function openssl(args: string[], stdin?: Uint8Array): Buffer {
  const result = Bun.spawnSync(["openssl", ...args], { stdin });
  assert.equal(result.exitCode, 0, "OpenSSL fixture operation failed");
  return Buffer.from(result.stdout);
}

function spki(certPath: string): string {
  const publicKey = openssl(["x509", "-in", certPath, "-noout", "-pubkey"]);
  const der = openssl(["pkey", "-pubin", "-outform", "DER"], publicKey);
  return createHash("sha256").update(der).digest("base64");
}

async function evaluate<T>(cdp: CdpConnection, expression: string): Promise<T> {
  const response = await cdp.call("Runtime.evaluate", {
    expression, returnByValue: true, awaitPromise: true,
  });
  assert(!response.exceptionDetails, "Browser evaluation failed (expression redacted)");
  return response.result?.value as T;
}

async function click(cdp: CdpConnection, id: string): Promise<void> {
  await clickViewerElement(cdp, `#${id}`);
}

async function trustedClick(cdp: CdpConnection, point: { x: number; y: number }): Promise<void> {
  await cdp.call("Input.dispatchMouseEvent", { type: "mouseMoved", ...point });
  for (const type of ["mousePressed", "mouseReleased"]) {
    await cdp.call("Input.dispatchMouseEvent", { type, ...point, button: "left", clickCount: 1 });
  }
}

async function clickViewerElement(cdp: CdpConnection, selector: string): Promise<void> {
  const point = await waitFor(() => evaluate<{ x: number; y: number } | null>(cdp, `(() => {
    const element = document.querySelector(${JSON.stringify(selector)});
    if (!element || element.matches(':disabled') || document.visibilityState !== 'visible') return null;
    element.scrollIntoView({block: 'center', inline: 'center'});
    const rect = element.getBoundingClientRect();
    const x = (rect.left + rect.right) / 2;
    const y = (rect.top + rect.bottom) / 2;
    return element.contains(document.elementFromPoint(x, y)) ? {x, y} : null;
  })()`), "clickable viewer control " + selector);
  assert(point);
  await trustedClick(cdp, point);
}

async function typeViewerText(cdp: CdpConnection, text: string): Promise<void> {
  await cdp.call("Input.insertText", { text });
}

async function selectViewerText(cdp: CdpConnection): Promise<void> {
  const modifier = process.platform === "darwin" ? 4 : 2;
  await cdp.call("Input.dispatchKeyEvent", {
    type: "keyDown", key: "a", code: "KeyA", modifiers: modifier, windowsVirtualKeyCode: 65,
    ...(process.platform === "darwin" ? { commands: ["selectAll"] } : {}),
  });
  await cdp.call("Input.dispatchKeyEvent", {
    type: "keyUp", key: "a", code: "KeyA", modifiers: modifier, windowsVirtualKeyCode: 65,
  });
}

async function clearSelectedViewerText(cdp: CdpConnection): Promise<void> {
  await cdp.call("Input.dispatchKeyEvent", {
    type: "keyDown", key: "Backspace", code: "Backspace", windowsVirtualKeyCode: 8,
  });
  await cdp.call("Input.dispatchKeyEvent", {
    type: "keyUp", key: "Backspace", code: "Backspace", windowsVirtualKeyCode: 8,
  });
}

async function viewerPointForRemotePixel(
  cdp: CdpConnection,
  remoteX: number,
  remoteY: number,
): Promise<{ x: number; y: number }> {
  return evaluate<{ x: number; y: number }>(cdp, `(() => {
    const canvas = document.querySelector('#surface');
    canvas.scrollIntoView({block: 'center', inline: 'center'});
    const rect = canvas.getBoundingClientRect();
    const scale = Math.min(rect.width / canvas.width, rect.height / canvas.height);
    const width = canvas.width * scale, height = canvas.height * scale;
    const [viewportWidth, viewportHeight] = document.querySelector('#remote-viewport')
      .textContent.split(' × ').map(Number);
    return {x: rect.left + (rect.width - width) / 2 + ${remoteX} / viewportWidth * width,
      y: rect.top + (rect.height - height) / 2 + ${remoteY} / viewportHeight * height};
  })()`);
}

async function dragRemote(
  cdp: CdpConnection,
  fromX: number,
  fromY: number,
  toX: number,
  toY: number,
): Promise<void> {
  const start = await viewerPointForRemotePixel(cdp, fromX, fromY);
  const end = await viewerPointForRemotePixel(cdp, toX, toY);
  await cdp.call("Input.dispatchMouseEvent", { type: "mouseMoved", ...start });
  await cdp.call("Input.dispatchMouseEvent", {
    type: "mousePressed", ...start, button: "left", buttons: 1, clickCount: 1,
  });
  for (let step = 1; step <= 8; step++) {
    const fraction = step / 8;
    await cdp.call("Input.dispatchMouseEvent", {
      type: "mouseMoved", x: start.x + (end.x - start.x) * fraction,
      y: start.y + (end.y - start.y) * fraction, button: "left", buttons: 1,
    });
  }
  await cdp.call("Input.dispatchMouseEvent", {
    type: "mouseReleased", ...end, button: "left", clickCount: 1,
  });
}

async function scrollRemote(cdp: CdpConnection, deltaX: number, deltaY: number): Promise<void> {
  const viewport = await evaluate<string>(cdp, "document.querySelector('#remote-viewport').textContent");
  const [width, height] = viewport.split(" × ").map(Number);
  const point = await viewerPointForRemotePixel(cdp, width / 2, height / 2);
  await cdp.call("Input.dispatchMouseEvent", {
    type: "mouseWheel", ...point, deltaX, deltaY,
  });
}

function nativeViewerDriver(cdp: CdpConnection, workerObserver?: CdpConnection): NativeViewerDriver {
  const readServerFramePhaseEvents = async (): Promise<Array<Record<string, unknown>>> => {
    if (!clientOnly) {
      const phaseGlobal = globalThis as typeof globalThis & {
        __cloudChromeTestFramePhaseEvents?: Array<Record<string, unknown>>;
      };
      return [...phaseGlobal.__cloudChromeTestFramePhaseEvents ?? []];
    }
    const output = Bun.spawnSync(["ssh", "-F", process.env.CLOUD_CHROME_TEST_SSH_CONFIG!,
      process.env.CLOUD_CHROME_TEST_SSH_TARGET!,
      "grep '^CLOUD_CHROME_TEST_FRAME_PHASE ' ~/ci-fixture/native-login/logs/control-plane.log || true"], {
      stdout: "pipe", stderr: "ignore", timeout: 15_000,
    });
    if (output.exitCode !== 0) throw new Error("Could not retrieve private viewer frame timing metadata");
    return output.stdout.toString().split("\n").flatMap(line => {
      const prefix = "CLOUD_CHROME_TEST_FRAME_PHASE ";
      if (!line.startsWith(prefix)) return [];
      try { return [JSON.parse(line.slice(prefix.length)) as Record<string, unknown>]; }
      catch { return []; }
    });
  };
  return {
    evaluate: <T>(expression: string) => evaluate<T>(cdp, expression),
    ...(framePhaseProbeEnabled ? {
      traceWorkerFrames: (measure: () => Promise<NativeViewerLatencyReport>) =>
        withWorkerFrameTrace(measure, clientOnly ? { sshConfig: process.env.CLOUD_CHROME_TEST_SSH_CONFIG!,
          sshTarget: process.env.CLOUD_CHROME_TEST_SSH_TARGET! } : { port: server!.runtime!.cdpPort! }),
      installFramePhaseProbe: async () => {
        const installed = await evaluate<boolean>(cdp, "!!window.__cloudChromeFramePhaseProbe");
        assert(installed, "Frame timing probe was not installed before the viewer registered its WSS listener");
      },
      clearFramePhaseProbe: async () => {
        await evaluate<boolean>(cdp, "window.__cloudChromeFramePhaseProbe.clear(); true");
      },
      framePhaseProbeSnapshot: () => evaluate<FramePhaseClientRecords>(cdp,
        "window.__cloudChromeFramePhaseProbe.snapshot()"),
      serverFramePhaseCursor: async () => {
        const events = await readServerFramePhaseEvents();
        return events.reduce((max, event) => typeof event.eventSequence === "number"
          ? Math.max(max, event.eventSequence) : max, 0);
      },
      serverFramePhaseEventsSince: async (cursor: number) =>
        (await readServerFramePhaseEvents()).filter(event =>
          typeof event.eventSequence === "number" && event.eventSequence > cursor),
      sameKernelClock: !clientOnly && process.platform === "linux",
    } : {}),
    ...(workerObserver === undefined ? {} : {
      workerTitle: () => evaluate<string>(workerObserver, "document.title"),
      armWorkerTitleProbe: async (suffix: string) => {
        await evaluate<boolean>(workerObserver, `(() => {
          window.__nativeWorkerTitleAt = null;
          const suffix = ${JSON.stringify(suffix)};
          const record = () => {
            if (window.__nativeWorkerTitleAt === null && document.title.endsWith(suffix)) {
              window.__nativeWorkerTitleAt = Date.now();
              observer.disconnect();
            }
          };
          const observer = new MutationObserver(record);
          observer.observe(document.querySelector('title'),
            {childList:true, characterData:true, subtree:true});
          record();
          return true;
        })()`);
      },
      workerTitleProbe: () => evaluate<number | null>(workerObserver, "window.__nativeWorkerTitleAt"),
    }),
    clickElement: selector => clickViewerElement(cdp, selector),
    typeText: text => typeViewerText(cdp, text),
    setComposition: async text => {
      await cdp.call("Input.imeSetComposition", {
        text, selectionStart: text.length, selectionEnd: text.length,
      });
    },
    selectAll: () => selectViewerText(cdp),
    clearSelectedText: () => clearSelectedViewerText(cdp),
    clickRemotePoint: async (x, y) => trustedClick(cdp, await viewerPointForRemotePixel(cdp, x, y)),
    dragRemote: (fromX, fromY, toX, toY) => dragRemote(cdp, fromX, fromY, toX, toY),
    resizeClientWindow: async () => {
      const { windowId, bounds } = await cdp.call("Browser.getWindowForTarget");
      assert(Number.isSafeInteger(windowId) && Number.isFinite(bounds?.width), "Missing viewer window bounds");
      if (bounds.windowState !== "normal") {
        await cdp.call("Browser.setWindowBounds", { windowId, bounds: { windowState: "normal" } });
      }
      const width = bounds.width >= 1000 ? 900 : 1100;
      await cdp.call("Browser.setWindowBounds", { windowId, bounds: { width } });
    },
    scrollRemote: (deltaX, deltaY) => scrollRemote(cdp, deltaX, deltaY),
  };
}

async function connectWorkerPageObserver(cdpPort: number, url: string): Promise<CdpConnection> {
  const targets = await waitFor(async () => {
    const response = await fetch(`http://127.0.0.1:${cdpPort}/json/list`);
    const pages = await response.json() as Array<{url: string; webSocketDebuggerUrl: string; type: string}>;
    return pages.find(page => page.type === "page" && page.url === url);
  }, "worker page DevTools target");
  assert(targets);
  const observer = await connectCdp(targets.webSocketDebuggerUrl);
  await observer.call("Runtime.enable");
  return observer;
}

async function openLocalFilePanel(cdp: CdpConnection, path: string): Promise<void> {
  chooserBackendNodeId = undefined;
  const chooserCountBeforeClick = chooserOpenedCount;
  await cdp.call("Page.bringToFront");
  const point = await waitFor(() => evaluate<{ x: number; y: number } | null>(cdp, `(() => {
    const input = document.querySelector('#local-file');
    if (!input || input.disabled || document.visibilityState !== 'visible') return null;
    input.scrollIntoView({block:'center'});
    const rect = input.getBoundingClientRect();
    const x = rect.left + 25;
    const y = (rect.top + rect.bottom) / 2;
    return document.elementFromPoint(x, y) === input ? {x, y} : null;
  })()`), "visible, enabled local file chooser control");
  assert(point);
  await trustedClick(cdp, point);
  if (macNativePicker) {
    await waitFor(async () => chooserOpenedCount > chooserCountBeforeClick,
      "native macOS file chooser opened");
    const picker = macNativePicker;
    await waitFor(async () => picker.pickerState(path).sheets > 0, "visible native file panel");
  }
}

async function selectLocalFile(cdp: CdpConnection, path: string): Promise<void> {
  await openLocalFilePanel(cdp, path);
  if (macNativePicker) {
    macNativePicker.selectFile(path);
    return;
  }
  const backendNodeId = await waitFor(async () => chooserBackendNodeId, "native file chooser");
  assert(backendNodeId);
  await cdp.call("DOM.setFileInputFiles", { backendNodeId, files: [path] });
}

async function clickRemotePoint(
  cdp: CdpConnection,
  remoteX: number,
  remoteY: number,
): Promise<void> {
  await trustedClick(cdp, await viewerPointForRemotePixel(cdp, remoteX, remoteY));
}

const sockets: WebSocket[] = [];
const webSocketHandshakes: number[] = [];
const localDownloadEvents: string[] = [];
const uploadBytes = new Uint8Array([128, 0, 1, 3, 255]);
const downloadBytes = new Uint8Array([0, 33, 255, 64, 128]);
let chooserBackendNodeId: number | undefined;
let chooserOpenedCount = 0;
let viewerExecutionContextsCleared = false;
let viewerTopLevelNavigationUrl: string | undefined;
let server: Awaited<ReturnType<typeof createStandaloneControlPlaneAsync>> | undefined;
let workerAccessToken: string | undefined;
let browser: ReturnType<typeof Bun.spawn> | undefined;
let macNativePicker: ReturnType<typeof macosBrowserInput> | undefined;
let xvfb: ReturnType<typeof Bun.spawn> | undefined;
let x11WindowManager: ReturnType<typeof Bun.spawn> | undefined;
let browserEnv: Record<string, string | undefined> = process.env;
let caddyStarted = false;
let fixture: ReturnType<typeof Bun.serve> | undefined;
let bridgeSecret: ReturnType<typeof createNativeBridgeSecretFile> | undefined;
let nativeCommandGate: NativeCommandGateServer | undefined;
let nativeCommandGateControl: NativeCommandGateControl | undefined;
let cleanupSdkMembership: (() => Promise<void>) | undefined;

class RendererControlsOnlyComplete extends Error {}

let latencyFailure: Error | undefined;
let clientGraphics: { gpuCompositing: string; rasterization: string } | undefined;
type FailedNativeViewerNetworkProfileReport = {
  phase: "bandwidth-loss-visible-input";
  window: "registered-viewer";
  status: "failed";
  failureStep: string;
} & Partial<NativeViewerNetworkProfileReport>;
type NativeLatencyPhase = NativeViewerLatencyReport | {
  phase: string;
  window: "registered-viewer";
  recoveryMs: number;
  thresholdMs: null;
  passed: null;
} | NativeViewerNetworkProfileReport | FailedNativeViewerNetworkProfileReport;
const nativeLatencyPhases: NativeLatencyPhase[] = [];
async function writeNativeLatencyReport(report: NativeLatencyPhase): Promise<void> {
  const reportPath = process.env.CLOUD_CHROME_TEST_LATENCY_REPORT;
  nativeLatencyPhases.push(report);
  if (reportPath) {
    assert(reportPath.startsWith("/"), "Latency report path must be absolute");
    const artifact = {
      schemaVersion: 1,
      platform: process.platform,
      clientGraphics,
      phases: nativeLatencyPhases,
    };
    await writeFile(reportPath, `${JSON.stringify(artifact, null, 2)}\n`, { mode: 0o600 });
    console.log("Native latency artifact updated");
  }
  if (framePhaseProbeEnabled && "samples" in report) {
    const pipeline = report.framePipeline;
    assert(pipeline, `Missing frame timing for ${report.phase}`);
    const counts = {
      ...pipeline.counts,
      websocketRtt: pipeline.viewerWebSocketControlRttMs.count,
      vizCopyOutput: pipeline.workerNativeStages?.vizCopyOutputMs.count ?? 0,
      jpegEncode: pipeline.workerNativeStages?.jpegEncodeMs.count ?? 0,
    };
    for (const [stage, count] of Object.entries(counts)) {
      assert(count > 0, `Missing ${stage} timing for ${report.phase}`);
    }
  }
}

try {
  if (process.platform === "linux") {
    xvfb = Bun.spawn(["Xvfb", "-displayfd", "1", "-screen", "0", "1280x800x24", "-nolisten", "tcp"], {
      stdout: "pipe", stderr: "pipe",
    });
    const xvfbStdout = xvfb.stdout;
    assert(xvfbStdout && typeof xvfbStdout !== "number", "Could not capture disposable Xvfb display number");
    const reader = xvfbStdout.getReader();
    let displayText = "";
    while (!displayText.includes("\n")) {
      const { done, value } = await reader.read();
      assert(!done, "Disposable Xvfb exited before allocating a clipboard display");
      displayText += new TextDecoder().decode(value);
      assert(displayText.length < 32, "Xvfb returned an invalid display number");
    }
    const displayNumber = displayText.split("\n", 1)[0];
    assert(/^\d+$/.test(displayNumber), "Xvfb returned an invalid display number");
    browserEnv = { ...process.env, DISPLAY: `:${displayNumber}` };
    if (nativeSpaceJourney || sidebarTabCheck) browserEnv.ACCESSIBILITY_ENABLED = "1";
    process.env.DISPLAY = browserEnv.DISPLAY;
    if (crossSpaceDragSmoke) {
      const manager = process.env.CLOUD_CHROME_TEST_X11_WINDOW_MANAGER ?? "openbox";
      x11WindowManager = Bun.spawn([manager], {
        stdin: "ignore", stdout: "ignore", stderr: "ignore", env: browserEnv,
      });
      await Bun.sleep(250);
      assert.equal(x11WindowManager.exitCode, null,
        "The isolated X11 window manager exited before native cross-Space acceptance started");
    }
    console.log("Using an isolated Xvfb display for device clipboard verification");
  }
  const caddyFile = join(scratch, "Caddyfile");
  let pins = "";
  const suppliedPins = process.env.CLOUD_CHROME_TEST_CERT_SPKI_PINS?.split(",")
    .map(pin => pin.trim()).filter(Boolean) ?? [];
  if (!clientOnly) {
    const certPath = join(scratch, "worker.crt");
    localWorkerCertificatePath = certPath;
    const keyPath = join(scratch, "worker.key");
    openssl(["req", "-new", "-newkey", "rsa:2048", "-nodes", "-x509", "-days", "1",
      "-subj", "/CN=127.0.0.1", "-addext", "subjectAltName=IP:127.0.0.1",
      "-keyout", keyPath, "-out", certPath]);
    localWorkerCertificate = Bun.file(certPath);
    suppliedPins.push(spki(issuerCertificate!));
    suppliedPins.push(spki(certPath));
    await writeFile(caddyFile, `{
  admin off
  auto_https disable_redirects
}
https://127.0.0.1:${caddyPort} {
  bind 127.0.0.1
  tls /run/fixture/worker.crt /run/fixture/worker.key
  @product_or_viewer path /product/* /viewer/session
  handle @product_or_viewer {
    reverse_proxy 127.0.0.1:__GATE_PORT__ {
      header_up X-Forwarded-Host {http.request.hostport}
    }
  }
  handle {
    reverse_proxy 127.0.0.1:__CONTROL_PORT__
  }
}
`, { mode: 0o600 });
  }
  if (issuerCertificate) suppliedPins.push(spki(issuerCertificate));
  pins = [...new Set(suppliedPins)].join(",");

  let productProvider: OpenIdLoginProvider | undefined;
  if (!clientOnly) {
    workerAccessToken = crypto.randomUUID();
    productProvider = await OpenIdLoginProvider.discover({
      issuer, clientId: "cloud-chromium", redirectUri,
    });
    const preflight = await productProvider.beginLogin({ redirectUri: redirectUri.href });
    const ownerSession = await productProvider.completeLogin(dexCallback(
      preflight, await authorizeDex(preflight, credentials[0], issuer)));
    if (nativeSpaceJourney) bridgeSecret = createNativeBridgeSecretFile();

    fixture = serveNativeViewerFixture(0);

    server = await createStandaloneControlPlaneAsync({
      runtime: "chromium", hostname: "127.0.0.1", port: 0,
      authToken: workerAccessToken,
      chromeBinary: workerBinary!,
      workerLocation: "cloud",
      userDataRoot: join(scratch, "worker-profiles"),
      noSandbox: true,
      startupTimeoutMs: 20_000,
      productIdentityProvider: productProvider,
      principalId: ownerSession.subjectId,
      ...(nativeSpaceJourney ? { nativeBridgeToken: readNativeBridgeSecretFile(bridgeSecret!.path) } : {}),
    });
    const controlPort = new URL(server.commandUrl).port;
    nativeCommandGate = await serveNativeCommandGate(0, server.commandUrl.href,
      join(scratch, "native-command-gate"), gatewayOrigin!);
    await writeFile(caddyFile, (await Bun.file(caddyFile).text())
      .replace("__CONTROL_PORT__", controlPort)
      .replace("__GATE_PORT__", String(nativeCommandGate.port)), { mode: 0o600 });
    const namespaceContainer = process.env.CLOUD_CHROME_TEST_NETWORK_NAMESPACE_CONTAINER;
    const caddy = Bun.spawnSync([
      "docker", "run", "--rm", "--detach", "--name", caddyName,
      "--network", namespaceContainer ? `container:${namespaceContainer}` : "host",
      "--mount", `type=bind,src=${scratch},dst=/run/fixture,readonly`,
      "--mount", `type=bind,src=${caddyFile},dst=/etc/caddy/Caddyfile,readonly`,
      caddyImage, "caddy", "run", "--config", "/etc/caddy/Caddyfile",
    ]);
    assert.equal(caddy.exitCode, 0,
      `Could not start temporary local TLS gateway (${caddy.exitCode}): ${caddy.stderr.toString().slice(0, 512)}`);
    caddyStarted = true;
    await waitFor(async () => {
    assert(localWorkerCertificatePath);
    const probe = Bun.spawn(["curl", "--silent", "--show-error", "--cacert", localWorkerCertificatePath, "--max-time", "2",
        `${gatewayOrigin}/healthz`], {
        stdout: "pipe", stderr: "ignore",
      });
      const [exitCode, output] = await Promise.all([
        probe.exited,
        new Response(probe.stdout).text(),
      ]);
      return exitCode === 0 && output.includes("ok");
    }, "TLS gateway health route");
    await waitFor(async () => {
        const probe = Bun.spawn(["curl", "--silent", "--show-error", "--max-time", "2",
          `http://127.0.0.1:${nativeCommandGate!.port}/healthz`], {
          stdout: "pipe", stderr: "ignore",
        });
        const [exitCode, output] = await Promise.all([
          probe.exited,
          new Response(probe.stdout).text(),
        ]);
        return exitCode === 0 && output.includes("ok");
      }, "private native command gate");
  }

  const profile = join(scratch, "viewer-profile");
  const defaultDownloads = join(scratch, "default-downloads");
  if (process.platform === "darwin") await promptForMacDownloads(profile, defaultDownloads);
  const bridgeFile = bridgeSecret?.path ?? process.env.CLOUD_CHROME_TEST_BRIDGE_FILE;
  if (nativeSpaceJourney) assert(bridgeFile, "Native pairing needs its private bridge-token file");
  const browserArgs = [
    browserBinary, ...(!clientOnly ? ["--no-sandbox"] : []),
    "--no-first-run", "--no-default-browser-check", "--remote-allow-origins=*",
    ...(process.platform === "linux" ? ["--ozone-platform=x11", "--disable-gpu"] : []),
    ...((localMoveUiSmoke || (process.platform === "linux" && (nativeSpaceJourney || sidebarTabCheck)))
      ? ["--force-renderer-accessibility"] : []),
    "--enable-features=CloudChromeRemoteViewer", "--allow-chrome-scheme-url",
    `--user-data-dir=${profile}`, "--remote-debugging-port=0",
    ...(process.env.CLOUD_CHROME_TEST_HOST_RESOLVER_RULES
      ? [`--host-resolver-rules=${process.env.CLOUD_CHROME_TEST_HOST_RESOLVER_RULES}`]
      : []),
    ...(pins ? [`--ignore-certificate-errors-spki-list=${pins}`] : []),
    ...(nativeSpaceJourney ? [`--cloud-chrome-native-bridge-token-file=${bridgeFile!}`] : []),
    `--cloud-chrome-remote-worker-origin=${gatewayOrigin}`,
    `--cloud-chrome-product-origin=${gatewayOrigin}`,
    `--cloud-chrome-product-issuer=${issuer.href.replace(/\/$/, "")}`,
    "chrome://cloud-chrome-remote/",
  ];
  const launchBrowser = () => Bun.spawn(browserArgs, {
    stdin: "ignore", stdout: "ignore", stderr: "ignore", env: browserEnv,
  });
  browser = launchBrowser();
  if (process.platform === "darwin") {
    assert(browser.pid, "Native browser process is unavailable for the macOS file chooser");
    macNativePicker = macosBrowserInput(scratch, browser.pid);
  }

  const readDebugPort = async (launched: ReturnType<typeof launchBrowser>) => {
    const debugPortFile = join(profile, "DevToolsActivePort");
    const debugPortText = await waitFor(async () => {
      if (launched.exitCode !== null || launched.signalCode !== null) {
        throw new Error(`Viewer exited before publishing its diagnostic port (exit ${launched.exitCode}, signal ${launched.signalCode})`);
      }
      const file = Bun.file(debugPortFile);
      return await file.exists() ? (await file.text()).split("\n")[0] : undefined;
    }, "viewer DevTools port");
    assert(debugPortText && /^\d+$/.test(debugPortText), "Browser wrote an invalid DevTools port");
    return Number(debugPortText);
  };
  let debugPort = await readDebugPort(browser);
  const pages = () => fetch(`http://127.0.0.1:${debugPort}/json/list`)
    .then(response => response.json()) as Promise<Array<{
      id: string; title: string; url: string; webSocketDebuggerUrl: string; type: string;
    }>>;
  const firstPage = await waitFor(async () =>
    (await pages()).find(page => page.type === "page"), "initial browser page");
  assert(firstPage);
  const viewer = await connectCdp(firstPage.webSocketDebuggerUrl);
  sockets.push(viewer.socket);
  await viewer.call("Page.enable");
  if (framePhaseProbeEnabled) {
    await viewer.call("Page.addScriptToEvaluateOnNewDocument", {
      source: nativeViewerFramePhaseProbeScript,
    });
  }
  if (firstPage.url !== "chrome://cloud-chrome-remote/") {
    await viewer.call("Page.navigate", { url: "chrome://cloud-chrome-remote/" });
  } else if (framePhaseProbeEnabled) {
    // This is before product sign-in/pairing. Reloading ensures probe hooks run
    // before the viewer attaches its WebSocket message listener.
    await viewer.call("Page.reload");
  }
  const viewerPage = await waitFor(async () =>
    (await pages()).find(page => page.url === "chrome://cloud-chrome-remote/"), "native viewer page");
  assert(viewerPage);
  nativeCommandGateControl = clientOnly
    ? sshNativeCommandGate(process.env.CLOUD_CHROME_TEST_SSH_CONFIG!,
      process.env.CLOUD_CHROME_TEST_SSH_TARGET!)
    : nativeCommandGate;
  assert(nativeCommandGateControl, "Private product observation proxy is unavailable");
  await viewer.call("Page.bringToFront");
  const browserVersion = await fetch(`http://127.0.0.1:${debugPort}/json/version`).then(response => response.json()) as {
    webSocketDebuggerUrl: string;
  };
  const browserControl = await connectCdp(browserVersion.webSocketDebuggerUrl);
  if (process.env.CLOUD_CHROME_TEST_LATENCY_REPORT) {
    // Record only the effective Chromium feature states, excluding device and driver details.
    const info = await browserControl.call("SystemInfo.getInfo").catch(() => undefined);
    const features = info?.gpu?.featureStatus;
    clientGraphics = {
      gpuCompositing: features?.gpu_compositing ?? "unavailable",
      rasterization: features?.rasterization ?? "unavailable",
    };
  }
  sockets.push(browserControl.socket);
  await browserControl.call("Browser.grantPermissions", {
    origin: "chrome://cloud-chrome-remote",
    permissions: ["clipboardReadWrite", "clipboardSanitizedWrite"],
  });
  await viewer.call("Network.enable");
  await viewer.call("Log.enable");
  await viewer.call("Page.enable");
  await viewer.call("Runtime.enable");
  if (framePhaseProbeEnabled) {
    await waitFor(() => evaluate<boolean>(viewer,
      "document.readyState === 'complete' && !!window.__cloudChromeFramePhaseProbe"),
    "viewer frame timing probe installed before its WSS listener");
  }
  let rendererAuthorizationHeaderSeen = false;
  const downloadDirectory = join(scratch, "downloads");
  const uploadPath = join(scratch, "viewer-upload.bin");
  const oversizedPath = join(scratch, "viewer-upload-oversized.bin");
  await mkdir(downloadDirectory);
  await writeFile(uploadPath, uploadBytes);
  await writeFile(oversizedPath, new Uint8Array(256 * 1024 + 1));
  viewer.onEvent((method, params) => {
    if (method === "Network.requestWillBeSentExtraInfo") {
      rendererAuthorizationHeaderSeen ||= Object.keys(params.headers ?? {})
        .some(name => name.toLowerCase() === "authorization");
    } else if (method === "Network.webSocketHandshakeResponseReceived") {
      webSocketHandshakes.push(params.response.status);
    } else if (method === "Page.fileChooserOpened") {
      chooserOpenedCount += 1;
      chooserBackendNodeId = params.backendNodeId;
    } else if (method === "Page.downloadWillBegin" || method === "Browser.downloadWillBegin" ||
               method === "Page.downloadProgress" || method === "Browser.downloadProgress") {
      localDownloadEvents.push(method + ":" + (params.state ?? "started"));
    } else if (method === "Runtime.executionContextsCleared") {
      viewerExecutionContextsCleared = true;
    } else if (method === "Page.frameNavigated" && !params.frame.parentId) {
      viewerTopLevelNavigationUrl = params.frame.url;
    }
  });
  await viewer.call("Page.enable", { enableFileChooserOpenedEvent: true });
  if (process.platform !== "darwin") {
    await viewer.call("Page.setInterceptFileChooserDialog", { enabled: true });
  }
  if (process.platform !== "darwin") {
    await viewer.call("Browser.setDownloadBehavior", {
      behavior: "allow", downloadPath: downloadDirectory, eventsEnabled: true,
    });
  }
  const browserSessionStart = await nativeCommandGateControl.sessionCount();

  if (legacyViewerTestAdapter) {
    await waitFor(() => evaluate<boolean>(viewer,
      `document.readyState === 'complete' && !!document.querySelector('#access-token') &&
        !!document.querySelector('#port')`), "legacy viewer controls for renderer-only harness");
    console.log("Using the private legacy token adapter only to exercise renderer controls; no login acceptance claimed");
  } else {
    await waitFor(() => evaluate<boolean>(viewer,
      `document.readyState === 'complete' && !!document.querySelector('#sign-in')`), "viewer auth controls");
    assert.equal(await evaluate<boolean>(viewer, `!!document.querySelector('#access-token')`), false,
      "The viewer must not ask the user to paste a bearer");
    await click(viewer, "sign-in");

    const authPage = await waitFor(async () =>
      (await pages()).find(page => page.type === "page" && page.url.startsWith(issuer.origin + "/dex/auth")),
    "Dex authorization tab");
    assert(authPage);
    const auth = await connectCdp(authPage.webSocketDebuggerUrl);
    sockets.push(auth.socket);
    await auth.call("Runtime.enable");
    await waitFor(async () => evaluate<boolean>(auth,
      `document.readyState === 'complete' && !!document.querySelector('input[type=password]')`),
    "Dex login form");
    await evaluate(auth, `(() => {
      const inputs = [...document.querySelectorAll('input')];
      const account = inputs.find(input => ['email','login','username'].includes(input.name.toLowerCase()) || input.type === 'email') ||
        inputs.find(input => input.type !== 'password' && input.type !== 'hidden');
      const password = inputs.find(input => input.type === 'password');
      if (!account || !password) throw new Error('Dex login form fields not found');
      account.value = ${JSON.stringify(credentials[0].email)};
      password.value = ${JSON.stringify(credentials[0].password)};
      account.dispatchEvent(new Event('input', {bubbles:true}));
      password.dispatchEvent(new Event('input', {bubbles:true}));
      document.querySelector('form')?.requestSubmit();
      return true;
    })()`);
    await waitFor(() => evaluate<boolean>(viewer,
      `document.querySelector('#account-status').textContent.startsWith('Signed in')`),
    "native Dex callback and product session", 25_000);
    const callbackPage = await waitFor(async () =>
      (await pages()).find(page => page.webSocketDebuggerUrl === authPage.webSocketDebuggerUrl &&
        page.url === "http://127.0.0.1:49152/complete"), "clean loopback completion page");
    assert(callbackPage);
    assert.equal(new URL(callbackPage.url).search, "", "Authorization code stayed in callback URL");
    console.log("PASS browser sign-in uses Dex, state-checked loopback callback, and no pasted bearer");
  }

  async function selectViewerAfterLogin() {
    await viewer.call("Page.bringToFront");
    await waitFor(() => evaluate<boolean>(viewer, "document.visibilityState === 'visible'"),
      "selected native viewer after returning from Dex");
  }
  await selectViewerAfterLogin();

  if (nativeSpaceJourney) {
    assert(browser?.pid, "Native browser process is unavailable for OS input acceptance");
    const device = spaceWindowInput(scratch, browser.pid);
    const site = fixture?.url.href ?? process.env.CLOUD_CHROME_TEST_REMOTE_URL;
    assert(site, "Ordinary native profile website fixture is required");
    assert(bridgeFile, "Native pairing needs its private bridge-token file");
    const nativeBridgeToken = readNativeBridgeSecretFile(bridgeFile);

    async function productRequest<T>(
      path: string, body: object, status: number, sessionId?: string, nativeBridge = false,
    ): Promise<T> {
      const response = await gatewayFetch(new URL(path, gatewayOrigin!), {
        method: "POST", redirect: "error", credentials: "omit", signal: AbortSignal.timeout(60_000),
        headers: {
          "content-type": "application/json",
          ...(sessionId ? { authorization: `Bearer ${sessionId}` } : {}),
          ...(nativeBridge ? { "x-cloud-chrome-native-bridge": nativeBridgeToken } : {}),
        },
        body: JSON.stringify(body),
      });
      assert.equal(response.status, status, `Product test request failed for ${path}`);
      return await response.json() as T;
    }
    async function authenticate(user: FixtureLogin): Promise<ProductSession> {
      const flow = await productRequest<LoginStart>("/product/login/start",
        { redirectUri: redirectUri.href }, 201);
      return productRequest<ProductSession>("/product/login/complete",
        dexCallback(flow, await authorizeDex(flow, user, issuer)), 201);
    }
    const owner = await authenticate(credentials[0]!);
    const agent = localMoveUiSmoke ? undefined : await authenticate(credentials[1]!);
    if (agent) assert.notEqual(owner.subjectId, agent.subjectId,
      "Distinct owner and agent Dex accounts are required for the two-Space journey");
    async function createLocalProductSpace() {
      const space = await productRequest<{
        spaceId: string; location: string; lease: { epoch: number; runtimeGeneration: number };
      }>("/product/native-spaces/create", {}, 201, owner.sessionId, true);
      assert(space.spaceId && space.location === "local", "Native Space route did not create a local Space");
      assert(Number.isSafeInteger(space.lease.epoch) && space.lease.epoch > 0);
      assert(Number.isSafeInteger(space.lease.runtimeGeneration) && space.lease.runtimeGeneration > 0);
      return space;
    }
    const productA = await createLocalProductSpace();
    const productB = localMoveUiSmoke ? undefined : await createLocalProductSpace();
    if (productB) assert.notEqual(productA.spaceId, productB.spaceId,
      "A and B must be two freshly created product Spaces");

    const windowIdForTarget = async (targetId: string): Promise<number> => {
      const result = await browserControl.call("Browser.getWindowForTarget", { targetId });
      return result.windowId as number;
    };
    const localA = await createLocalSpaceFromSidebar({
      browserUserDataDir: profile, cdp: viewer, pages, windowIdForTarget, device,
    });
    const cdpA = await connectCdp(localA.page.webSocketDebuggerUrl);
    sockets.push(cdpA.socket);
    await cdpA.call("Page.enable");
    await cdpA.call("Page.navigate", { url: "chrome://cloud-chrome-remote/" });
    await waitFor(async () => (await pages()).some(target => target.id === localA.page.id &&
      target.url === "chrome://cloud-chrome-remote/"), "A local Space native UI");
    await cdpA.call("Runtime.enable");

    if (localMoveUiSmoke) {
      const commandGate = clientOnly
        ? sshNativeCommandGate(process.env.CLOUD_CHROME_TEST_SSH_CONFIG!,
          process.env.CLOUD_CHROME_TEST_SSH_TARGET!)
        : nativeCommandGate;
      assert(commandGate, "Native queued-command test gate is unavailable");
      nativeCommandGateControl = commandGate;
      const pairASessionIndex = await commandGate.sessionCount();
      const pairA = await signInAndPairNativeProfile({
        cdp: cdpA, connect: connectCdp, pages, issuer, credential: credentials[0]!,
        productSpaceId: productA.spaceId, label: "Local source Space",
      });
      const ownerSessionId = await waitFor(async () => commandGate.sessionAt(pairASessionIndex),
        "owner session created in native source profile");
      assert(ownerSessionId);

      const destinationSpaceId = clientOnly
        ? process.env.CLOUD_CHROME_TEST_SPACE_ID!
        : server!.spaceId;
      assert(destinationSpaceId, "Cloud destination Space is not configured");
      const destinationLease = await openWorkerSpace(
        gatewayOrigin!, destinationSpaceId, ownerSessionId);
      const spaces = await getProductSpaces(gatewayOrigin!, ownerSessionId);
      const destination = spaces.find(space => space.id === destinationSpaceId);
      assert(destination?.location === "cloud" && destination.lifecycleState === "active",
        "Configured destination must be an active Cloud Space");
      const destinationControl = destination.lease;
      assert(destinationControl?.holder === "human" && destinationControl.heldByYou === true &&
        destinationControl.runtimeGeneration === destinationLease.runtimeGeneration &&
        destinationControl.expiresAtMs !== undefined &&
        destinationControl.expiresAtMs > Date.now(),
      "Cloud destination must have current owner human control");

      const accountAUrl = new URL("/account/a", site).href;
      const accountBUrl = new URL("/account/b", site).href;
      const destinationTransport = new HttpCommandTransport({
        endpoint: new URL("/product/commands", gatewayOrigin!).href,
        fetch: Object.assign((url: RequestInfo | URL, init?: RequestInit | BunFetchRequestInit) => {
          const headers = new Headers(init?.headers);
          headers.set("authorization", `Bearer ${ownerSessionId}`);
          return gatewayFetch(url, { ...init, headers, credentials: "omit", redirect: "error" });
        }, { preconnect: fetch.preconnect }),
      });
      const destinationSpace = new SpaceHandle(new CloudChromeClient(destinationTransport),
        destinationSpaceId, destinationLease.epoch, destinationLease.runtimeGeneration);
      const destinationPages = async () => {
        const receipt = await destinationSpace.listPages();
        assert(receipt.status === "applied", "Owner SDK could not list the Cloud destination");
        return (receipt.result as { pages?: Array<{
          pageId: string; documentGeneration: number; title: string; url: string;
        }> }).pages ?? [];
      };
      const initialDestinationPages = await destinationPages();
      const initialDestinationPage = initialDestinationPages[0];
      assert(initialDestinationPage, "Cloud destination has no ordinary tab for account setup");
      const seededDestination = await destinationSpace.page(
        initialDestinationPage.pageId, initialDestinationPage.documentGeneration).goto(accountBUrl);
      assert(seededDestination.status === "applied", "Could not seed the Cloud account fixture");
      await waitFor(async () => (await destinationPages()).some(page =>
        page.url === accountBUrl && page.title === "Fixture account b"),
      "distinct Cloud website account before move");

      const moveUiCdp = pairA.cdp as unknown as CdpConnection;
      for (const decision of ["confirm", "dismiss"] as const) {
        const draftTitle = `Fixture account a · ${decision} draft`;
        const sourceUrl: string = new URL(`/move-cancel/${crypto.randomUUID()}/page`, site).href;
        await moveUiCdp.call("Page.bringToFront");
        device.newTab();
        device.address();
        device.type(accountAUrl);
        device.enter();
        const sourceTarget = await waitFor(async () =>
          (await pages()).find(page => page.type === "page" && page.url === accountAUrl),
        "ordinary website tab in the paired local Space");
        assert(sourceTarget, "Local move source page did not open");
        const sourceCdp = await connectCdp(sourceTarget.webSocketDebuggerUrl);
        sockets.push(sourceCdp.socket);
        await sourceCdp.call("Page.enable");
        await sourceCdp.call("Runtime.enable");
        await waitFor(async () => evaluate<boolean>(sourceCdp,
          `document.title === "Fixture account a" && location.href === ${JSON.stringify(accountAUrl)}`),
        "distinct local website account before move");
        await sourceCdp.call("Page.navigate", { url: sourceUrl });
        await waitFor(async () => evaluate<boolean>(sourceCdp,
          `document.title === "Fixture account a" && location.href === ${JSON.stringify(sourceUrl)}`),
        "move source page retaining the local account");
        await activateBeforeUnloadFixture(sourceCdp, device, "Activate local source page");
        await evaluate(sourceCdp, `(() => {
          const field = document.querySelector("input[name=draft]");
          field.value = "Local-only state marker";
          document.title = ${JSON.stringify(draftTitle)};
          window.onbeforeunload = event => {
            event.preventDefault();
            event.returnValue = "";
          };
          return true;
        })()`);
        let beforeUnloadDialogOpened = false;
        sourceCdp.onEvent((method, params) => {
          if (method === "Page.javascriptDialogOpening" && params.type === "beforeunload") {
            beforeUnloadDialogOpened = true;
          }
        });

        await moveUiCdp.call("Page.bringToFront");
        if (decision === "confirm") {
          await clickViewerElement(moveUiCdp, "#local-move-panel summary");
          await clickViewerElement(moveUiCdp, "#local-move-refresh");
        } else {
          await clickViewerElement(moveUiCdp, "#local-move-new");
        }
        await waitFor(async () => evaluate<boolean>(moveUiCdp, `(() => {
          const source = document.querySelector("#local-move-source");
          const destination = document.querySelector("#local-move-destination");
          return [...(source?.options ?? [])].some(option => option.textContent === ${JSON.stringify(draftTitle)}) &&
            [...(destination?.options ?? [])].some(option => option.value === ${JSON.stringify(destinationSpaceId)});
        })()`), "local source and active Cloud destination in the native transfer UI");
        await evaluate(moveUiCdp, `(() => {
          const source = document.querySelector("#local-move-source");
          const sourceOption = [...source.options].find(option => option.textContent === ${JSON.stringify(draftTitle)});
          const destination = document.querySelector("#local-move-destination");
          if (!sourceOption || ![...destination.options].some(option => option.value === ${JSON.stringify(destinationSpaceId)})) {
            throw new Error("local move UI options unavailable");
          }
          source.value = sourceOption.value;
          source.dispatchEvent(new Event("change", {bubbles:true}));
          destination.value = ${JSON.stringify(destinationSpaceId)};
          destination.dispatchEvent(new Event("change", {bubbles:true}));
          return true;
        })()`);
        assert(await evaluate<boolean>(sourceCdp,
          `location.href === ${JSON.stringify(sourceUrl)} && document.title === ${JSON.stringify(draftTitle)} &&
           document.querySelector("input[name=draft]").value === "Local-only state marker" &&
           navigator.userActivation.hasBeenActive`), "Local draft or source identity changed before move");
        await evaluate(moveUiCdp, `(() => {
          const message = document.querySelector("#local-move-message");
          window.__sourceCloseMessageAt = null;
          const observer = new MutationObserver(() => {
            if (message.textContent.includes("local tab was closed")) {
              window.__sourceCloseMessageAt = Date.now();
              observer.disconnect();
            }
          });
          observer.observe(message, {childList: true, subtree: true, characterData: true});
          return true;
        })()`);
        await clickViewerElement(moveUiCdp, "#local-move-start");
        await waitFor(async () => beforeUnloadDialogOpened,
          "native beforeunload confirmation from the local source page", 15_000);
        // A real beforeunload prompt pauses the source renderer. The browser
        // target list still exposes the tab while the user decides.
        assert((await pages()).some(page => page.id === sourceTarget.id && page.url === sourceUrl),
          "Source document disappeared before the user confirmed its native beforeunload prompt");
        const decisionAt = await device.answerBeforeUnload(decision);
        if (decision === "dismiss") {
          await waitFor(async () => evaluate<boolean>(moveUiCdp,
            `document.querySelector("#local-move-message").textContent.includes("local tab remains open")`),
          "server-confirmed partial transfer after the source refused closure", 30_000);
          assert((await pages()).some(page => page.id === sourceTarget.id && page.url === sourceUrl),
            "Dismissing beforeunload lost the original tab");
          assert(await evaluate<boolean>(sourceCdp,
            `location.href === ${JSON.stringify(sourceUrl)} && document.title === ${JSON.stringify(draftTitle)} &&
             document.querySelector("input[name=draft]").value === "Local-only state marker"`),
          "Dismissing beforeunload lost the local account or unsaved draft");
          assert.equal(await evaluate(moveUiCdp, "window.__sourceCloseMessageAt"), null,
            "The transfer panel reported a close that the user dismissed");
        } else {
          await waitFor(async () => !(await pages()).some(page => page.id === sourceTarget.id),
            "source WebContents destruction after physical beforeunload confirmation", 25_000);
          await waitFor(async () => evaluate<boolean>(moveUiCdp,
            `document.querySelector("#local-move-message").textContent.includes("local tab was closed")`),
          "server-confirmed local-to-Cloud transfer record", 30_000);

          const closeMessageAt = await evaluate<number | null>(moveUiCdp, "window.__sourceCloseMessageAt");
          assert(closeMessageAt !== null && closeMessageAt >= decisionAt,
            "Transfer UI reported source closure before physical confirmation");
        }
        const settledDestination = await waitFor(async () => {
          const pages = await destinationPages();
          return pages.some(page => page.url === sourceUrl && page.title === "Fixture account b") ? pages : null;
        }, "actual destination Cloud tab retaining its separate account", 30_000);
        assert(settledDestination);
        assert.equal(settledDestination.filter(page => page.url === sourceUrl).length, 1,
          "One transfer created multiple destination tabs");
        assert(settledDestination.some(page => page.pageId === initialDestinationPage.pageId &&
          page.url === accountBUrl && page.title === "Fixture account b"),
        "Transfer replaced the preexisting destination tab");
      }
      console.log("PASS native UI closed the selected source on confirmation and preserved its original tab, account and unsaved draft on dismissal. Each transfer opened one Cloud tab under account B.");
      throw new RendererControlsOnlyComplete();
    }

    const localB = await createLocalSpaceFromSidebar({
      browserUserDataDir: profile, cdp: cdpA, pages, windowIdForTarget, device,
    });
    const cdpB = await connectCdp(localB.page.webSocketDebuggerUrl);
    sockets.push(cdpB.socket);
    await cdpB.call("Page.enable");
    await cdpB.call("Page.navigate", { url: "chrome://cloud-chrome-remote/" });
    await waitFor(async () => (await pages()).some(target => target.id === localB.page.id &&
      target.url === "chrome://cloud-chrome-remote/"), "B local Space native UI");
    await cdpB.call("Runtime.enable");

    const commandGate = clientOnly
      ? sshNativeCommandGate(process.env.CLOUD_CHROME_TEST_SSH_CONFIG!,
        process.env.CLOUD_CHROME_TEST_SSH_TARGET!)
      : nativeCommandGate;
    assert(commandGate, "Native queued-command test gate is unavailable");
    nativeCommandGateControl = commandGate;
    assert(productB, "Two-Space acceptance requires a second local Space");
    assert(agent, "Two-Space acceptance requires a distinct agent account");
    const pairASessionIndex = await commandGate.sessionCount();
    const pairA = await signInAndPairNativeProfile({
      cdp: cdpA, connect: connectCdp, pages, issuer, credential: credentials[0]!,
      productSpaceId: productA.spaceId, label: "Space A",
    });
    const pairASessionId = await waitFor(async () => commandGate.sessionAt(pairASessionIndex),
      "owner session created in native Space A");
    assert(pairASessionId);
    const pairBSessionIndex = await commandGate.sessionCount();
    const pairB = await signInAndPairNativeProfile({
      cdp: cdpB, connect: connectCdp, pages, issuer, credential: credentials[0]!,
      productSpaceId: productB.spaceId, label: "Space B",
    });
    const pairBSessionId = await waitFor(async () => commandGate.sessionAt(pairBSessionIndex),
      "owner session created in native Space B");
    assert(pairBSessionId);
    assert.equal(pairA.epoch, productA.lease.epoch);
    assert.equal(pairA.runtimeGeneration, productA.lease.runtimeGeneration);
    assert.equal(pairB.epoch, productB.lease.epoch);
    assert.equal(pairB.runtimeGeneration, productB.lease.runtimeGeneration);

    if (crossSpaceDragSmoke) {
      await exerciseNativeCrossSpaceDrag({
        browserUserDataDir: profile,
        browserPid: browser.pid,
        chromeBinary: browserBinary!,
        fixtureUrl: site,
        windows: [pairA, pairB],
        pages,
        connect: connectCdp,
        track: cdp => sockets.push(cdp.socket),
        device,
      });
      if (process.platform === "darwin") {
        console.log("PASS hosted packaged-fork native cross-Space drag journey");
      } else {
        console.log("PASS Linux authenticated physical cross-Space drag journey");
      }
      throw new RendererControlsOnlyComplete();
    }
    if (registeredTabSmoke) {
      await exerciseNativeRegisteredSpaceTabReorderAndClose({
        browserUserDataDir: profile,
        browserPid: browser.pid,
        chromeBinary: browserBinary!,
        fixtureUrl: site,
        windows: [pairA, pairB],
        pages,
        connect: connectCdp,
        track: cdp => sockets.push(cdp.socket),
        device,
      });
      console.log("PASS registered-Space native tab reorder/close on Linux");
      throw new RendererControlsOnlyComplete();
    }
    await exerciseNativeTwoSpaceJourney({
      browserUserDataDir: profile,
      productOrigin: gatewayOrigin!,
      gatewayFetch,
      issuer,
      ownerCredential: credentials[0]!,
      connect: connectCdp,
      pages,
      browserPid: browser.pid,
      ownerSessionId: owner.sessionId,
      agentSessionId: agent.sessionId,
      agentSubjectId: agent.subjectId,
      fixtureUrl: site,
      windows: [pairA, pairB],
      chromeBinary: browserBinary!,
      device,
      commandGate,
      bridgeToken: nativeBridgeToken,
      initialUiSessionIds: [pairASessionId, pairBSessionId],
      restartBrowser: async () => {
        const previousBrowser = browser!;
        const previousPid = previousBrowser.pid;
        assert(previousPid);
        for (const socket of sockets) {
          if (socket !== browserControl.socket) socket.close();
        }
        try { await browserControl.call("Browser.close"); } catch { /* close may drop its own CDP socket */ }
        browserControl.socket.close();
        try {
          await withTimeout(previousBrowser.exited, 10_000, "native browser orderly shutdown");
        } catch {
          previousBrowser.kill("SIGTERM");
          await withTimeout(previousBrowser.exited, 20_000, "native browser graceful process exit");
        }
        browser = undefined;
        await rm(join(profile, "DevToolsActivePort"), { force: true });
        assert.equal((await gatewayFetch(new URL("/healthz", gatewayOrigin!))).status, 200,
          "Product/worker gateway did not remain up across the browser restart");
        browser = launchBrowser();
        const newPid = browser.pid;
        assert(newPid, "Browser relaunch did not create a process");
        debugPort = await readDebugPort(browser);
        assert.equal((await gatewayFetch(new URL("/healthz", gatewayOrigin!))).status, 200,
          "Product/worker stopped responding after browser relaunch");
        return { browserPid: newPid, device: spaceWindowInput(scratch, newPid) };
      },
      track: cdp => sockets.push(cdp.socket),
    });
    if (pairA.localTabCdp) sockets.push(pairA.localTabCdp.socket);
    if (pairB.localTabCdp) sockets.push(pairB.localTabCdp.socket);
    console.log("PASS native S2/A3: two fresh local product Spaces, isolated cookies, concurrent trusted input in A, SDK navigation in B, post-takeover trusted A input, fenced queued delivery, fresh observation/regrant, and browser restart");
    throw new RendererControlsOnlyComplete();
  }

  const spaceId = clientOnly ? process.env.CLOUD_CHROME_TEST_SPACE_ID! : server!.spaceId;
  let lease: { epoch: number; runtimeGeneration: number };
  if (clientOnly) {
    const sessionId = await waitFor(async () => nativeCommandGateControl!.sessionAt(browserSessionStart),
      "signed-in owner session before opening the worker Space");
    assert(sessionId);
    lease = await openWorkerSpace(gatewayOrigin, spaceId, sessionId);
  } else {
    lease = server!;
  }
  const connectionValues: Record<string, string> = {
    "#space-id": spaceId,
    "#page-id": clientOnly ? process.env.CLOUD_CHROME_TEST_PAGE_ID! : server!.pageId,
    "#lease-epoch": String(lease.epoch),
    "#runtime-generation": String(lease.runtimeGeneration),
  };
  if (legacyViewerTestAdapter) {
    connectionValues["#port"] = new URL(server!.commandUrl).port;
    connectionValues["#access-token"] = workerAccessToken!;
  }
  await evaluate(viewer, `(() => {
    for (const [selector, value] of Object.entries(${JSON.stringify(connectionValues)})) {
      document.querySelector(selector).value = value;
    }
    document.querySelector('#connection').requestSubmit();
    return true;
  })()`);
  await waitFor(() => evaluate<boolean>(viewer,
    `!document.querySelector('#controls').hidden && !document.querySelector('#surface').hidden &&
      !document.querySelector('#go').disabled`),
  "authenticated controllable remote surface", 25_000);
  await evaluate(viewer, `(() => {
    document.querySelector('#remote-url').value = ${JSON.stringify(
      clientOnly ? process.env.CLOUD_CHROME_TEST_REMOTE_URL : fixture!.url.href)};
    document.querySelector('#navigate').requestSubmit();
    return true;
  })()`);
  await waitFor(() => evaluate<boolean>(viewer,
    `document.querySelector('#remote-title').textContent === 'Native login fixture'`),
  "remote page after product sign-in", 15_000);
  await waitFor(async () => (await pages()).some(target => target.id === viewerPage.id &&
    target.title === "Cloud tab · Control available · Native login fixture"),
  "browser target exposes the signed-in Cloud tab title");
  let workerObserver: CdpConnection | undefined;
  if (!clientOnly) {
    const workerCdpPort = server?.runtime?.cdpPort;
    assert(workerCdpPort, "Standalone worker runtime has no DevTools port for latency diagnosis");
    workerObserver = await connectWorkerPageObserver(workerCdpPort, fixture!.url.href);
    sockets.push(workerObserver.socket);
  }
  await exerciseNativeViewerPage(nativeViewerDriver(viewer, workerObserver), failure => {
    latencyFailure = failure;
    console.error("FAIL", failure.message);
  }, writeNativeLatencyReport);
  if (process.argv.includes("--bandwidth-loss-check")) {
    assert(!legacyViewerTestAdapter, "Network-profile latency requires the authenticated product viewer");
    const profile = { egressRateKbit: 1024, addedDelayMs: 50, lossPercent: 0.5 };
    let failureStep = "control-before";
    let profileApplied = false;
    let traffic: { bytes: number; packets: number; drops: number } | undefined;
    let controlBefore: NativeViewerLatencyReport | undefined;
    let shaped: NativeViewerLatencyReport | undefined;
    let controlAfter: NativeViewerLatencyReport | undefined;
    try {
      controlBefore = await measureNativeViewerInputLatency(
        nativeViewerDriver(viewer, workerObserver), "network-profile-control-before");
      failureStep = "fixture-reset-before-profile";
      await resetViewerFixtureForLatency(viewer);
      failureStep = "profile-apply";
      runViewerNetworkProfile("apply");
      profileApplied = true;
      failureStep = "shaped-measurement";
      shaped = await measureNativeViewerInputLatency(
        nativeViewerDriver(viewer, workerObserver), "bandwidth-loss-visible-input");
      failureStep = "profile-stats";
      traffic = parseViewerTraffic(runViewerNetworkProfile("stats"));
      failureStep = "profile-clear";
      runViewerNetworkProfile("clear");
      profileApplied = false;
      failureStep = "fixture-reset-after-profile";
      await resetViewerFixtureForLatency(viewer);
      failureStep = "control-after";
      controlAfter = await measureNativeViewerInputLatency(
        nativeViewerDriver(viewer, workerObserver), "network-profile-control-after");
    } catch (error) {
      // Capture available counters before clearing; never serialize command output or
      // exception text because the SSH command path can contain private fixture data.
      if (!traffic && profileApplied) {
        try { traffic = parseViewerTraffic(runViewerNetworkProfile("stats")); } catch { /* best effort */ }
      }
      try {
        if (profileApplied) runViewerNetworkProfile("clear");
      } catch { /* Preserve the original test failure. */ }
      const partial: Extract<NativeLatencyPhase, { status: "failed" }> = {
        phase: "bandwidth-loss-visible-input",
        window: "registered-viewer",
        status: "failed",
        failureStep,
        ...profile,
        ...(traffic ? { traffic } : {}),
        ...(controlBefore ? {
          controlBeforeP50Ms: controlBefore.p50Ms,
          controlBeforeP95Ms: controlBefore.p95Ms,
        } : {}),
        ...(shaped ? {
          p50Ms: shaped.p50Ms,
          p95Ms: shaped.p95Ms,
          samplesMs: shaped.samples.map(sample => sample.visibleFrameMs),
        } : {}),
      };
      try { await writeNativeLatencyReport(partial); } catch { /* Keep the original assertion/error. */ }
      throw error;
    }
    assert(controlBefore && shaped && traffic && controlAfter,
      "Network-profile latency phase completed without all measurements");
    await writeNativeLatencyReport({
      phase: "bandwidth-loss-visible-input",
      window: "registered-viewer",
      ...profile,
      traffic,
      controlBeforeP50Ms: controlBefore.p50Ms,
      controlBeforeP95Ms: controlBefore.p95Ms,
      p50Ms: shaped.p50Ms,
      p95Ms: shaped.p95Ms,
      samplesMs: shaped.samples.map((sample) => sample.visibleFrameMs),
      controlAfterP50Ms: controlAfter.p50Ms,
      controlAfterP95Ms: controlAfter.p95Ms,
      recoverySamplesMs: controlAfter.samples.map((sample) => sample.visibleFrameMs),
    });
    if (framePhaseProbeEnabled) {
      for (const measurement of [controlBefore, shaped, controlAfter]) {
        await writeNativeLatencyReport(measurement);
      }
    }
    console.log(`Measured authenticated viewer under egress rate ${profile.egressRateKbit} kbit/s, ` +
      `${profile.addedDelayMs} ms delay, ${profile.lossPercent}% loss: p50/p95 ` +
      `${shaped.p50Ms}/${shaped.p95Ms} ms; adjacent control p50/p95 ` +
      `${controlBefore.p50Ms}/${controlBefore.p95Ms} ms before and ` +
      `${controlAfter.p50Ms}/${controlAfter.p95Ms} ms after (diagnostic; ordinary latency gate unchanged)`);
  }
  if (legacyViewerTestAdapter) {
    if (latencyFailure) throw latencyFailure;
    console.log("PASS isolated renderer controls journey using the compiled legacy viewer control surface");
    throw new RendererControlsOnlyComplete();
  }

  const remoteFixtureUrl = clientOnly
    ? process.env.CLOUD_CHROME_TEST_REMOTE_URL!
    : fixture!.url.href;
  await evaluate(viewer, `(document.querySelector('#file-controls').open = true, true)`);
  const uploadsBeforeSelection = (await readFixtureUpload(remoteFixtureUrl)).count;
  if (macNativePicker) {
    await evaluate(viewer, `(() => {
      const field = document.querySelector('#local-file');
      window.__nativeFileCanceled = false;
      field.addEventListener('cancel', event => { window.__nativeFileCanceled = event.isTrusted; }, {once: true});
      return true;
    })()`);
    await openLocalFilePanel(viewer, uploadPath);
    macNativePicker.cancelFilePicker();
    await waitFor(() => evaluate<boolean>(viewer,
      "window.__nativeFileCanceled && !document.querySelector('#local-file').files.length && document.querySelector('#file-upload').disabled"),
    "trusted native cancellation leaves the viewer file control empty");
  }
  await selectLocalFile(viewer, oversizedPath);
  await waitFor(() => evaluate<boolean>(viewer,
    `document.querySelector('#file-status').textContent.includes('256 KiB')`),
  "oversized file chooser rejection");
  assert.equal(await evaluate<boolean>(viewer,
    `document.querySelector('#local-file').files.length === 0`), true);
  assert.equal((await readFixtureUpload(remoteFixtureUrl)).count, uploadsBeforeSelection,
    "The worker received an upload before the user submitted a valid file");
  await selectLocalFile(viewer, uploadPath);
  await click(viewer, "file-upload");
  await clickRemotePoint(viewer, 60, 38);
  await waitFor(() => evaluate<boolean>(viewer,
    `document.querySelector('#file-status').textContent === 'File selected in the remote tab.'`),
  "remote file field upload");
  const received = await waitFor(async () => {
    const current = await readFixtureUpload(remoteFixtureUrl);
    return current.count > uploadsBeforeSelection ? current : undefined;
  }, "new upload received by the worker", 15_000);
  assert(received);
  assert.equal(received.count, uploadsBeforeSelection + 1, "The user action produced duplicate uploads");
  assert.deepEqual(received.bytes, uploadBytes);
  console.log("PASS native file chooser selected a local file and uploaded exact bytes to the remote page");

  await selectLocalFile(viewer, uploadPath);
  await click(viewer, "file-download");
  await clickRemotePoint(viewer, 60, 134);
  const blobUrl = await waitFor(() => evaluate<string>(viewer,
    `!document.querySelector('#file-save').hidden && document.querySelector('#file-save').href`),
  "remote download prepared on the client");
  assert(blobUrl.startsWith("blob:"));
  const downloadDestination = join(downloadDirectory, "fixture.bin");
  assert.equal(await Bun.file(downloadDestination).exists(), false);
  const savePoint = await evaluate<{ x: number; y: number }>(viewer, `(() => {
    const link = document.querySelector('#file-save');
    link.scrollIntoView({block:'center'});
    const rect = link.getBoundingClientRect();
    return {x:(rect.left + rect.right) / 2, y:(rect.top + rect.bottom) / 2};
  })()`);
  assert.equal(await evaluate<string>(viewer,
    `document.elementFromPoint(${savePoint.x}, ${savePoint.y})?.id`), "file-save");
  await trustedClick(viewer, savePoint);
  if (macNativePicker) {
    const picker = macNativePicker;
    await waitFor(async () => picker.pickerState(downloadDirectory).sheets > 0, "visible native Save panel");
    await cancelMacSavePanel(picker, defaultDownloads, downloadDirectory);
    assert.equal(await evaluate<string>(viewer, "document.querySelector('#file-save').href"), blobUrl,
      "Canceling the Save panel discarded the prepared download");
    await trustedClick(viewer, savePoint);
    await waitFor(async () => picker.pickerState(downloadDirectory).sheets > 0, "native Save panel after retry");
    picker.saveInDirectory(downloadDirectory);
  }
  const downloadedBytes = await waitFor(async () =>
    readFile(downloadDestination).catch(() => undefined), "saved local download", 15_000)
    .catch(error => {
      console.log(JSON.stringify({ downloadEvents: localDownloadEvents }));
      throw error;
    });
  assert(downloadedBytes);
  if (macNativePicker) assert.equal(await Bun.file(join(defaultDownloads, "fixture.bin")).exists(), false);
  assert.deepEqual(new Uint8Array(downloadedBytes), downloadBytes);
  console.log("PASS selected remote download was saved by explicit user click with exact bytes");

  const secondDocumentUrl = new URL("/second", remoteFixtureUrl).href;
  await evaluate(viewer, `(() => {
    document.querySelector('#remote-url').value = ${JSON.stringify(secondDocumentUrl)};
    document.querySelector('#navigate').requestSubmit();
    return true;
  })()`);
  await waitFor(() => evaluate<boolean>(viewer,
    `document.querySelector('#remote-title').textContent === 'Second document' &&
      document.querySelector('#file-save').hidden && document.querySelector('#local-file').files.length === 0`),
  "document change clears native file state");
  await waitFor(async () => (await pages()).some(target => target.id === viewerPage.id &&
    target.title === "Cloud tab · Control available · Second document"),
  "browser target follows the remote document title");
  assert.equal(await evaluate<boolean>(viewer,
    `fetch(${JSON.stringify(blobUrl)}).then(() => true, () => false)`), false,
  "Prepared download URL survived the remote document change");
  await evaluate(viewer, `(() => {
    document.querySelector('#remote-url').value = ${JSON.stringify(remoteFixtureUrl)};
    document.querySelector('#navigate').requestSubmit();
    return true;
  })()`);
  await waitFor(() => evaluate<boolean>(viewer,
    `document.querySelector('#remote-title').textContent === 'Native login fixture'`),
  "original file fixture restored");
  await waitFor(async () => (await pages()).some(target => target.id === viewerPage.id &&
    target.title === "Cloud tab · Control available · Native login fixture"),
  "browser target restores the remote title after navigation");
  console.log("PASS document change cleared file chooser state and revoked prepared download URL");

  if (sidebarTabCheck) {
    assert(browser.pid);
    const input = macNativePicker ?? spaceWindowInput(scratch, browser.pid);
    const scope = "document.querySelector('#scope').textContent.split(' · Stream ')[0]";
    const priorScope = await evaluate<string>(viewer, scope);
    const expectedScope = connectionValues["#space-id"] + " / " + connectionValues["#page-id"] +
      " · Runtime " + connectionValues["#runtime-generation"];
    assert.equal(priorScope, expectedScope);
    const localUrl = new URL("/local-space", remoteFixtureUrl).href;
    const target = await browserControl.call("Target.createTarget", { url: localUrl, background: true });
    const localPage = await waitFor(async () => (await pages()).find(page =>
      page.id === target.targetId && page.title === "Local profile input fixture"), "background local tab");
    assert(localPage);
    const local = await connectCdp(localPage.webSocketDebuggerUrl);
    sockets.push(local.socket);
    const localChip = await waitFor(async () => input.tabCenter(localPage.title), "local tab in the native sidebar");
    const cloudTitle = "Cloud tab · Control available · Native login fixture";
    const cloudChip = await waitFor(async () => input.tabCenter(cloudTitle), "cloud tab in the native sidebar");
    assert(localChip && cloudChip);
    assert(Math.abs(cloudChip.y - localChip.y) > Math.abs(cloudChip.x - localChip.x),
      "Local and cloud tab controls were not stacked vertically");
    const focusedWindow = input.focusedWindow();
    const remoteSizeBefore = await evaluate<string>(viewer, "document.querySelector('#remote-viewport').textContent");
    const [remoteWidthBefore, remoteHeightBefore] = remoteSizeBefore.split(" × ").map(Number);
    assert(remoteWidthBefore > 0 && remoteHeightBefore > 0, "Cloud fixture has no visible viewport");
    await clickRemotePoint(viewer, remoteWidthBefore / 2, remoteHeightBefore / 2);
    const remoteTitleBeforeSwitch = "Fixture field focused [trusted true]";
    await waitFor(() => evaluate<boolean>(viewer,
      `document.querySelector('#remote-title').textContent === ${JSON.stringify(remoteTitleBeforeSwitch)}`),
    "cloud fixture input focused before selecting the local tab");
    const localChipForClick = process.platform === "darwin"
      ? await waitFor(async () => input.tabCenter(localPage.title),
        "current local tab AX bounds immediately before activation")
      : localChip;
    assert(localChipForClick);
    input.click(localChipForClick.x, localChipForClick.y);
    await waitFor(async () => await evaluate<boolean>(local, "!document.hidden") &&
      await evaluate<boolean>(viewer, "document.hidden"), "sidebar selected the local tab");
    const localViewport = await evaluate<{ width: number; height: number }>(local,
      "({width: innerWidth, height: innerHeight})");
    assert(localViewport.width > 0 && localViewport.height > 0, "Local tab has no content viewport");
    await trustedClick(local, { x: Math.round(localViewport.width / 2), y: Math.round(localViewport.height / 2) });
    await waitFor(() => evaluate<boolean>(local,
      "document.title === 'Local field focused [trusted true]' && document.activeElement.id === 'human-input'"),
    "trusted click focused the selected local fixture input");
    const localMarker = `local-${crypto.randomUUID().slice(0, 8)}`;
    input.type(localMarker);
    const localTitleAfterTyping = `Typed ${localMarker} [trusted true]`;
    await waitFor(async () => await evaluate<boolean>(local,
      `document.title === ${JSON.stringify(localTitleAfterTyping)} &&
        document.querySelector('#human-input').value === ${JSON.stringify(localMarker)} && !document.hidden`),
    "trusted OS text was delivered exactly once to the selected local tab");
    assert.equal(await evaluate<string>(viewer, "document.querySelector('#remote-title').textContent"),
      remoteTitleBeforeSwitch, "Local tab OS text was routed to the cloud page");
    assert.equal(await evaluate<string>(local, "document.querySelector('#human-input').value"), localMarker);
    assert.equal(await evaluate<string>(viewer, scope), priorScope,
      "Local tab input changed the cloud Space/page/runtime scope");
    assert.equal(input.focusedWindow(), focusedWindow,
      "Local tab native input changed the browser window focus");
    // On Mac, reacquire the named Cloud chip after its title changed and the
    // local tab switch. Linux keeps the previously verified hidden-tab bounds.
    const cloudChipForClick = process.platform === "darwin"
      ? await waitFor(async () => {
        const currentTarget = (await pages()).find(page => page.id === viewerPage.id);
        return currentTarget?.title ? input.tabCenter(currentTarget.title) : undefined;
      }, "current cloud tab AX bounds immediately before activation")
      : cloudChip;
    assert(cloudChipForClick);
    input.click(cloudChipForClick.x, cloudChipForClick.y);
    await waitFor(async () => await evaluate<boolean>(local, "document.hidden") &&
      await evaluate<boolean>(viewer, "!document.hidden && document.querySelector('#stage').dataset.interactive === 'true'"),
      "sidebar restored the interactive cloud viewer");
    assert.equal(await evaluate<string>(viewer, scope), priorScope);
    assert.equal(input.focusedWindow(), focusedWindow, "Local/cloud tab selection changed browser windows");
    assert.equal(await evaluate<string>(local, "document.querySelector('#human-input').value"), localMarker,
      "Returning to the cloud tab changed the local input");
    assert.equal(await evaluate<string>(viewer, "document.querySelector('#remote-title').textContent"),
      remoteTitleBeforeSwitch, "Delayed local input was duplicated into the cloud page");
    const remoteSize = await evaluate<string>(viewer, "document.querySelector('#remote-viewport').textContent");
    const [width, height] = remoteSize.split(" × ").map(Number);
    assert(width > 0 && height > 0);
    await clickRemotePoint(viewer, width / 2, height / 2);
    await waitFor(() => evaluate<boolean>(viewer,
      "document.querySelector('#remote-title').textContent === 'Fixture field focused [trusted true]'"),
      "trusted input routed to the original cloud page after sidebar selection");
    const cloudMarker = `cloud-${crypto.randomUUID().slice(0, 8)}`;
    await click(viewer, "remote-text");
    await typeViewerText(viewer, cloudMarker);
    await click(viewer, "insert-text");
    const cloudTitleAfterTyping = `Typed ${cloudMarker} [trusted true]`;
    await waitFor(() => evaluate<boolean>(viewer,
      `document.querySelector('#remote-title').textContent === ${JSON.stringify(cloudTitleAfterTyping)}`),
    "a fresh cloud edit was received after the local input");
    assert.equal(await evaluate<string>(local, "document.querySelector('#human-input').value"), localMarker,
      "Cloud edit was duplicated into the local tab");
    if (workerObserver) {
      assert.equal(await evaluate<string>(workerObserver, "document.querySelector('#remote-text')?.value ?? document.querySelector('input')?.value"),
        cloudMarker, "Cloud fixture did not receive the exact post-switch edit");
    }
    assert.equal(await evaluate<string>(viewer, scope), priorScope,
      "Post-switch cloud edit changed the authenticated Space/page/runtime scope");
    assert.equal(input.focusedWindow(), focusedWindow,
      "Post-switch cloud edit changed browser window focus");
    console.log("PASS sidebar stale-input isolation: trusted OS text stayed in the local tab; " +
      "a later cloud edit reached only the remote field with the same Space scope and window focus");
    await click(viewer, "go");
    await waitFor(() => evaluate<boolean>(viewer,
      "document.querySelector('#remote-title').textContent === 'Native login fixture'"), "restored remote fixture");
    console.log("PASS native vertical sidebar selected local and cloud tabs and restored scoped remote input");
  }

  const nativeSessionId = await waitFor(async () =>
    nativeCommandGateControl!.sessionAt(browserSessionStart), "browser-owned product session at pinned gateway");
  assert(nativeSessionId);
  assert.equal(rendererAuthorizationHeaderSeen, false,
    "A product Authorization header was exposed to the WebUI renderer");
  const observedAuthRequests = await nativeCommandGateControl.authorizationObservations();
  assert(observedAuthRequests.length > 0, "Private gateway proxy saw no authenticated product requests");
  assert(observedAuthRequests.every(observation => observation.host === new URL(gatewayOrigin).host),
    "An authenticated product request reached an origin outside the configured product origin");
  assert(await isSessionActive(nativeSessionId, undefined, gatewayOrigin),
    "Native product session did not exist before logout");
  assert(webSocketHandshakes.some(status => status === 101), "Viewer WebSocket did not connect");
  console.log("PASS product session controls a registered viewer and reaches only its pinned TLS origin");

  if (!legacyViewerTestAdapter) {
    assert(credentials[1], "Viewer SDK handoff acceptance requires a distinct agent fixture account");
    const requestProduct = async <T>(path: string, sessionId: string, body?: object): Promise<T> => {
      const response = await gatewayFetch(new URL(path, gatewayOrigin!), {
        ...(body === undefined ? {} : { method: "POST", body: JSON.stringify(body) }),
        headers: {
          ...(body === undefined ? {} : { "content-type": "application/json" }),
          authorization: `Bearer ${sessionId}`,
        },
        credentials: "omit", redirect: "error", signal: AbortSignal.timeout(30_000),
      });
      assert.equal(response.status, 200, `Authenticated product request failed for ${path}`);
      return await response.json() as T;
    };
    const authenticateProductUser = async (credential: FixtureLogin, label: string) => {
      const startResponse = await gatewayFetch(new URL("/product/login/start", gatewayOrigin!), {
        method: "POST", headers: { "content-type": "application/json" },
        body: JSON.stringify({ redirectUri: redirectUri.href }),
        credentials: "omit", redirect: "error", signal: AbortSignal.timeout(30_000),
      });
      assert.equal(startResponse.status, 201, `Could not start the ${label} product login`);
      const loginStart = await startResponse.json() as LoginStart;
      const completeResponse = await gatewayFetch(new URL("/product/login/complete", gatewayOrigin!), {
        method: "POST", headers: { "content-type": "application/json" },
        body: JSON.stringify(dexCallback(loginStart, await authorizeDex(loginStart, credential, issuer))),
        credentials: "omit", redirect: "error", signal: AbortSignal.timeout(30_000),
      });
      assert.equal(completeResponse.status, 201, `${label} product login failed`);
      return await completeResponse.json() as ProductSession;
    };
    const ownerIdentity = await authenticateProductUser(credentials[0]!, "owner");
    const agent = await authenticateProductUser(credentials[1]!, "SDK agent");
    assert.notEqual(agent.subjectId, ownerIdentity.subjectId,
      "SDK agent must be a distinct product principal from the browser viewer owner");

    const spaces = await requestProduct<Array<{
      id: string; lease?: { epoch: number; runtimeGeneration: number; holder: "human" | "agent" };
    }>>("/product/spaces", nativeSessionId);
    const viewerSpace = spaces.find(space => space.id === connectionValues["#space-id"]);
    assert(viewerSpace?.lease, "Authenticated viewer Space is absent from the product catalog");
    assert.equal(viewerSpace.lease.holder, "human",
      "The viewer must begin the unified SDK test with an owner-held cloud lease");
    const pageId = connectionValues["#page-id"]!;
    let sdkMembershipCleaned = false;
    cleanupSdkMembership = async () => {
      if (sdkMembershipCleaned) return;
      const cleanupOwner = await authenticateProductUser(credentials[0]!, "SDK membership cleanup owner");
      try {
        const currentSpaces = await requestProduct<Array<{
          id: string; lease?: { epoch: number; runtimeGeneration: number; holder: "human" | "agent" };
        }>>("/product/spaces", cleanupOwner.sessionId);
        const currentSpace = currentSpaces.find(space => space.id === viewerSpace.id);
        if (currentSpace?.lease?.holder === "agent") {
          await requestProduct("/product/control", cleanupOwner.sessionId, {
            spaceId: viewerSpace.id, operation: "takeover",
            expectedEpoch: currentSpace.lease.epoch,
            expectedRuntimeGeneration: currentSpace.lease.runtimeGeneration,
          });
        }
        await requestProduct("/product/membership", cleanupOwner.sessionId, {
          spaceId: viewerSpace.id, subjectId: agent.subjectId, operation: "revoke",
        });
        sdkMembershipCleaned = true;
      } finally {
        await requestProduct("/product/logout", cleanupOwner.sessionId, {});
      }
    };
    const grantResponse = await gatewayFetch(new URL("/product/membership", gatewayOrigin!), {
      method: "POST", headers: {
        authorization: `Bearer ${ownerIdentity.sessionId}`, "content-type": "application/json",
      }, body: JSON.stringify({
        spaceId: viewerSpace.id, subjectId: agent.subjectId, operation: "grant-agent",
      }), credentials: "omit", redirect: "error", signal: AbortSignal.timeout(30_000),
    });
    assert.equal(grantResponse.status, 200, "Could not authorize the SDK principal for the viewer Space");

    const commandTransport = new HttpCommandTransport({
      endpoint: new URL("/product/commands", gatewayOrigin!).href,
      fetch: async (url, init) => gatewayFetch(url, {
        ...init,
        headers: { ...init.headers, authorization: `Bearer ${agent.sessionId}` },
        credentials: "omit", redirect: "error",
      }),
    });
    const sdk = new CloudChromeClient(commandTransport);
    const delegationResponse = await gatewayFetch(new URL("/product/control", gatewayOrigin!), {
      method: "POST", headers: {
        authorization: `Bearer ${ownerIdentity.sessionId}`, "content-type": "application/json",
      }, body: JSON.stringify({
        spaceId: viewerSpace.id, operation: "delegate", subjectId: agent.subjectId,
        expectedEpoch: viewerSpace.lease.epoch,
        expectedRuntimeGeneration: viewerSpace.lease.runtimeGeneration,
      }), credentials: "omit", redirect: "error", signal: AbortSignal.timeout(30_000),
    });
    assert.equal(delegationResponse.status, 200, "Owner could not delegate the open viewer Space to the SDK agent");
    const agentLease = await delegationResponse.json() as {
      epoch: number; runtimeGeneration: number; holder: string;
    };
    assert.equal(agentLease.holder, "agent");
    assert.equal(agentLease.runtimeGeneration, viewerSpace.lease.runtimeGeneration);
    const reconnectViewerAtLease = async (currentLease: {
      epoch: number; runtimeGeneration: number;
    }, description: string) => {
      if (!await evaluate<boolean>(viewer, "document.querySelector('#connection-actions').hidden")) {
        await evaluate(viewer, `document.querySelector('#disconnect').click()`);
        await waitFor(() => evaluate<boolean>(viewer, "document.querySelector('#surface').hidden"),
          `${description}: close prior viewer stream`);
      }
      await evaluate(viewer, `(() => {
        document.querySelector('#lease-epoch').value = ${JSON.stringify(String(currentLease.epoch))};
        document.querySelector('#runtime-generation').value = ${JSON.stringify(String(currentLease.runtimeGeneration))};
        document.querySelector('#connection').requestSubmit();
        return true;
      })()`);
      try {
        await waitFor(() => evaluate<boolean>(viewer, "!document.querySelector('#surface').hidden"),
          description, 25_000);
      } catch (error) {
        const diagnostics = await evaluate<{ status: string; remoteStatus: string; title: string;
          surfaceHidden: boolean; reconnectHidden: boolean }>(viewer, `({
          status: document.querySelector('#status').textContent,
          remoteStatus: document.querySelector('#remote-status').textContent,
          title: document.querySelector('#remote-title').textContent,
          surfaceHidden: document.querySelector('#surface').hidden,
          reconnectHidden: document.querySelector('#reconnect').hidden
        })`);
        throw new Error(`${description} failed (${JSON.stringify(diagnostics)}): ${String(error)}`);
      }
    };
    await reconnectViewerAtLease(agentLease, "owner viewer reattaches as a scoped observer during SDK control");
    await waitFor(() => evaluate<boolean>(viewer,
      "document.querySelector('#remote-status').textContent === 'Read-only view'"),
    "owner viewer exposes the observe-only state during agent control");
    const agentSpace = new SpaceHandle(sdk, viewerSpace.id, agentLease.epoch,
      agentLease.runtimeGeneration, pageId);
    const pageList = await agentSpace.listPages();
    assert.equal(pageList.status, "applied", "Agent SDK could not list the viewer's cloud Space");
    const listedPages = (pageList.result as { pages?: Array<{
      pageId: string; documentGeneration: number; url: string; title: string;
    }> }).pages;
    const viewedPage = listedPages?.find(page => page.pageId === pageId);
    assert(viewedPage, "SDK did not resolve the exact page currently displayed by the authenticated viewer");
    assert.equal(viewedPage.title, "Native login fixture");
    const observedFrameDigest = async () => evaluate<string>(viewer, `(() => {
      const canvas = document.querySelector('#surface');
      if (!canvas || canvas.hidden || canvas.width === 0 || canvas.height === 0) return '';
      const pixels = canvas.getContext('2d').getImageData(0, 0, canvas.width, canvas.height).data;
      let hash = 2166136261;
      for (let index = 0; index < pixels.length; index += 64) {
        hash = Math.imul(hash ^ pixels[index], 16777619);
      }
      return canvas.width + 'x' + canvas.height + ':' + (hash >>> 0);
    })()`);
    const initialObservedFrame = await waitFor(async () => {
      const digest = await observedFrameDigest();
      return digest || null;
    }, "registered owner viewer exposes a rendered frame before SDK navigation");

    const fixtureOrigin = clientOnly ? process.env.CLOUD_CHROME_TEST_REMOTE_URL! : fixture!.url.href;
    const sdkDestination = new URL(`/second?sdk-viewer=${crypto.randomUUID()}`, fixtureOrigin).href;
    const agentPage = new PageHandle(sdk, viewerSpace.id, agentLease.epoch,
      agentLease.runtimeGeneration, undefined, pageId, viewedPage.documentGeneration);
    const sdkNavigation = await agentPage.goto(sdkDestination);
    assert.equal(sdkNavigation.status, "applied", "SDK navigation on the viewer's page did not apply");
    await waitFor(() => evaluate<boolean>(viewer,
      `document.querySelector('#remote-title').textContent === 'Second document'`),
    "authenticated native viewer reflects SDK navigation on its exact cloud page", 15_000);
    await waitFor(async () => (await pages()).some(target => target.id === viewerPage.id &&
      target.title.includes("Second document")),
    "browser window title reflects the SDK-driven cloud document", 15_000);
    const navigatedObservedFrame = await waitFor(async () => {
      const digest = await observedFrameDigest();
      return digest && digest !== initialObservedFrame ? digest : null;
    }, "observe-only viewer renders the agent SDK's changed document frame", 15_000);
    assert.notEqual(navigatedObservedFrame, initialObservedFrame,
      "Observer frames did not change when the agent navigated the shared page");

    const takeoverResponse = await gatewayFetch(new URL("/product/control", gatewayOrigin!), {
      method: "POST", headers: {
        authorization: `Bearer ${ownerIdentity.sessionId}`, "content-type": "application/json",
      }, body: JSON.stringify({
        spaceId: viewerSpace.id, operation: "takeover", expectedEpoch: agentLease.epoch,
        expectedRuntimeGeneration: agentLease.runtimeGeneration,
      }), credentials: "omit", redirect: "error", signal: AbortSignal.timeout(30_000),
    });
    assert.equal(takeoverResponse.status, 200, "Human could not take control of the SDK-driven viewer Space");
    const humanLease = await takeoverResponse.json() as {
      epoch: number; runtimeGeneration: number; holder: string;
    };
    assert.equal(humanLease.holder, "human");
    assert(humanLease.epoch > agentLease.epoch, "Human takeover did not advance the viewer lease epoch");
    connectionValues["#lease-epoch"] = String(humanLease.epoch);
    connectionValues["#runtime-generation"] = String(humanLease.runtimeGeneration);
    const staleSdkNavigation = await new SpaceHandle(sdk, viewerSpace.id, agentLease.epoch,
      agentLease.runtimeGeneration, pageId).goto(new URL("/local-space", fixtureOrigin).href);
    assert.equal(staleSdkNavigation.status, "failed", "Agent SDK command was not fenced by takeover");
    assert.equal(staleSdkNavigation.errorCode, "NOT_AUTHORIZED",
      "Former agent principal should lose authorization after human takeover");
    const afterStaleAttempt = await new SpaceHandle(new CloudChromeClient(new HttpCommandTransport({
      endpoint: new URL("/product/commands", gatewayOrigin!).href,
      fetch: async (url, init) => gatewayFetch(url, {
        ...init,
        headers: { ...init.headers, authorization: `Bearer ${nativeSessionId}` },
        credentials: "omit", redirect: "error",
      }),
    })), viewerSpace.id, humanLease.epoch, humanLease.runtimeGeneration, pageId).listPages();
    assert.equal(afterStaleAttempt.status, "applied");
    assert.equal((afterStaleAttempt.result as { pages?: Array<{ pageId: string; title: string }> }).pages
      ?.find(page => page.pageId === pageId)?.title, "Second document",
    "Rejected former-agent navigation changed the owner's document");

    const ownerTransport = new HttpCommandTransport({
      endpoint: new URL("/product/commands", gatewayOrigin!).href,
      fetch: async (url, init) => gatewayFetch(url, {
        ...init,
        headers: { ...init.headers, authorization: `Bearer ${nativeSessionId}` },
        credentials: "omit", redirect: "error",
      }),
    });
    const ownerSpace = new SpaceHandle(new CloudChromeClient(ownerTransport), viewerSpace.id,
      humanLease.epoch, humanLease.runtimeGeneration, pageId);
    const currentPages = await ownerSpace.listPages();
    assert.equal(currentPages.status, "applied", "Owner SDK could not recover control after takeover");
    const currentPage = (currentPages.result as { pages?: Array<{
      pageId: string; documentGeneration: number;
    }> }).pages?.find(page => page.pageId === pageId);
    assert(currentPage, "Owner SDK could not reattach to the same viewer page after takeover");
    const ownerPage = new PageHandle(new CloudChromeClient(ownerTransport), viewerSpace.id,
      humanLease.epoch, humanLease.runtimeGeneration, undefined, pageId, currentPage.documentGeneration);
    const restored = await ownerPage.goto(fixtureOrigin);
    assert.equal(restored.status, "applied", "Fresh human SDK command did not recover the viewer page");
    await reconnectViewerAtLease(humanLease,
      "authenticated viewer reconnects as the human after SDK takeover");
    await waitFor(() => evaluate<boolean>(viewer,
      `!document.querySelector('#surface').hidden &&
       document.querySelector('#remote-title').textContent === 'Native login fixture'`),
    "authenticated viewer reconnects on the human lease after SDK takeover", 25_000);
    // The test agent used a deliberately persistent product identity. Revoke
    // the temporary grant so later acceptance journeys get a true unassigned
    // principal, while keeping the negative authorization checks above.
    await cleanupSdkMembership();
    cleanupSdkMembership = undefined;
    const remainingAgentSpaces = await requestProduct<Array<{ id: string }>>(
      "/product/spaces", agent.sessionId);
    assert.ok(!remainingAgentSpaces.some(space => space.id === viewerSpace.id),
      "Temporary SDK agent membership remained visible after fixture cleanup");
    console.log("PASS native viewer acceptance revoked its temporary SDK membership after exercising agent access");
    await requestProduct<{ status: string }>("/product/logout", ownerIdentity.sessionId, {});
    await requestProduct<{ status: string }>("/product/logout", agent.sessionId, {});
    console.log("PASS unified cloud SDK handoff: agent SDK changed the exact page shown in the authenticated viewer; human takeover fenced stale SDK work and the viewer recovered on the new lease");
  }

  await click(viewer, "disconnect");
  await waitFor(() => evaluate<boolean>(viewer,
    `document.querySelector('#surface').hidden && !document.querySelector('#connection').elements.namedItem('space-id').disabled`),
  "viewer disconnect");
  await waitFor(async () => (await pages()).some(target => target.id === viewerPage.id &&
    target.title === "Cloud Tab Viewer"), "browser title clears remote state on explicit disconnect");
  const explicitReconnectStarted = performance.now();
  await evaluate(viewer, `(() => {
    for (const [selector, value] of Object.entries(${JSON.stringify(connectionValues)})) {
      document.querySelector(selector).value = value;
    }
    document.querySelector('#connection').requestSubmit();
    return true;
  })()`);
  await waitFor(() => evaluate<boolean>(viewer,
    `!document.querySelector('#surface').hidden && document.querySelector('#remote-title').textContent === 'Native login fixture'`),
  "same-runtime viewer reconnect", 25_000);
  await waitFor(async () => (await pages()).some(target => target.id === viewerPage.id &&
    target.title === "Cloud tab · Control available · Native login fixture"),
  "browser title restores remote state on reconnect");
  assert(await isSessionActive(nativeSessionId, undefined, gatewayOrigin),
    "Disconnect/reconnect unexpectedly revoked the product session");
  await writeNativeLatencyReport({
    phase: "same-runtime-reconnect",
    window: "registered-viewer",
    recoveryMs: Math.round(performance.now() - explicitReconnectStarted),
    thresholdMs: null,
    passed: null,
  });
  console.log("PASS viewer disconnect and reconnect reuse the same runtime and product session");

  const interruptions: { name: string; command: string[] }[] = [];
  if (!clientOnly) {
    interruptions.push({ name: "gateway restart", command: ["docker", "restart", "--time", "1", caddyName] });
  } else if (process.argv.includes("--restart-checks")) {
    const sshConfig = process.env.CLOUD_CHROME_TEST_SSH_CONFIG;
    const sshTarget = process.env.CLOUD_CHROME_TEST_SSH_TARGET;
    assert(sshConfig && sshTarget, "Gateway interruption requires the private worker connection");
    interruptions.push({ name: "gateway restart", command: ["ssh", "-F", sshConfig, sshTarget,
      "docker", "restart", "--time", "1", remoteGatewayContainer] });
  }
  if (process.argv.includes("--network-change-check")) {
    const changePath = process.env.CLOUD_CHROME_TEST_NETWORK_SWITCH;
    assert(clientOnly && changePath && changePath.startsWith("/"),
      "Client network change requires an absolute path to the isolated fixture's switch command");
    interruptions.push({ name: "network path change", command: [changePath] });
  }
  for (const interruption of interruptions) {
    const readStreamGeneration = async () => {
      const scope = await evaluate<string>(viewer, "document.querySelector('#scope').textContent");
      const target = connectionValues["#space-id"] + " / " + connectionValues["#page-id"] +
        " · Runtime " + connectionValues["#runtime-generation"] + " · Stream ";
      assert(scope.startsWith(target), "Viewer restored a different Space, page or runtime");
      const match = /^(\d+) · /.exec(scope.slice(target.length));
      assert(match && Number.isSafeInteger(Number(match[1])), "Missing stream generation in the viewer");
      return Number(match[1]);
    };
    const previousStream = await readStreamGeneration();
    const handshakesBeforeLoss = webSocketHandshakes.filter(status => status === 101).length;
    const change = Bun.spawn(interruption.command, {
      stdout: "ignore", stderr: "ignore", timeout: 30_000,
    });
    assert.equal(await change.exited, 0, "Fixture command failed: " + interruption.name);
    await waitFor(() => evaluate<boolean>(viewer,
      `document.querySelector('#surface').hidden && !document.querySelector('#reconnect').hidden &&
        document.querySelector('#settings').disabled`), "viewer detected loss of the worker connection");
    await waitFor(async () => (await pages()).some(target => target.id === viewerPage.id &&
      target.title === "Cloud tab · Disconnected"), "browser title clears on gateway loss");
    await waitFor(async () => isSessionActive(nativeSessionId, undefined, gatewayOrigin).catch(() => false),
      "worker TLS gateway recovered with the original session");
    const started = performance.now();
    await click(viewer, "reconnect");
    await waitFor(() => evaluate<boolean>(viewer,
      `!document.querySelector('#surface').hidden && document.querySelector('#remote-title').textContent === 'Native login fixture'`),
    "live pixels and restored title after worker network loss", 25_000);
    await waitFor(async () => (await pages()).some(target => target.id === viewerPage.id &&
      target.title === "Cloud tab · Control available · Native login fixture"),
    "browser title restores after gateway recovery");
    const recoveryMs = Math.round(performance.now() - started);
    assert(webSocketHandshakes.filter(status => status === 101).length > handshakesBeforeLoss,
      "The reconnected surface did not establish a fresh WebSocket");
    assert(await readStreamGeneration() > previousStream,
      "Warm reconnect did not issue a new stream generation");
    console.log("PASS " + interruption.name + " and warm reconnect restored the same Space, page and runtime in " +
      recoveryMs + " ms after reconnect");
    await writeNativeLatencyReport({
      phase: interruption.name === "network path change" ? "network-path-reconnect" : "gateway-restart-reconnect",
      window: "registered-viewer",
      recoveryMs,
      thresholdMs: null,
      passed: null,
    });
    if (interruption.name === "network path change") {
      await waitFor(() => evaluate<boolean>(viewer,
        "document.querySelector('#stage').dataset.interactive === 'true'"), "interactive frame on the new network path");
      const size = await evaluate<string>(viewer, "document.querySelector('#remote-viewport').textContent");
      const [width, height] = size.split(" × ").map(Number);
      assert(width > 0 && height > 0, "Reconnected worker reported an invalid viewport");
      await clickRemotePoint(viewer, width / 2, height / 2);
      await waitFor(() => evaluate<boolean>(viewer,
        "document.querySelector('#remote-title').textContent === 'Fixture field focused [trusted true]'"),
      "trusted pointer input reached the original worker page over the new path", 30_000);
      console.log("PASS trusted pointer input reached the original worker page on the new network path");
    }
  }

  await click(viewer, "sign-out");
  await waitFor(() => evaluate<boolean>(viewer,
    `document.querySelector('#account-status').textContent === 'Not signed in'`), "explicit sign-out");
  const signedOutTarget = await waitFor(async () => (await pages()).find(target => target.id === viewerPage.id),
    "signed-out browser target");
  assert(signedOutTarget, "Signed-out browser target disappeared");
  assert(!signedOutTarget.title.includes("Native login fixture") &&
    !signedOutTarget.title.includes("Second document"),
  "Remote page title remained visible in the native browser after logout");
  assert.equal(await isSessionActive(nativeSessionId, productProvider, gatewayOrigin), false,
    "Explicit sign-out did not revoke the product session");
  assert.equal(await evaluate<boolean>(viewer, `document.querySelector('#surface').hidden`), true);
  console.log("PASS explicit sign-out revokes the session and closes the remote surface");

  const secondSessionRequestStart = await nativeCommandGateControl.sessionCount();
  await signInAgain(viewer, pages, issuer, credentials[0]!);
  await waitFor(() => evaluate<boolean>(viewer,
    `document.querySelector('#account-status').textContent.startsWith('Signed in')`),
  "second native sign-in", 25_000);
  await selectViewerAfterLogin();
  await evaluate(viewer, `(() => {
    for (const [selector, value] of Object.entries(${JSON.stringify(connectionValues)})) {
      document.querySelector(selector).value = value;
    }
    document.querySelector('#connection').requestSubmit();
    return true;
  })()`);
  await waitFor(() => evaluate<boolean>(viewer,
    `!document.querySelector('#controls').hidden && !document.querySelector('#surface').hidden`),
  "second authenticated remote surface", 25_000);
  const teardownSessionId = await waitFor(async () =>
    nativeCommandGateControl!.sessionAt(secondSessionRequestStart), "second browser product session");
  assert(teardownSessionId);
  assert(teardownSessionId !== nativeSessionId, "Second browser login reused the revoked product session");
  assert(await isSessionActive(teardownSessionId, productProvider, gatewayOrigin));
  let finalSessionId = teardownSessionId;

  if (clientOnly && process.argv.includes("--restart-checks")) {
    const oldGeneration = Number(connectionValues["#runtime-generation"]);
    const newScope = await restartFixture();
    assert.equal(await isSessionActive(teardownSessionId, undefined, gatewayOrigin), false,
      "Old product session remained valid after control-plane restart");
    await viewer.call("Page.navigate", { url: "chrome://cloud-chrome-remote/" });
    await waitFor(() => evaluate<boolean>(viewer,
      `document.readyState === 'complete' && !!document.querySelector('#sign-in')`),
    "fresh viewer after control-plane restart");
    const freshSessionRequestStart = await nativeCommandGateControl.sessionCount();
    await signInAgain(viewer, pages, issuer, credentials[0]!);
    await waitFor(() => evaluate<boolean>(viewer,
      `document.querySelector('#account-status').textContent.startsWith('Signed in')`),
    "fresh product session after restart", 25_000);
    await selectViewerAfterLogin();

    for (const [selector, key] of Object.entries({
      "#space-id": "CLOUD_CHROME_TEST_SPACE_ID",
      "#page-id": "CLOUD_CHROME_TEST_PAGE_ID",
      "#lease-epoch": "CLOUD_CHROME_TEST_EPOCH",
      "#runtime-generation": "CLOUD_CHROME_TEST_RUNTIME_GENERATION",
    })) connectionValues[selector] = newScope[key]!;
    const freshGeneration = connectionValues["#runtime-generation"];
    connectionValues["#runtime-generation"] = String(oldGeneration);
    const viewerObservationsBeforeStaleRequest =
      (await nativeCommandGateControl.viewerSessionObservations()).length;
    await evaluate(viewer, `(() => {
      for (const [selector, value] of Object.entries(${JSON.stringify(connectionValues)})) {
        document.querySelector(selector).value = value;
      }
      document.querySelector('#connection').requestSubmit();
      return true;
    })()`);
    await waitFor(() => evaluate<boolean>(viewer,
      `document.querySelector('#surface').hidden &&
        document.querySelector('#status').textContent === 'The worker declined this viewing session'`),
    "viewer declined the stale runtime", 15_000);
    const staleObservation = await waitFor(async () => {
      const observations = await nativeCommandGateControl!.viewerSessionObservations();
      return observations.slice(viewerObservationsBeforeStaleRequest).find(observation =>
        observation.request.method === "page.stream" &&
        observation.request.expectedRuntimeGeneration === oldGeneration);
    }, "private product proxy observed the actual stale viewer request and response", 15_000);
    assert(staleObservation, "The private product proxy did not capture the stale viewer response");
    assert.equal(staleObservation.status, 409);
    assert.equal(staleObservation.request.spaceId, connectionValues["#space-id"]);
    assert.equal(staleObservation.request.pageId, connectionValues["#page-id"]);
    assert.equal(staleObservation.request.expectedEpoch, Number(connectionValues["#lease-epoch"]));
    assert.equal(staleObservation.errorCode, "RUNTIME_REPLACED");
    assert.equal(staleObservation.requestStatus, "failed");
    assert.equal(staleObservation.runtimeGeneration, Number(freshGeneration));
    assert.equal(staleObservation.ticketPresent, false,
      "A stale runtime response must not contain a viewer ticket");
    const freshSessionId = await waitFor(async () =>
      nativeCommandGateControl!.sessionAt(freshSessionRequestStart), "fresh product session after restart", 15_000);
    assert(freshSessionId);
    assert(freshSessionId !== teardownSessionId, "Product service restart reused the revoked session");
    assert(await isSessionActive(freshSessionId, undefined, gatewayOrigin));
    finalSessionId = freshSessionId;
    console.log("PASS product API rejects the prior runtime generation after restart");
    await openWorkerSpace(gatewayOrigin, newScope["CLOUD_CHROME_TEST_SPACE_ID"]!, freshSessionId);
    const spaces = await getProductSpaces(gatewayOrigin, freshSessionId);
    const currentSpace = spaces.find(space => space.id === newScope["CLOUD_CHROME_TEST_SPACE_ID"]);
    assert(currentSpace?.lease, "Reopened Space did not publish its current lease");
    assert(currentSpace.lease.runtimeGeneration > oldGeneration,
      "Runtime generation did not increase after restart");
    await click(viewer, "disconnect");
    connectionValues["#lease-epoch"] = String(currentSpace.lease.epoch);
    connectionValues["#runtime-generation"] = String(currentSpace.lease.runtimeGeneration);
    await evaluate(viewer, `(() => {
      for (const [selector, value] of Object.entries(${JSON.stringify(connectionValues)})) {
        document.querySelector(selector).value = value;
      }
      document.querySelector('#connection').requestSubmit();
      return true;
    })()`);
    await waitFor(() => evaluate<boolean>(viewer,
      `!document.querySelector('#surface').hidden && document.querySelector('#remote-title').textContent === 'Native login fixture'`),
    "viewer reopen on replacement runtime", 30_000);
    const viewport = await evaluate<string>(viewer, "document.querySelector('#remote-viewport').textContent");
    const [width, height] = viewport.split(" × ").map(Number);
    assert(width > 0 && height > 0, "Replacement runtime reported an invalid viewport");
    await clickRemotePoint(viewer, width / 2, height / 2);
    await waitFor(() => evaluate<boolean>(viewer,
      "document.querySelector('#remote-title').textContent === 'Fixture field focused [trusted true]'"),
    "trusted pointer input reached the reopened worker page", 30_000);
    assert(await isSessionActive(freshSessionId, undefined, gatewayOrigin));
    console.log("PASS native viewer reopens on the restarted runtime after fresh sign-in and delivers trusted input");
  }
  const teardownNavigationUrl = clientOnly
    ? process.env.CLOUD_CHROME_TEST_REMOTE_URL!
    : fixture!.url.href;
  let teardownNavigationError: unknown;
  // The trusted WebUI context is expected to be destroyed as this top-level
  // navigation commits. Only tolerate a CDP -32000 if both teardown events
  // confirm the fixture page actually replaced it.
  try {
    await viewer.call("Page.navigate", { url: teardownNavigationUrl });
  } catch (error) {
    teardownNavigationError = error;
  }
  await waitFor(async () => viewerExecutionContextsCleared &&
    viewerTopLevelNavigationUrl === teardownNavigationUrl,
  "trusted WebUI execution-context destruction and loopback navigation", 10_000);
  if (teardownNavigationError !== undefined) {
    assert(teardownNavigationError instanceof CdpProtocolError &&
      teardownNavigationError.method === "Page.navigate" && teardownNavigationError.code === -32000,
    "Loopback teardown navigation failed before the expected context destruction");
  }
  await waitFor(async () => !await isSessionActive(finalSessionId, productProvider, gatewayOrigin),
    "native session revocation on WebUI navigation", 10_000);
  console.log("PASS leaving the trusted viewer revokes its in-memory product session");

  const finalAuthObservations = await nativeCommandGateControl.authorizationObservations();
  const configuredProductHost = new URL(gatewayOrigin).host;
  assert(finalAuthObservations.every(observation => observation.host === configuredProductHost),
    "A product Authorization request reached a non-configured product host");
  console.log(JSON.stringify({
    browser: process.platform === "darwin" ? "macOS Chromium" : "Linux Chromium",
    dexIssuer: issuer.href,
    productHost: configuredProductHost,
    authenticatedProductRequests: finalAuthObservations.length,
    allAuthRequestsPinned: finalAuthObservations.every(observation => observation.host === configuredProductHost),
    rendererSawProductAuthorization: rendererAuthorizationHeaderSeen,
    observedViewerSessionRequests: (await nativeCommandGateControl.viewerSessionObservations()).length,
    webSocketStatuses: webSocketHandshakes,
  }));
  if (latencyFailure) throw latencyFailure;
} catch (error) {
  if (latencyFailure && error !== latencyFailure) {
    throw new AggregateError([latencyFailure, error], "Native viewer acceptance failed");
  }
  if (!(error instanceof RendererControlsOnlyComplete)) throw error;
} finally {
  if (cleanupSdkMembership) {
    try { await cleanupSdkMembership(); }
    catch { console.error("Could not clean up temporary SDK membership on the worker"); }
    cleanupSdkMembership = undefined;
  }
  for (const socket of sockets) socket.close();
  browser?.kill();
  await browser?.exited;
  x11WindowManager?.kill();
  await x11WindowManager?.exited;
  xvfb?.kill();
  await xvfb?.exited;
  if (caddyStarted) Bun.spawnSync(["docker", "rm", "--force", caddyName], { stdout: "ignore", stderr: "ignore" });
  await server?.stop();
  try { await nativeCommandGateControl?.cleanup(); } catch { /* cleanup must not mask the acceptance failure */ }
  await nativeCommandGate?.stop(true);
  bridgeSecret?.dispose();
  await fixture?.stop(true);
  await rm(scratch, { recursive: true, force: true });
}

function parseViewerTraffic(output: string): { bytes: number; packets: number; drops: number } {
  const parsed: unknown = JSON.parse(output);
  assert(parsed && typeof parsed === "object", "Network profile returned invalid traffic counters");
  const counters = parsed as Record<string, unknown>;
  for (const key of ["bytes", "packets", "drops"] as const) {
    assert(Number.isSafeInteger(counters[key]) && Number(counters[key]) >= 0,
      "Network profile returned invalid traffic counters");
  }
  return { bytes: counters.bytes as number, packets: counters.packets as number, drops: counters.drops as number };
}

async function freePort(): Promise<number> {
  const listener = createServer();
  await new Promise<void>((resolve, reject) => {
    listener.once("error", reject);
    listener.listen(0, "127.0.0.1", () => resolve());
  });
  const address = listener.address();
  assert(address && typeof address !== "string");
  await new Promise<void>((resolve, reject) => listener.close(error => error ? reject(error) : resolve()));
  return address.port;
}

async function isSessionActive(
  sessionId: string,
  provider: OpenIdLoginProvider | undefined,
  origin: string,
): Promise<boolean> {
  if (provider) return provider.getSession(sessionId) !== undefined;
  const response = await gatewayFetch(new URL("/product/spaces", origin), {
    headers: { authorization: `Bearer ${sessionId}` },
    credentials: "omit",
    redirect: "error",
    signal: AbortSignal.timeout(8_000),
  });
  return response.ok;
}

async function readFixtureUpload(baseUrl: string): Promise<{ count: number; bytes?: Uint8Array }> {
  const response = await fetch(new URL("/received", baseUrl), {
    cache: "no-store", credentials: "omit", redirect: "error",
    signal: AbortSignal.timeout(8_000),
  });
  assert(response.ok || response.status === 404, "Worker upload observation failed");
  const count = response.headers.get("x-fixture-upload-count");
  assert(count && /^\d+$/.test(count) && Number.isSafeInteger(Number(count)), "Missing worker upload count");
  return { count: Number(count), bytes: response.ok ? new Uint8Array(await response.arrayBuffer()) : undefined };
}

async function getProductSpaces(
  origin: string,
  sessionId: string,
): Promise<Array<{
  id: string; name?: string; location?: string; lifecycleState?: string;
  lease?: { holder?: string; epoch: number; runtimeGeneration: number; expiresAtMs?: number; heldByYou?: boolean };
}>> {
  const response = await gatewayFetch(new URL("/product/spaces", origin), {
    headers: { authorization: `Bearer ${sessionId}` },
    credentials: "omit",
    redirect: "error",
    signal: AbortSignal.timeout(8_000),
  });
  assert.equal(response.status, 200, "Product API did not return the signed-in user's Spaces");
  return response.json() as Promise<Array<{
    id: string; name?: string; location?: string; lifecycleState?: string;
    lease?: { holder?: string; epoch: number; runtimeGeneration: number; expiresAtMs?: number; heldByYou?: boolean };
  }>>;
}

async function openWorkerSpace(
  origin: string, spaceId: string, sessionId: string,
): Promise<{ epoch: number; runtimeGeneration: number }> {
  const response = await gatewayFetch(new URL("/product/runtime", origin), {
    method: "POST",
    headers: {
      authorization: `Bearer ${sessionId}`,
      "content-type": "application/json",
    },
    body: JSON.stringify({ spaceId, action: "open" }),
    credentials: "omit",
    redirect: "error",
    signal: AbortSignal.timeout(60_000),
  });
  assert.equal(response.status, 200, "Product API runtime operation failed");
  const space = await response.json() as {
    spaceId: string; runtimeState: string; runtimeGeneration: number;
    lease: { epoch: number; runtimeGeneration: number };
  };
  assert.equal(space.spaceId, spaceId, "Product opened a different worker Space");
  assert.equal(space.runtimeState, "running");
  assert(Number.isSafeInteger(space.lease.epoch) && Number.isSafeInteger(space.lease.runtimeGeneration));
  assert.equal(space.lease.runtimeGeneration, space.runtimeGeneration);
  return space.lease;
}

async function signInAgain(
  viewer: CdpConnection,
  pages: () => Promise<Array<{ id: string; url: string; webSocketDebuggerUrl: string; type: string }>>,
  issuer: URL,
  credential: FixtureLogin,
): Promise<void> {
  const priorTargets = new Set((await pages()).map(page => page.id));
  await click(viewer, "sign-in");
  const authPage = await waitFor(async () => (await pages()).find(page =>
    !priorTargets.has(page.id) && page.type === "page" &&
    (page.url.startsWith(issuer.origin + "/dex/auth") ||
      page.url.startsWith("http://127.0.0.1:49152/"))), "new Dex reauthentication tab");
  assert(authPage);
  if (!authPage.url.startsWith(issuer.origin + "/dex/auth")) return;
  const auth = await connectCdp(authPage.webSocketDebuggerUrl);
  try {
    await auth.call("Runtime.enable");
    const loginForm = await waitFor(() => evaluate<boolean>(auth,
      `document.readyState === 'complete' && (!!document.querySelector('input[type=password]') || location.pathname.endsWith('/complete'))`),
    "Dex reauthentication result");
    if (loginForm && await evaluate<boolean>(auth,
      `!!document.querySelector('input[type=password]')`)) {
      await evaluate(auth, `(() => {
        const inputs = [...document.querySelectorAll('input')];
        const account = inputs.find(input => ['email','login','username'].includes(input.name.toLowerCase()) || input.type === 'email') ||
          inputs.find(input => input.type !== 'password' && input.type !== 'hidden');
        const password = inputs.find(input => input.type === 'password');
        if (!account || !password) throw new Error('Dex login form fields not found');
        account.value = ${JSON.stringify(credential.email)};
        password.value = ${JSON.stringify(credential.password)};
        account.dispatchEvent(new Event('input', {bubbles:true}));
        password.dispatchEvent(new Event('input', {bubbles:true}));
        document.querySelector('form')?.requestSubmit();
        return true;
      })()`);
    }
  } finally {
    auth.socket.close();
  }
}

async function restartFixture(): Promise<Record<string, string>> {
  const sshConfig = process.env.CLOUD_CHROME_TEST_SSH_CONFIG;
  const sshTarget = process.env.CLOUD_CHROME_TEST_SSH_TARGET;
  const fixtureDirectory = process.env.CLOUD_CHROME_TEST_FIXTURE_DIR;
  assert(sshConfig && sshTarget && fixtureDirectory,
    "Client-only restart acceptance requires the configured SSH fixture");
  const restart = Bun.spawnSync(["ssh", "-F", sshConfig, sshTarget,
    "bash", "~/ci-fixture/native-login/restart-control-plane.sh"], {
    stdout: "ignore", stderr: "ignore", timeout: 180_000,
  });
  assert.equal(restart.exitCode, 0, "Guest control-plane restart failed");
  const copy = Bun.spawnSync(["scp", "-F", sshConfig,
    `${sshTarget}:ci-fixture/native-login/client.env`,
    join(fixtureDirectory, "restarted-client.env")], {
    stdout: "ignore", stderr: "ignore", timeout: 30_000,
  });
  assert.equal(copy.exitCode, 0, "Could not retrieve the updated public Space scope");
  const raw = await readFile(join(fixtureDirectory, "restarted-client.env"), "utf8");
  const values = Object.fromEntries(raw.trim().split("\n").map(line => {
    const index = line.indexOf("=");
    return [line.slice(0, index), line.slice(index + 1)];
  }));
  assert(values.CLOUD_CHROME_TEST_SPACE_ID && values.CLOUD_CHROME_TEST_PAGE_ID &&
    values.CLOUD_CHROME_TEST_EPOCH && values.CLOUD_CHROME_TEST_RUNTIME_GENERATION,
  "Restarted guest scope file was incomplete");
  return values;
}

function runViewerNetworkProfile(action: "apply" | "stats" | "clear"): string {
  let command: string[];
  if (clientOnly) {
    const sshConfig = process.env.CLOUD_CHROME_TEST_SSH_CONFIG;
    const sshTarget = process.env.CLOUD_CHROME_TEST_SSH_TARGET;
    assert(sshConfig && sshTarget, "Viewer network profile requires the private worker connection");
    assert.equal(process.env.CLOUD_CHROME_TEST_WORKER_NETWORK, "native-wireguard",
      "Viewer network profile requires the direct private WireGuard worker link");
    command = ["ssh", "-F", sshConfig, sshTarget,
      `sudo -n bash ~/project/infra/ci/native-viewer-netem.sh ${action} ccworker`];
  } else {
    assert.equal(process.platform, "linux", "Local viewer network profile is available only on Linux");
    const script = fileURLToPath(new URL("../../infra/ci/native-viewer-netem.sh", import.meta.url));
    command = process.getuid?.() === 0
      ? ["bash", script, action, "lo"]
      : ["sudo", "-n", "bash", script, action, "lo"];
  }
  const result = Bun.spawnSync(command, { stdout: "pipe", stderr: "ignore", timeout: 15_000 });
  const expected = action === "apply" ? "viewer network profile applied" : "viewer network profile cleared";
  const stdout = result.stdout?.toString().trim();
  assert.equal(result.exitCode, 0, `Could not ${action} the isolated viewer network profile`);
  if (action !== "stats") assert.equal(stdout, expected, `Unexpected network profile ${action} result`);
  return stdout;
}

async function resetViewerFixtureForLatency(viewer: CdpConnection): Promise<void> {
  await click(viewer, "reload");
  await waitFor(() => evaluate<boolean>(viewer,
    `document.querySelector('#stage').dataset.interactive === 'true' &&
      document.querySelector('#remote-title').textContent === 'Native login fixture' &&
      document.querySelector('#surface').getContext('2d').getImageData(4,4,1,1).data[2] > 140 &&
      document.querySelector('#surface').getContext('2d').getImageData(4,4,1,1).data[1] < 95`),
  "original blue fixture before adjacent latency sample", 15_000);
}
