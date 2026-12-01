import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { mkdir, mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { createServer } from "node:net";
import { createStandaloneControlPlaneAsync } from "../../services/control-plane/src/standalone-server";
import { OpenIdLoginProvider } from "../../packages/identity/src";
import { authorizeDex, dexCallback, redirectUri, type FixtureLogin } from "../fixtures/dex-login";
import { serveNativeViewerFixture } from "../fixtures/native-viewer-server";
import { exerciseNativeViewerPage, type NativeViewerDriver } from "../fixtures/native-viewer-page";

const browserBinary = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
const workerBinary = process.env.CLOUD_CHROME_TEST_WORKER_BINARY ?? browserBinary;
const issuerText = process.env.CLOUD_CHROME_TEST_DEX_ISSUER;
const credentialsPath = process.env.CLOUD_CHROME_TEST_DEX_CREDENTIALS;
const issuerCertificate = process.env.CLOUD_CHROME_TEST_DEX_CA;
const clientOnly = process.argv.includes("--client-only");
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
  for (const name of ["CLOUD_CHROME_TEST_SPACE_ID", "CLOUD_CHROME_TEST_PAGE_ID",
    "CLOUD_CHROME_TEST_EPOCH", "CLOUD_CHROME_TEST_RUNTIME_GENERATION",
    "CLOUD_CHROME_TEST_REMOTE_URL"]) {
    assert(process.env[name], `Client-only mode requires ${name}`);
  }
}

const scratch = await mkdtemp(join(tmpdir(), "cloud-chrome-native-login-"));
const caddyName = `cloud-chrome-login-${crypto.randomUUID().slice(0, 8)}`;
const caddyImage = "caddy@sha256:5f5c8640aae01df9654968d946d8f1a56c497f1dd5c5cda4cf95ab7c14d58648";
const caddyPort = clientOnly ? undefined : await freePort();
const configuredOrigin = process.env.CLOUD_CHROME_TEST_PRODUCT_ORIGIN ??
  process.env.CLOUD_CHROME_TEST_WORKER_ORIGIN;
const gatewayOrigin = clientOnly
  ? configuredOrigin
  : `https://worker.test:${caddyPort}`;
assert(gatewayOrigin && new URL(gatewayOrigin).origin === gatewayOrigin,
  "Product/worker origin must be an origin with no path");
if (clientOnly) {
  assert.equal(new URL(gatewayOrigin!).protocol, "https:",
    "Client-only mode requires a configured HTTPS product/worker origin");
  assert.equal(process.env.CLOUD_CHROME_TEST_WORKER_ORIGIN ?? gatewayOrigin, gatewayOrigin,
    "Product origin must match the pinned worker origin");
}
const issuer = new URL(issuerText);
const credentials = await Bun.file(credentialsPath).json() as FixtureLogin[];
assert(credentials[0], "Dex owner fixture is missing");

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

async function waitFor<T>(condition: () => Promise<T>, description: string,
                          timeoutMs = 20_000): Promise<T> {
  const deadline = Date.now() + timeoutMs;
  do {
    const result = await condition();
    if (result) return result;
    await Bun.sleep(75);
  } while (Date.now() < deadline);
  throw new Error(`Timed out: ${description}`);
}

interface CdpConnection {
  socket: WebSocket;
  call(method: string, params?: object): Promise<Record<string, any>>;
  onEvent(callback: (method: string, params: Record<string, any>) => void): void;
}

class CdpProtocolError extends Error {
  constructor(readonly method: string, readonly code: number | undefined) {
    super(`CDP protocol error for ${method} (${code ?? "unknown"})`);
  }
}

