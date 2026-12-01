import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { createServer } from "node:net";
import { createStandaloneControlPlaneAsync } from "../../services/control-plane/src/standalone-server";
import { OpenIdLoginProvider } from "../../packages/identity/src";
import { authorizeDex, dexCallback, redirectUri, type FixtureLogin } from "../fixtures/dex-login";
import { exerciseNativeViewerPage, nativeViewerFixtureHtml } from "../fixtures/native-viewer-page";

const browserBinary = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
const workerBinary = process.env.CLOUD_CHROME_TEST_WORKER_BINARY ?? browserBinary;
const issuerText = process.env.CLOUD_CHROME_TEST_DEX_ISSUER;
const credentialsPath = process.env.CLOUD_CHROME_TEST_DEX_CREDENTIALS;
const issuerCertificate = process.env.CLOUD_CHROME_TEST_DEX_CA;
const clientOnly = process.argv.includes("--client-only");
assert(browserBinary && issuerText && credentialsPath,
  "Set native Chrome, Go Dex issuer, and fixture credentials");
assert(clientOnly || (workerBinary && issuerCertificate),
  "Standalone mode also needs a worker binary and Dex CA path");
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

async function connectCdp(url: string): Promise<CdpConnection> {
  const socket = new WebSocket(url);
  let nextId = 0;
  const pending = new Map<number, (value: Record<string, any>) => void>();
  const listeners: Array<(method: string, params: Record<string, any>) => void> = [];
  socket.addEventListener("message", (event) => {
    const message = JSON.parse(event.data as string) as Record<string, any>;
    if (typeof message.id === "number") {
      pending.get(message.id)?.(message.result ?? {});
    } else if (typeof message.method === "string") {
      for (const listener of listeners) listener(message.method, message.params ?? {});
    }
  });
  await waitFor(async () => socket.readyState === WebSocket.OPEN, "CDP socket");
  return {
    socket,
    call(method, params = {}) {
      const id = ++nextId;
      const completion = Promise.withResolvers<Record<string, any>>();
      pending.set(id, completion.resolve);
      socket.send(JSON.stringify({ id, method, params }));
      return completion.promise.finally(() => pending.delete(id));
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
  await evaluate(cdp, `(document.querySelector('#${id}').click(), true)`);
}

const sockets: WebSocket[] = [];
const webSocketHandshakes: number[] = [];
const authorizationHeaders: Array<{ origin: string; token: string }> = [];
let server: Awaited<ReturnType<typeof createStandaloneControlPlaneAsync>> | undefined;
let browser: ReturnType<typeof Bun.spawn> | undefined;
let caddyStarted = false;
let fixture: ReturnType<typeof Bun.serve> | undefined;

try {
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
    productProvider = await OpenIdLoginProvider.discover({
      issuer, clientId: "cloud-chromium", redirectUri,
    });
    const preflight = await productProvider.beginLogin({ redirectUri: redirectUri.href });
    const ownerSession = await productProvider.completeLogin(dexCallback(
      preflight, await authorizeDex(preflight, credentials[0], issuer)));

    fixture = Bun.serve({
      hostname: "127.0.0.1", port: 0,
      fetch(request) {
        assert.equal(request.headers.has("authorization"), false,
          "An arbitrary fixture page received an Authorization header");
        return new Response(nativeViewerFixtureHtml, {
          headers: { "content-type": "text/html", "cache-control": "no-store" },
        });
      },
    });

    server = await createStandaloneControlPlaneAsync({
      runtime: "chromium", hostname: "127.0.0.1", port: 0,
      authToken: crypto.randomUUID(),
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
      caddyImage, "run", "--config", "/etc/caddy/Caddyfile",
    ]);
    assert.equal(caddy.exitCode, 0, "Could not start temporary local TLS gateway");
    caddyStarted = true;
    await waitFor(async () => {
      const probe = Bun.spawnSync(["curl", "--silent", "--show-error", "--insecure",
        "--resolve", `worker.test:${caddyPort}:127.0.0.1`, `${gatewayOrigin}/healthz`]);
      return probe.exitCode === 0 && probe.stdout.toString().includes("ok");
    }, "TLS gateway health route");
  }

  const profile = join(scratch, "viewer-profile");
  browser = Bun.spawn([
    browserBinary, "--headless", ...(!clientOnly ? ["--no-sandbox"] : []), "--disable-gpu",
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
  ], { stdin: "ignore", stdout: "ignore", stderr: "ignore" });

  const debugPortText = await waitFor(async () => {
    const file = Bun.file(join(profile, "DevToolsActivePort"));
    return await file.exists() ? (await file.text()).split("\n")[0] : undefined;
  }, "viewer DevTools port");
  const debugPort = Number(debugPortText);
  const pages = () => fetch(`http://127.0.0.1:${debugPort}/json/list`)
    .then(response => response.json()) as Promise<Array<{
      url: string; webSocketDebuggerUrl: string; type: string;
    }>>;
  const viewerPage = await waitFor(async () =>
    (await pages()).find(page => page.url === "chrome://cloud-chrome-remote/"), "native viewer page");
  assert(viewerPage);
  const viewer = await connectCdp(viewerPage.webSocketDebuggerUrl);
  sockets.push(viewer.socket);
  await viewer.call("Network.enable");
  await viewer.call("Log.enable");
  const requestUrls = new Map<string, string>();
  const extraHeaders = new Map<string, Record<string, string>>();
  const viewerSessionStatuses: number[] = [];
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
      requestUrls.set(params.requestId, params.request.url);
      recordAuthorization(params.requestId);
    } else if (method === "Network.requestWillBeSentExtraInfo") {
      extraHeaders.set(params.requestId, params.headers ?? {});
      recordAuthorization(params.requestId);
    } else if (method === "Network.webSocketHandshakeResponseReceived") {
      webSocketHandshakes.push(params.response.status);
    } else if (method === "Network.responseReceived" &&
               new URL(params.response.url).pathname === "/viewer/session") {
      viewerSessionStatuses.push(params.response.status);
    }
  });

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
  await exerciseNativeViewerPage(expression => evaluate(viewer, expression));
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
    const beforeStaleRequest = viewerSessionStatuses.length;
    await evaluate(viewer, `(() => {
      for (const [selector, value] of Object.entries(${JSON.stringify(connectionValues)})) {
        document.querySelector(selector).value = value;
      }
      document.querySelector('#connection').requestSubmit();
      return true;
    })()`);
    await waitFor(async () => viewerSessionStatuses.slice(beforeStaleRequest).includes(409),
      "old runtime generation rejection", 15_000);
    const foundFreshSessionId = await waitFor(async () => authorizationHeaders
      .slice(freshSessionRequestStart).map(header => header.token)
      .find(token => token !== teardownSessionId), "fresh session authorization", 15_000);
    assert(foundFreshSessionId);
    const freshSessionId = foundFreshSessionId;
    assert(await isSessionActive(freshSessionId, undefined, gatewayOrigin));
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
  await viewer.call("Page.navigate", { url: clientOnly
    ? process.env.CLOUD_CHROME_TEST_REMOTE_URL!
    : fixture!.url.href });
  await waitFor(async () => !await isSessionActive(finalSessionId, productProvider, gatewayOrigin),
    "native session revocation on WebUI navigation", 10_000);
  assert.equal(await evaluate<boolean>(viewer, `window.productSession === undefined`), true);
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
} finally {
  for (const socket of sockets) socket.close();
  browser?.kill();
  await browser?.exited;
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