async function connectCdp(url: string): Promise<CdpConnection> {
  const socket = new WebSocket(url);
  let nextId = 0;
  const pending = new Map<number, {
    method: string;
    resolve(value: Record<string, any>): void;
    reject(error: Error): void;
  }>();
  const listeners: Array<(method: string, params: Record<string, any>) => void> = [];
  socket.addEventListener("message", (event) => {
    const message = JSON.parse(event.data as string) as Record<string, any>;
    if (typeof message.id === "number") {
      const completion = pending.get(message.id);
      if (message.error) {
        completion?.reject(new CdpProtocolError(
          completion.method,
          typeof (message.error as Record<string, unknown>).code === "number"
            ? (message.error as Record<string, number>).code
            : undefined,
        ));
      } else {
        completion?.resolve(message.result ?? {});
      }
    } else if (typeof message.method === "string") {
      for (const listener of listeners) listener(message.method, message.params ?? {});
    }
  });
  const rejectPending = () => {
    for (const completion of pending.values()) {
      completion.reject(new Error("CDP socket closed"));
    }
    pending.clear();
  };
  socket.addEventListener("close", rejectPending);
  socket.addEventListener("error", rejectPending);
  await waitFor(async () => socket.readyState === WebSocket.OPEN, "CDP socket");
  return {
    socket,
    call(method, params = {}) {
      const id = ++nextId;
      const completion = Promise.withResolvers<Record<string, any>>();
      const timer = setTimeout(() => {
        pending.delete(id);
        completion.reject(new Error(`CDP timeout for ${method}`));
      }, 12_000);
      pending.set(id, { method, resolve: completion.resolve, reject: completion.reject });
      try {
        socket.send(JSON.stringify({ id, method, params }));
      } catch {
        clearTimeout(timer);
        pending.delete(id);
        completion.reject(new Error("CDP socket send failed"));
      }
      return completion.promise.finally(() => {
        clearTimeout(timer);
        pending.delete(id);
      });
    },
    onEvent(callback) { listeners.push(callback); },
  };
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
  const point = await evaluate<{ x: number; y: number }>(cdp, `(() => {
    const element = document.querySelector(${JSON.stringify(selector)});
    if (!element) throw new Error('Viewer control is missing');
    element.scrollIntoView({block: 'center', inline: 'center'});
    const rect = element.getBoundingClientRect();
    return {x: (rect.left + rect.right) / 2, y: (rect.top + rect.bottom) / 2};
  })()`);
  await trustedClick(cdp, point);
}

async function typeViewerText(cdp: CdpConnection, text: string): Promise<void> {
  await cdp.call("Input.insertText", { text });
}

async function selectViewerText(cdp: CdpConnection): Promise<void> {
  const modifier = process.platform === "darwin" ? 4 : 2;
  await cdp.call("Input.dispatchKeyEvent", {
    type: "keyDown", key: "a", code: "KeyA", modifiers: modifier, windowsVirtualKeyCode: 65,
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
  return {
    evaluate: <T>(expression: string) => evaluate<T>(cdp, expression),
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
    selectAll: () => selectViewerText(cdp),
    clearSelectedText: () => clearSelectedViewerText(cdp),
    clickRemotePoint: async (x, y) => trustedClick(cdp, await viewerPointForRemotePixel(cdp, x, y)),
    dragRemote: (fromX, fromY, toX, toY) => dragRemote(cdp, fromX, fromY, toX, toY),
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

async function selectLocalFile(cdp: CdpConnection, path: string): Promise<void> {
  chooserBackendNodeId = undefined;
  const point = await evaluate<{ x: number; y: number }>(cdp, `(() => {
    const input = document.querySelector('#local-file');
    input.scrollIntoView({block:'center'});
    const rect = input.getBoundingClientRect();
    return {x:rect.left + 25, y:(rect.top + rect.bottom) / 2};
  })()`);
  await trustedClick(cdp, point);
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
const authorizationHeaders: Array<{ origin: string; token: string }> = [];
const localDownloadEvents: string[] = [];
const uploadBytes = new Uint8Array([128, 0, 1, 3, 255]);
const downloadBytes = new Uint8Array([0, 33, 255, 64, 128]);
let chooserBackendNodeId: number | undefined;
let viewerExecutionContextsCleared = false;
let viewerTopLevelNavigationUrl: string | undefined;
let server: Awaited<ReturnType<typeof createStandaloneControlPlaneAsync>> | undefined;
let workerAccessToken: string | undefined;
let browser: ReturnType<typeof Bun.spawn> | undefined;
let xvfb: ReturnType<typeof Bun.spawn> | undefined;
let browserEnv: Record<string, string | undefined> = process.env;
let caddyStarted = false;
let fixture: ReturnType<typeof Bun.serve> | undefined;

class RendererControlsOnlyComplete extends Error {}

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
    console.log("Using an isolated Xvfb display for device clipboard verification");
  }
  const caddyFile = join(scratch, "Caddyfile");
  let pins = "";
  const suppliedPins = process.env.CLOUD_CHROME_TEST_CERT_SPKI_PINS?.split(",")
    .map(pin => pin.trim()).filter(Boolean) ?? [];
  if (!clientOnly) {
    const certPath = join(scratch, "worker.crt");
    const keyPath = join(scratch, "worker.key");
    openssl(["req", "-new", "-newkey", "rsa:2048", "-nodes", "-x509", "-days", "1",
      "-subj", "/CN=worker.test", "-addext", "subjectAltName=DNS:worker.test",
      "-keyout", keyPath, "-out", certPath]);
    suppliedPins.push(spki(issuerCertificate!));
    suppliedPins.push(spki(certPath));
    await writeFile(caddyFile, `{
  admin off
  auto_https disable_redirects
}
https://worker.test:${caddyPort} {
  bind 127.0.0.1
  tls /run/fixture/worker.crt /run/fixture/worker.key
  reverse_proxy 127.0.0.1:__CONTROL_PORT__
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

    fixture = serveNativeViewerFixture(0);

    server = await createStandaloneControlPlaneAsync({
      runtime: "chromium", hostname: "127.0.0.1", port: 0,
      authToken: workerAccessToken,
      chromeBinary: workerBinary!,
      userDataRoot: join(scratch, "worker-profiles"),
      noSandbox: true,
      startupTimeoutMs: 20_000,
      productIdentityProvider: productProvider,
      principalId: ownerSession.subjectId,
    });
    const controlPort = new URL(server.commandUrl).port;
    await writeFile(caddyFile, (await Bun.file(caddyFile).text()).replace(
      "__CONTROL_PORT__", controlPort), { mode: 0o600 });
    const caddy = Bun.spawnSync([
      "docker", "run", "--rm", "--detach", "--name", caddyName,
      "--network", "host",
      "--mount", `type=bind,src=${scratch},dst=/run/fixture,readonly`,
      "--mount", `type=bind,src=${caddyFile},dst=/etc/caddy/Caddyfile,readonly`,
      caddyImage, "caddy", "run", "--config", "/etc/caddy/Caddyfile",
    ]);
    assert.equal(caddy.exitCode, 0,
      `Could not start temporary local TLS gateway (${caddy.exitCode}): ${caddy.stderr.toString().slice(0, 512)}`);
    caddyStarted = true;
    await waitFor(async () => {
      const probe = Bun.spawn(["curl", "--silent", "--show-error", "--insecure", "--max-time", "2",
        "--resolve", `worker.test:${caddyPort}:127.0.0.1`, `${gatewayOrigin}/healthz`], {
        stdout: "pipe", stderr: "ignore",
      });
      const [exitCode, output] = await Promise.all([
        probe.exited,
        new Response(probe.stdout).text(),
      ]);
      return exitCode === 0 && output.includes("ok");
    }, "TLS gateway health route");
  }

  const profile = join(scratch, "viewer-profile");
  browser = Bun.spawn([
    browserBinary, ...(!clientOnly ? ["--no-sandbox"] : []), "--disable-gpu",
    "--no-first-run", "--no-default-browser-check", "--remote-allow-origins=*",
    ...(process.platform === "linux" ? ["--ozone-platform=x11"] : []),
    "--enable-features=CloudChromeRemoteViewer", "--allow-chrome-scheme-url",
    `--user-data-dir=${profile}`, "--remote-debugging-port=0",
    ...(process.env.CLOUD_CHROME_TEST_HOST_RESOLVER_RULES
      ? [`--host-resolver-rules=${process.env.CLOUD_CHROME_TEST_HOST_RESOLVER_RULES}`]
      : clientOnly ? [] : ["--host-resolver-rules=MAP worker.test 127.0.0.1"]),
    ...(pins ? [`--ignore-certificate-errors-spki-list=${pins}`] : []),
    `--cloud-chrome-remote-worker-origin=${gatewayOrigin}`,
    `--cloud-chrome-product-origin=${gatewayOrigin}`,
    `--cloud-chrome-product-issuer=${issuer.href.replace(/\/$/, "")}`,
    "chrome://cloud-chrome-remote/",
  ], { stdin: "ignore", stdout: "ignore", stderr: "ignore", env: browserEnv });

  const debugPortText = await waitFor(async () => {
    const file = Bun.file(join(profile, "DevToolsActivePort"));
    return await file.exists() ? (await file.text()).split("\n")[0] : undefined;
  }, "viewer DevTools port");
  const debugPort = Number(debugPortText);
  const pages = () => fetch(`http://127.0.0.1:${debugPort}/json/list`)
    .then(response => response.json()) as Promise<Array<{
      url: string; webSocketDebuggerUrl: string; type: string;
    }>>;
  const firstPage = await waitFor(async () =>
    (await pages()).find(page => page.type === "page"), "initial browser page");
  assert(firstPage);
  const viewer = await connectCdp(firstPage.webSocketDebuggerUrl);
  sockets.push(viewer.socket);
  if (firstPage.url !== "chrome://cloud-chrome-remote/") {
    await viewer.call("Page.enable");
    await viewer.call("Page.navigate", { url: "chrome://cloud-chrome-remote/" });
  }
  const viewerPage = await waitFor(async () =>
    (await pages()).find(page => page.url === "chrome://cloud-chrome-remote/"), "native viewer page");
  assert(viewerPage);
  await viewer.call("Page.bringToFront");
  const browserVersion = await fetch(`http://127.0.0.1:${debugPort}/json/version`).then(response => response.json()) as {
    webSocketDebuggerUrl: string;
  };
  const browserControl = await connectCdp(browserVersion.webSocketDebuggerUrl);
  sockets.push(browserControl.socket);
  await browserControl.call("Browser.grantPermissions", {
    origin: "chrome://cloud-chrome-remote",
    permissions: ["clipboardReadWrite", "clipboardSanitizedWrite"],
  });
  await viewer.call("Network.enable");
  await viewer.call("Log.enable");
  await viewer.call("Page.enable");
  await viewer.call("Runtime.enable");
  const requestUrls = new Map<string, string>();
  const extraHeaders = new Map<string, Record<string, string>>();
  let observeStaleSession = false;
  let staleRequest: { method: string; expectedRuntimeGeneration: number; spaceId: string; pageId: string } | undefined;
  const downloadDirectory = join(scratch, "downloads");
  const uploadPath = join(scratch, "viewer-upload.bin");
  const oversizedPath = join(scratch, "viewer-upload-oversized.bin");
  await mkdir(downloadDirectory);
  await writeFile(uploadPath, uploadBytes);
  await writeFile(oversizedPath, new Uint8Array(256 * 1024 + 1));
  const recordAuthorization = (requestId: string) => {
    const url = requestUrls.get(requestId);
    const headers = extraHeaders.get(requestId);
    if (!url || !headers) return;
    const authorization = Object.entries(headers)
      .find(([name]) => name.toLowerCase() === "authorization")?.[1];
    if (!authorization) return;
    assert(url.startsWith(gatewayOrigin + "/"),
      "A product bearer was sent outside the configured product and worker origin");
    authorizationHeaders.push({
      origin: gatewayOrigin,
      token: authorization.replace(/^Bearer\s+/i, ""),
    });
    requestUrls.delete(requestId);
    extraHeaders.delete(requestId);
  };
  viewer.onEvent((method, params) => {
    if (method === "Network.requestWillBeSent") {
      if (observeStaleSession && params.request.url === gatewayOrigin + "/viewer/session" &&
          params.request.method === "POST") {
        staleRequest = JSON.parse(params.request.postData);
      }
      requestUrls.set(params.requestId, params.request.url);
      recordAuthorization(params.requestId);
    } else if (method === "Network.requestWillBeSentExtraInfo") {
      extraHeaders.set(params.requestId, params.headers ?? {});
      recordAuthorization(params.requestId);
    } else if (method === "Network.webSocketHandshakeResponseReceived") {
      webSocketHandshakes.push(params.response.status);
    } else if (method === "Page.fileChooserOpened") {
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
  await viewer.call("Page.enable");
  await viewer.call("Page.setInterceptFileChooserDialog", { enabled: true });
  await viewer.call("Browser.setDownloadBehavior", {
    behavior: "allow", downloadPath: downloadDirectory, eventsEnabled: true,
  });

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

  const connectionValues: Record<string, string> = clientOnly ? {
    "#space-id": process.env.CLOUD_CHROME_TEST_SPACE_ID!,
    "#page-id": process.env.CLOUD_CHROME_TEST_PAGE_ID!,
    "#lease-epoch": process.env.CLOUD_CHROME_TEST_EPOCH!,
    "#runtime-generation": process.env.CLOUD_CHROME_TEST_RUNTIME_GENERATION!,
  } : {
    "#space-id": server!.spaceId,
    "#page-id": server!.pageId,
    "#lease-epoch": String(server!.epoch),
    "#runtime-generation": String(server!.runtimeGeneration),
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
    `!document.querySelector('#controls').hidden && !document.querySelector('#surface').hidden`),
  "authenticated remote surface", 25_000);
  await evaluate(viewer, `(() => {
    document.querySelector('#remote-url').value = ${JSON.stringify(
      clientOnly ? process.env.CLOUD_CHROME_TEST_REMOTE_URL : fixture!.url.href)};
    document.querySelector('#navigate').requestSubmit();
    return true;
  })()`);
  await waitFor(() => evaluate<boolean>(viewer,
    `document.querySelector('#remote-title').textContent === 'Native login fixture'`),
  "remote page after product sign-in", 15_000);
  let workerObserver: CdpConnection | undefined;
  if (!clientOnly) {
    const workerCdpPort = server?.runtime?.cdpPort;
    assert(workerCdpPort, "Standalone worker runtime has no DevTools port for latency diagnosis");
    workerObserver = await connectWorkerPageObserver(workerCdpPort, fixture!.url.href);
    sockets.push(workerObserver.socket);
  }
  await exerciseNativeViewerPage(nativeViewerDriver(viewer, workerObserver));
  if (legacyViewerTestAdapter) {
    console.log("PASS isolated renderer controls journey using the compiled legacy viewer control surface");
    throw new RendererControlsOnlyComplete();
  }

  const remoteFixtureUrl = clientOnly
    ? process.env.CLOUD_CHROME_TEST_REMOTE_URL!
    : fixture!.url.href;
  await evaluate(viewer, `(document.querySelector('#file-controls').open = true, true)`);
  await selectLocalFile(viewer, oversizedPath);
  await waitFor(() => evaluate<boolean>(viewer,
    `document.querySelector('#file-status').textContent.includes('256 KiB')`),
  "oversized file chooser rejection");
  assert.equal(await evaluate<boolean>(viewer,
    `document.querySelector('#local-file').files.length === 0`), true);
  await selectLocalFile(viewer, uploadPath);
  await click(viewer, "file-upload");
  await clickRemotePoint(viewer, 60, 38);
  await waitFor(() => evaluate<boolean>(viewer,
    `document.querySelector('#file-status').textContent === 'File selected in the remote tab.'`),
  "remote file field upload");
  const receivedBytes = await waitFor(async () => readFixtureUpload(remoteFixtureUrl),
    "uploaded fixture bytes", 15_000);
  assert.deepEqual(receivedBytes, uploadBytes);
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
  const downloadedBytes = await waitFor(async () =>
    readFile(downloadDestination).catch(() => undefined), "saved local download", 15_000)
    .catch(error => {
      console.log(JSON.stringify({ downloadEvents: localDownloadEvents }));
      throw error;
    });
  assert(downloadedBytes);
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
  console.log("PASS document change cleared file chooser state and revoked prepared download URL");

  await waitFor(async () => authorizationHeaders.length > 0, "session bearer sent to pinned origin");
  const nativeSessionId = authorizationHeaders[0]!.token;
  assert(await isSessionActive(nativeSessionId, productProvider, gatewayOrigin),
    "Native product session did not exist before logout");
  assert(webSocketHandshakes.some(status => status === 101), "Viewer WebSocket did not connect");
  console.log("PASS product session controls a registered viewer and reaches only its pinned TLS origin");

  await click(viewer, "disconnect");
  await waitFor(() => evaluate<boolean>(viewer,
    `document.querySelector('#surface').hidden && !document.querySelector('#connection').elements.namedItem('space-id').disabled`),
  "viewer disconnect");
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
  assert(await isSessionActive(nativeSessionId, productProvider, gatewayOrigin),
    "Disconnect/reconnect unexpectedly revoked the product session");
  console.log("PASS viewer disconnect and reconnect reuse the same runtime and product session");

  if (clientOnly && process.argv.includes("--restart-checks")) {
    const sshConfig = process.env.CLOUD_CHROME_TEST_SSH_CONFIG;
    const sshTarget = process.env.CLOUD_CHROME_TEST_SSH_TARGET;
    assert(sshConfig && sshTarget, "Gateway interruption requires the private worker connection");
    const handshakesBeforeLoss = webSocketHandshakes.filter(status => status === 101).length;
    const gatewayRestart = Bun.spawn(["ssh", "-F", sshConfig, sshTarget,
      "docker", "restart", "--time", "1", "cloud-chromium-native-login-gateway"], {
      stdout: "ignore", stderr: "ignore", timeout: 30_000,
    });
    assert.equal(await gatewayRestart.exited, 0, "Could not interrupt the fixture TLS gateway");
    await waitFor(() => evaluate<boolean>(viewer,
      `document.querySelector('#surface').hidden && !document.querySelector('#reconnect').hidden &&
        document.querySelector('#settings').disabled`), "viewer detected loss of the worker connection");
    await waitFor(async () => isSessionActive(nativeSessionId, undefined, gatewayOrigin).catch(() => false),
      "worker TLS gateway recovered with the original session");
    const started = performance.now();
    await click(viewer, "reconnect");
    await waitFor(() => evaluate<boolean>(viewer,
      `!document.querySelector('#surface').hidden && document.querySelector('#remote-title').textContent === 'Native login fixture'`),
    "live pixels and restored title after worker network loss", 25_000);
    const recoveryMs = Math.round(performance.now() - started);
    assert(webSocketHandshakes.filter(status => status === 101).length > handshakesBeforeLoss,
      "The reconnected surface did not establish a fresh WebSocket");
    const restoredScope = await evaluate<string>(viewer, "document.querySelector('#scope').textContent");
    assert(restoredScope.startsWith(connectionValues["#space-id"] + " / " + connectionValues["#page-id"] +
      " · Runtime " + connectionValues["#runtime-generation"] + " · "), "Reconnect restored a different target");
    console.log("PASS gateway interruption and warm reconnect restored the same Space, page and runtime in " + recoveryMs + " ms after reconnect");
  }

  await click(viewer, "sign-out");
  await waitFor(() => evaluate<boolean>(viewer,
    `document.querySelector('#account-status').textContent === 'Not signed in'`), "explicit sign-out");
  assert.equal(await isSessionActive(nativeSessionId, productProvider, gatewayOrigin), false,
    "Explicit sign-out did not revoke the product session");
  assert.equal(await evaluate<boolean>(viewer, `document.querySelector('#surface').hidden`), true);
  console.log("PASS explicit sign-out revokes the session and closes the remote surface");

  const secondSessionRequestStart = authorizationHeaders.length;
  await click(viewer, "sign-in");
  await Bun.sleep(250);
  const secondAuthPage = (await pages()).find(page =>
    page.type === "page" && page.url.startsWith(issuer.origin + "/dex/auth"));
  if (secondAuthPage) {
    const secondAuth = await connectCdp(secondAuthPage.webSocketDebuggerUrl);
    sockets.push(secondAuth.socket);
    await secondAuth.call("Runtime.enable");
    const loginFormVisible = await waitFor(() => evaluate<boolean>(secondAuth,
      `document.readyState === 'complete' && (!!document.querySelector('input[type=password]') || location.pathname.endsWith('/complete'))`),
    "second Dex authorization response");
    if (loginFormVisible && await evaluate<boolean>(secondAuth,
      `!!document.querySelector('input[type=password]')`)) {
      await evaluate(secondAuth, `(() => {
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
    }
  }
  await waitFor(() => evaluate<boolean>(viewer,
    `document.querySelector('#account-status').textContent.startsWith('Signed in')`),
  "second native sign-in", 25_000);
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
  await waitFor(async () => authorizationHeaders.length > secondSessionRequestStart,
    "second session bearer");
  const teardownSessionId = authorizationHeaders.slice(secondSessionRequestStart)
    .map(header => header.token).find(token => token !== nativeSessionId);
  assert(teardownSessionId, "Second browser login did not use a new product session");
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
    await click(viewer, "sign-in");
    await completeDexLogin(viewer, pages, issuer, credentials[0]!);
    await waitFor(() => evaluate<boolean>(viewer,
      `document.querySelector('#account-status').textContent.startsWith('Signed in')`),
    "fresh product session after restart", 25_000);

    const freshSessionRequestStart = authorizationHeaders.length;
    for (const [selector, key] of Object.entries({
      "#space-id": "CLOUD_CHROME_TEST_SPACE_ID",
      "#page-id": "CLOUD_CHROME_TEST_PAGE_ID",
      "#lease-epoch": "CLOUD_CHROME_TEST_EPOCH",
      "#runtime-generation": "CLOUD_CHROME_TEST_RUNTIME_GENERATION",
    })) connectionValues[selector] = newScope[key]!;
    const freshGeneration = connectionValues["#runtime-generation"];
    connectionValues["#runtime-generation"] = String(oldGeneration);
    observeStaleSession = true;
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
    observeStaleSession = false;
    assert(staleRequest, "The viewer did not request a stream");
    assert.equal(staleRequest.method, "page.stream");
    assert.equal(staleRequest.expectedRuntimeGeneration, oldGeneration);
    assert.equal(staleRequest.spaceId, connectionValues["#space-id"]);
    assert.equal(staleRequest.pageId, connectionValues["#page-id"]);
    const foundFreshSessionId = await waitFor(async () => authorizationHeaders
      .slice(freshSessionRequestStart).map(header => header.token)
      .find(token => token !== teardownSessionId), "fresh session authorization", 15_000);
    assert(foundFreshSessionId);
    const freshSessionId = foundFreshSessionId;
    assert(await isSessionActive(freshSessionId, undefined, gatewayOrigin));
    // The viewer discards the body of a declined session. Reissue its observed
    // request with a fresh deadline to verify the server's precise rejection.
    const probeId = crypto.randomUUID();
    const rejectedResponse = await fetch(new URL("/viewer/session", gatewayOrigin), {
      method: "POST", credentials: "omit", redirect: "error", signal: AbortSignal.timeout(8_000),
      headers: { authorization: "Bearer " + freshSessionId, "content-type": "application/json" },
      body: JSON.stringify({ ...staleRequest, requestId: probeId, deadlineMs: Date.now() + 8_000 })
    });
    const rejected = await rejectedResponse.json();
    assert.equal(rejected.requestId, probeId);
    assert.equal(rejected.status, "failed");
    assert.equal(rejected.errorCode, "RUNTIME_REPLACED");
    assert.equal(rejected.runtimeGeneration, Number(freshGeneration));
    assert(!Object.hasOwn(rejected, "ticket"), "A stale runtime received a viewer ticket");
    finalSessionId = freshSessionId;
    console.log("PASS product API rejects the prior runtime generation after restart");
    await postProduct(gatewayOrigin, "/product/runtime", freshSessionId, {
      spaceId: newScope["CLOUD_CHROME_TEST_SPACE_ID"], action: "open",
    });
    const spaces = await getProductSpaces(gatewayOrigin, freshSessionId);
    const currentSpace = spaces.find(space => space.id === newScope["CLOUD_CHROME_TEST_SPACE_ID"]);
    assert(currentSpace?.lease, "Reopened Space did not publish its current lease");
    assert(currentSpace.lease.runtimeGeneration > oldGeneration,
      "Runtime generation did not increase after restart");
    await click(viewer, "disconnect");
    connectionValues["#runtime-generation"] = freshGeneration;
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
    assert(await isSessionActive(freshSessionId, undefined, gatewayOrigin));
    console.log("PASS native viewer reopens on the restarted runtime after fresh sign-in");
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

  console.log(JSON.stringify({
    browser: process.platform === "darwin" ? "macOS Chromium" : "Linux Chromium",
    dexIssuer: issuer.href,
    workerOrigin: gatewayOrigin,
    bearerRequests: authorizationHeaders.length,
    authOrigins: [...new Set(authorizationHeaders.map(header => header.origin))],
    allAuthRequestsPinned: authorizationHeaders.every(header => header.origin === gatewayOrigin),
    webSocketStatuses: webSocketHandshakes,
  }));
} catch (error) {
  if (!(error instanceof RendererControlsOnlyComplete)) throw error;
} finally {
  for (const socket of sockets) socket.close();
  browser?.kill();
  await browser?.exited;
  xvfb?.kill();
  await xvfb?.exited;
  if (caddyStarted) Bun.spawnSync(["docker", "rm", "--force", caddyName], { stdout: "ignore", stderr: "ignore" });
  await server?.stop();
  await fixture?.stop(true);
  await rm(scratch, { recursive: true, force: true });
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
  const response = await fetch(`${origin}/product/spaces`, {
    headers: { authorization: `Bearer ${sessionId}` },
    credentials: "omit",
    redirect: "error",
    signal: AbortSignal.timeout(8_000),
  });
  return response.ok;
}

async function readFixtureUpload(baseUrl: string): Promise<Uint8Array | undefined> {
  const response = await fetch(new URL("/received", baseUrl), {
    cache: "no-store", credentials: "omit", redirect: "error",
    signal: AbortSignal.timeout(8_000),
  });
  if (!response.ok) return undefined;
  return new Uint8Array(await response.arrayBuffer());
}

async function getProductSpaces(
  origin: string,
  sessionId: string,
): Promise<Array<{ id: string; lease?: { epoch: number; runtimeGeneration: number } }>> {
  const response = await fetch(`${origin}/product/spaces`, {
    headers: { authorization: `Bearer ${sessionId}` },
    credentials: "omit",
    redirect: "error",
    signal: AbortSignal.timeout(8_000),
  });
  assert.equal(response.status, 200, "Product API did not return the signed-in user's Spaces");
  return response.json() as Promise<Array<{
    id: string; lease?: { epoch: number; runtimeGeneration: number };
  }>>;
}

async function postProduct(
  origin: string,
  path: string,
  sessionId: string,
  body: object,
): Promise<void> {
  const response = await fetch(`${origin}${path}`, {
    method: "POST",
    headers: {
      authorization: `Bearer ${sessionId}`,
      "content-type": "application/json",
    },
    body: JSON.stringify(body),
    credentials: "omit",
    redirect: "error",
    signal: AbortSignal.timeout(60_000),
  });
  assert.equal(response.status, 200, "Product API runtime operation failed");
  await response.body?.cancel();
}

async function completeDexLogin(
  _viewer: CdpConnection,
  pages: () => Promise<Array<{ url: string; webSocketDebuggerUrl: string; type: string }>>,
  issuer: URL,
  credential: FixtureLogin,
): Promise<void> {
  const authPage = await waitFor(async () => [...await pages()].reverse().find(page =>
    page.type === "page" && (page.url.startsWith(issuer.origin + "/dex/auth") ||
      page.url.startsWith("http://127.0.0.1:49152/"))), "Dex reauthentication tab");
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
