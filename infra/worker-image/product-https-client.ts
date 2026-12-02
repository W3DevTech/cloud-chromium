import assert from "node:assert/strict";
import { readFile, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import {
  OpenIdLoginProvider, type LoginStart, type ProductSession
} from "../../packages/identity/src";

const fixturePageId = process.env.CLOUD_CHROME_TEST_PAGE_ID ?? "page-1";
const issuer = new URL(process.env.CLOUD_CHROME_TEST_DEX_ISSUER ?? "https://dex.test:5556/dex");
const worker = new URL(process.env.CLOUD_CHROME_TEST_PRODUCT_ORIGIN ?? "https://worker.test");
assert(issuer.protocol === "https:" && worker.protocol === "https:", "The acceptance fixture requires TLS");
const redirectUri = "http://127.0.0.1:49152/callback";
const redirect = new URL(redirectUri);
const tls = { ca: Bun.file(process.env.NODE_EXTRA_CA_CERTS ?? "/run/fixture/client-cas.pem"), rejectUnauthorized: true };
interface User { email: string; password: string }
const users = await Bun.file(process.env.CLOUD_CHROME_TEST_DEX_CREDENTIALS ?? "/run/fixture/credentials.json").json() as User[];
const mode = process.argv[2];
if (mode === "owner") {
  const provider = await OpenIdLoginProvider.discover({ issuer, clientId: "cloud-chromium", redirectUri: redirect });
  const start = await provider.beginLogin({ redirectUri });
  const account = await provider.completeLogin(await authorizationResult(start, users[0]!));
  console.log(account.subjectId);
} else if (mode === "verify") {
  await ready();
  const owner = await login(users[0]!);
  const guest = await login(users[1]!);
  assert.ok(owner.subjectId !== guest.subjectId);
  const spaces = await request("/product/spaces", 200, undefined, owner.sessionId) as {
    id: string; location: string; lease: { epoch: number; runtimeGeneration: number };
  }[];
  const expectedSpace = process.env.CLOUD_CHROME_TEST_SPACE_ID;
  if (expectedSpace === undefined) assert.equal(spaces.length, 1);
  const space = expectedSpace === undefined ? spaces[0] : spaces.find((entry) => entry.id === expectedSpace);
  assert.ok(space, "Signed-in owner could not see the configured worker Space");
  await assertNoGuestSpaces(guest.sessionId);
  const scope = {
    protocolVersion: "v1",
    spaceId: space.id,
    pageId: fixturePageId,
    expectedRuntimeGeneration: space.lease.runtimeGeneration,
    expectedEpoch: space.lease.epoch
  };
  const command = (method: string, params: unknown = {}) => ({
    ...scope, method, params, deadlineMs: Date.now() + 30_000, requestId: crypto.randomUUID()
  });
  const deniedProduct = await request("/product/commands", 403, command("pages.list"), guest.sessionId);
  assert.equal(deniedProduct.errorCode, "NOT_AUTHORIZED");
  const pages = await request("/product/commands", 200, command("pages.list"), owner.sessionId);
  assert.equal(pages.status, "applied");
  assert.ok(pages.result.pages.some((page: { pageId: string }) => page.pageId === scope.pageId));

  const workerScope = {
    spaceId: space.id, runtimeGeneration: scope.expectedRuntimeGeneration, operation: "pages.list"
  };
  await request("/product/worker-tokens", 403, workerScope, guest.sessionId);
  const issued = await request("/product/worker-tokens", 201, workerScope, owner.sessionId);
  assert.ok(!JSON.stringify(issued).includes(owner.sessionId), "Worker credential contains its parent session");
  assert.deepEqual(Object.keys(issued.claims).sort(), [
    "audience", "expiresAtMs", "issuedAtMs", "operation", "runtimeGeneration", "spaceId", "subjectId", "tokenId"
  ]);
  const issuedReceivedAt = performance.now();
  const workerLifetime = issued.claims.expiresAtMs - issued.claims.issuedAtMs;
  assert.ok(Number.isSafeInteger(workerLifetime) && workerLifetime > 0 && workerLifetime <= 60_000);
  assert.equal(issued.claims.audience, "cloud-chromium-local-worker");
  assert.ok(typeof issued.token === "string" && issued.token.length > 0 && issued.token !== owner.sessionId);
  const applied = await request("/product/worker-command", 200, command("pages.list"), issued.token);
  assert.equal(applied.status, "applied");
  await request("/product/worker-command", 403, command("page.goto", { url: "about:blank" }), issued.token);
  await request("/product/worker-command", 403, {
    ...command("pages.list"), spaceId: "not-the-authorized-space"
  }, issued.token);
  await request("/product/spaces", 403, undefined, issued.token);
  console.log("PASS Dex TLS PKCE and replay protection, owner/guest Space ACL, scoped worker command");

  if (process.env.CLOUD_CHROME_TEST_SYSTEM_STORE === "1") {
    const { signInThroughFixture } = await import("../../tests/fixtures/cli-sign-in");
    const { readProductCredential } = await import("../../apps/cli/src/product-session");
    const commandUrl = new URL("/product/commands", worker);
    const key = { service: "Cloud Chromium product sessions", name: worker.origin };
    assert((await Bun.secrets.get(key)) == null, "Test requires an unused fixture origin in the OS credential store");
    try {
      await signInThroughFixture(commandUrl, "--system-store", users[0]!, issuer, process.env.NODE_EXTRA_CA_CERTS!);
      const token = await readProductCredential(commandUrl, { kind: "system" });
      try {
        await verifyTaskCli(owner, space, command, true);
      } finally {
        await request("/product/logout", 200, {}, token);
      }
      await request("/product/spaces", 403, undefined, token);
      console.log("PASS a separate Task CLI process used the OS credential store and logout revoked its session");
    } finally {
      await Bun.secrets.delete(key);
    }
  } else {
    await verifyTaskCli(owner, space, command);
  }

  if (process.env.CLOUD_CHROME_TEST_REMOTE_URL) {
    assert.equal(space.location, "cloud", "The initial hosted Space must be advertised as cloud");
    await verifyWorkerSpaces(owner.sessionId, guest, space, new URL(process.env.CLOUD_CHROME_TEST_REMOTE_URL));
  }

  // Measure from receipt so a clock offset between the Mac and worker cannot shorten the wait.
  const remaining = workerLifetime - (performance.now() - issuedReceivedAt);
  if (remaining > 0) await Bun.sleep(Math.ceil(remaining) + 1);
  const expired = await request("/product/worker-command", 403, command("pages.list"), issued.token);
  assert.equal(expired.errorCode, "NOT_AUTHORIZED");
  const beforeFreshIssue = performance.now();
  const fresh = await request("/product/worker-tokens", 201, workerScope, owner.sessionId);
  assert.ok(typeof fresh.token === "string" && fresh.token.length > 0 && fresh.token !== issued.token,
    "Worker credential renewal must return a distinct nonempty token");
  const authorized = await request("/product/worker-command", 200, command("pages.list"), fresh.token);
  assert.equal(authorized.status, "applied");
  console.log("PASS worker credential expired while the same product session and runtime authorized a fresh credential");

  await request("/viewer/session", 403, command("page.stream"), guest.sessionId);
  const viewing = await request("/viewer/session", 201, command("page.stream"), owner.sessionId);
  assert.ok(viewing.grant.subjectId === owner.subjectId);
  assert.deepEqual(viewing.grant.capabilities, ["observe", "view"]);
  const connected = openViewer(viewing.ticket);
  try {
    await connected.firstFrame;
  } finally {
    connected.socket.close(1000);
  }
  assert.equal(await Promise.race([connected.closed, Bun.sleep(6_000).then(() => 0)]), 1000);
  const resumed = await request("/viewer/session", 201, command("page.stream"), owner.sessionId);
  assert.equal(resumed.grant.spaceId, viewing.grant.spaceId);
  assert.equal(resumed.grant.pageId, viewing.grant.pageId);
  assert.equal(resumed.grant.runtimeGeneration, viewing.grant.runtimeGeneration);
  assert.ok(resumed.grant.streamGeneration > viewing.grant.streamGeneration);
  const used = openViewer(resumed.ticket);
  const jpegBytes = await used.firstFrame;
  console.log("PASS reconnect opened a fresh live stream for the same Space, page and runtime generation");
  const unused = await request("/viewer/session", 201, command("page.stream"), owner.sessionId);
  // Recheck the new token at the logout boundary to distinguish revocation from expiry.
  assert.equal((await request("/product/worker-command", 200, command("pages.list"), fresh.token)).status, "applied");
  await request("/product/logout", 200, {}, owner.sessionId);
  await request("/product/commands", 403, command("pages.list"), owner.sessionId);
  await request("/product/worker-command", 403, command("pages.list"), fresh.token);
  assert.ok(performance.now() - beforeFreshIssue < fresh.claims.expiresAtMs - fresh.claims.issuedAtMs);
  assert.equal(await Promise.race([used.closed, Bun.sleep(6_000).then(() => 0)]), 1012);
  const revoked = viewerSocket(unused.ticket);
  const upgraded = await new Promise<boolean>((resolve, reject) => {
    const timer = setTimeout(() => {
      revoked.close();
      reject(new Error("Revoked viewer upgrade did not finish"));
    }, 6_000);
    revoked.addEventListener("open", () => { clearTimeout(timer); revoked.close(); resolve(true); }, { once: true });
    revoked.addEventListener("error", () => { clearTimeout(timer); resolve(false); }, { once: true });
  });
  assert.equal(upgraded, false);
  await assertNoGuestSpaces(guest.sessionId);
  console.log(`PASS product WSS viewer (${jpegBytes} JPEG bytes), live logout, revoked worker and unused viewer ticket`);
} else {
  throw new Error("Unrecognized product HTTPS client mode");
}

async function authorizationResult(start: LoginStart, user: User) {
  const cookies = new Map<string, string>();
  let url = new URL(start.authorizationUrl);
  let form: URLSearchParams | undefined;
  let submitted = false;
  for (let i = 0; i < 8; i++) {
    if (url.origin === redirect.origin && url.pathname === redirect.pathname) {
      const code = url.searchParams.get("code");
      const state = url.searchParams.get("state");
      assert.ok(code && state, "Dex did not return the expected callback");
      return {
        flowId: start.flowId, redirectUri, code, state,
        ...(url.searchParams.has("iss") ? { authorizationResponseIssuer: url.searchParams.get("iss")! } : {})
      };
    }
    assert.ok(url.origin === issuer.origin && url.pathname.startsWith(issuer.pathname + "/"),
      "Dex fixture redirect is outside its issuer");
    const response = await fetch(url, {
      method: form ? "POST" : "GET", body: form, redirect: "manual", tls,
      signal: AbortSignal.timeout(8_000),
      headers: { cookie: [...cookies].map(([key, value]) => key + "=" + value).join("; ") }
    });
    for (const cookie of response.headers.getSetCookie()) {
      const pair = cookie.split(";", 1)[0]!;
      const equals = pair.indexOf("=");
      cookies.set(pair.slice(0, equals), pair.slice(equals + 1));
    }
    const location = response.headers.get("location");
    if (response.status >= 300 && response.status < 400 && location) {
      await response.body?.cancel();
      url = new URL(location, url);
      form = undefined;
      continue;
    }
    const html = await response.text();
    const action = /<form\b[^>]*\baction="([^"]+)"/i.exec(html)?.[1];
    assert.ok(response.ok && action && !submitted, "Dex did not present its configured fixture login form");
    submitted = true;
    url = new URL(action.replaceAll("&amp;", "&"), url);
    form = new URLSearchParams({ login: user.email, password: user.password });
  }
  throw new Error("Dex fixture login did not finish");
}

async function login(user: User): Promise<ProductSession> {
  const flow = await request("/product/login/start", 201, { redirectUri }) as LoginStart;
  const callback = await authorizationResult(flow, user);
  const product = await request("/product/login/complete", 201, callback) as ProductSession;
  await request("/product/login/complete", 400, callback);
  return product;
}

async function verifyTaskCli(
  session: ProductSession,
  space: { id: string; lease: { epoch: number; runtimeGeneration: number } },
  command: (method: string, params?: unknown) => unknown,
  systemStore = false
): Promise<void> {
  const fixtureUrl = "data:text/html," + encodeURIComponent(`<title>Fixture</title>
<input id="message"><button id="apply" onclick="document.title =
  document.querySelector('#message').value">Apply</button>`);
  const human = await request("/product/commands", 200, command("pages.create", { url: "about:blank" }), session.sessionId);
  assert.equal(human.status, "applied");
  const taskReceipt = await request("/product/commands", 200, command("task.create"), session.sessionId);
  assert.equal(taskReceipt.status, "applied");
  const taskId = taskReceipt.result.task.id as string;
  const scriptPath = join(tmpdir(), "cloud-chromium-task-cli-" + crypto.randomUUID() + ".ts");
  const sessionPath = join(tmpdir(), "cloud-chromium-product-session-" + crypto.randomUUID() + ".json");
  if (!systemStore) await writeFile(sessionPath, JSON.stringify({ controlOrigin: worker.origin, session }), { mode: 0o600 });
  await writeFile(scriptPath, await readFile(new URL("../../tests/fixtures/a4-task.ts", import.meta.url)));
  try {
    const child = Bun.spawn([
      "bun", join(import.meta.dir, "../../apps/cli/src/entry.ts"), "run", "--space", space.id, "--task", taskId,
      "--epoch", String(space.lease.epoch), "--runtime-generation", String(space.lease.runtimeGeneration), scriptPath
    ], {
      stdout: "pipe", stderr: "pipe",
      env: {
        PATH: process.env.PATH,
        HOME: process.env.HOME,
        DBUS_SESSION_BUS_ADDRESS: process.env.DBUS_SESSION_BUS_ADDRESS,
        XDG_RUNTIME_DIR: process.env.XDG_RUNTIME_DIR,
        NODE_EXTRA_CA_CERTS: process.env.NODE_EXTRA_CA_CERTS,
        CLOUD_CHROME_COMMAND_URL: new URL("/product/commands", worker).href,
        CLOUD_CHROME_PRODUCT_SESSION_PATH: systemStore ? undefined : sessionPath,
        CLOUD_CHROME_PRODUCT_SESSION_STORE: systemStore ? "system" : undefined,
        FIXTURE_PAGE_URL: fixtureUrl
      }
    });
    const timeout = setTimeout(() => child.kill(), 30_000);
    let stdout: string;
    let stderr: string;
    let code: number;
    try {
      [code, stdout, stderr] = await Promise.all([
        child.exited, new Response(child.stdout).text(), new Response(child.stderr).text()
      ]);
    } finally {
      clearTimeout(timeout);
    }
    if (code !== 0) {
      let failureType = "unknown";
      for (const output of [stderr!, stdout!]) {
        try {
          const parsed = JSON.parse(output.trim()) as { error?: { code?: string; name?: string } };
          failureType = parsed.error?.code ?? parsed.error?.name ?? failureType;
        } catch { /* Continue with the next sanitized output source. */ }
      }
      assert.fail("Worker CLI Task script failed: " + failureType);
    }
    const result = JSON.parse(stdout!).value as {
      kept: string; pruned: string; finished: {
        closedPageIds: string[]; retainedTaskPageIds: string[]; task: { id: string; state: string };
      };
    };
    assert.deepEqual(result.finished.closedPageIds, [result.pruned]);
    assert.deepEqual(result.finished.retainedTaskPageIds, [result.kept]);
    assert.deepEqual(result.finished.task, { ...result.finished.task, id: taskId, state: "finished" });
    const pages = await request("/product/commands", 200, command("pages.list"), session.sessionId);
    assert.equal(pages.status, "applied");
    const summaries = pages.result.pages as { pageId: string; title: string }[];
    assert.ok(summaries.some((page) => page.pageId === fixturePageId), "worker lost its original page");
    assert.ok(summaries.some((page) => page.pageId === human.result.page.pageId), "worker lost its human page");
    assert.ok(summaries.some((page) => page.pageId === result.kept && page.title === "shared-action"),
      "worker did not retain the Task tab or its action result");
    assert.ok(!summaries.some((page) => page.pageId === result.pruned), "worker retained an unkept Task tab");
    console.log("PASS same SDK/CLI Task script over product HTTPS; preserved human pages and kept Task tab");
  } finally {
    await Bun.file(scriptPath).delete().catch(() => undefined);
    await Bun.file(sessionPath).delete().catch(() => undefined);
  }
}

interface WorkerSpace {
  spaceId: string;
  lease: { epoch: number; runtimeGeneration: number };
}

async function verifyWorkerSpaces(owner: string, guest: ProductSession,
  initial: { id: string; lease: WorkerSpace["lease"] }, site: URL): Promise<void> {
  const first: WorkerSpace = { spaceId: initial.id, lease: initial.lease };
  const runtime = (spaceId: string, action: "open" | "stop"): Promise<WorkerSpace & { location: string }> =>
    request("/product/runtime", 200, { spaceId, action }, owner);
  const created: WorkerSpace & { location: string } = await request("/product/spaces/create", 201, {}, owner);
  assert.equal(created.location, "cloud", "Product-created hosted Spaces must be advertised as cloud");
  assert.notEqual(created.spaceId, first.spaceId);
  let second = await runtime(created.spaceId, "open");
  const envelope = (space: WorkerSpace, method: string, params = {}, pageId?: string) => ({
    protocolVersion: "v1", spaceId: space.spaceId, expectedEpoch: space.lease.epoch,
    expectedRuntimeGeneration: space.lease.runtimeGeneration, requestId: crypto.randomUUID(),
    deadlineMs: Date.now() + 30_000, method, params, pageId,
  });
  const call = async (space: WorkerSpace, method: string, params = {}, pageId?: string) => {
    const receipt = await request("/product/commands", 200, envelope(space, method, params, pageId), owner);
    assert.equal(receipt.status, "applied", method + " failed: " + receipt.errorCode);
    return receipt.result;
  };
  const tab = async (space: WorkerSpace): Promise<string> => (await call(space, "pages.create")).page.pageId;
  const visit = async (space: WorkerSpace, pageId: string, path: string, account: string) => {
    await call(space, "page.goto", { url: new URL(path, site).href }, pageId);
    const { pages } = await call(space, "pages.list");
    assert.equal(pages.find((page: { pageId: string }) => page.pageId === pageId)?.title, "Fixture account " + account);
  };
  try {
    const one = await tab(first);
    const two = await tab(second);
    await visit(first, one, "/account/c", "c");
    await visit(second, two, "/account", "none");
    await visit(second, two, "/account/d", "d");
    await visit(first, one, "/account", "c");
    await request("/product/runtime", 403, { spaceId: second.spaceId, action: "stop" }, guest.sessionId);
    const member = { spaceId: second.spaceId, subjectId: guest.subjectId };
    await request("/product/membership", 200, { ...member, operation: "grant-agent" }, owner);
    try {
      const delegate = await request("/product/control", 200, {
        ...member, operation: "delegate", expectedEpoch: second.lease.epoch,
        expectedRuntimeGeneration: second.lease.runtimeGeneration
      }, owner);
      const agentScope = { spaceId: second.spaceId, lease: delegate };
      const list = envelope(agentScope, "pages.list");
      const [agentList] = await Promise.all([
        request("/product/commands", 200, list, guest.sessionId),
        visit(first, one, "/account", "c")
      ]);
      assert.equal(agentList.status, "applied");
      const view = await request("/viewer/session", 201, envelope(agentScope, "page.stream", {}, two), guest.sessionId);
      const activeViewer = openViewer(view.ticket);
      try {
        await activeViewer.firstFrame;
        const lease = await request("/product/control", 200, {
          spaceId: second.spaceId, operation: "takeover", expectedEpoch: delegate.epoch,
          expectedRuntimeGeneration: second.lease.runtimeGeneration
        }, owner);
        assert.equal(lease.epoch, delegate.epoch + 1);
        const obsolete = await request("/product/commands", 200,
          envelope(second, "page.goto", { url: new URL("/account/c", site).href }, two), owner);
        assert.equal(obsolete.errorCode, "LEASE_STALE");
        second = { ...second, lease };
        assert.equal(await Promise.race([activeViewer.closed, Bun.sleep(6_000).then(() => 0)]), 1012);
        const denied = await request("/product/commands", 200,
          envelope(agentScope, "page.goto", { url: new URL("/account/c", site).href }, two), guest.sessionId);
        assert.equal(denied.status, "failed");
        assert.equal(denied.errorCode, "NOT_AUTHORIZED");
        // Navigating back to the cookie probe would show c if the stale mutation had run.
        await visit(second, two, "/account", "d");
        await visit(first, one, "/account", "c");
      } finally {
        activeViewer.socket.close();
      }
      const delegatedAgain = await request("/product/control", 200, {
        ...member, operation: "delegate", expectedEpoch: second.lease.epoch,
        expectedRuntimeGeneration: second.lease.runtimeGeneration
      }, owner);
      const agentAgain = { spaceId: second.spaceId, lease: delegatedAgain };
      const beforeIssue = performance.now();
      const workerToken = await request("/product/worker-tokens", 201, {
        spaceId: second.spaceId, runtimeGeneration: second.lease.runtimeGeneration, operation: "pages.list"
      }, guest.sessionId);
      assert.equal((await request("/product/worker-command", 200,
        envelope(agentAgain, "pages.list"), workerToken.token)).status, "applied");
      const grant = await request("/viewer/session", 201, envelope(agentAgain, "page.stream", {}, two), guest.sessionId);
      const observer = openViewer(grant.ticket);
      try {
        await observer.firstFrame;
        await request("/product/membership", 200, { ...member, operation: "revoke" }, owner);
        assert.equal(await Promise.race([observer.closed, Bun.sleep(6_000).then(() => 0)]), 1012);
        await assertNoGuestSpaces(guest.sessionId);
        await request("/product/membership", 200, { ...member, operation: "grant-agent" }, owner);
        await request("/product/worker-command", 403, envelope(agentAgain, "pages.list"), workerToken.token);
        assert.ok(performance.now() - beforeIssue < workerToken.claims.expiresAtMs - workerToken.claims.issuedAtMs);
        const reclaim = await request("/product/control", 200, {
          spaceId: second.spaceId, operation: "takeover", expectedEpoch: delegatedAgain.epoch,
          expectedRuntimeGeneration: second.lease.runtimeGeneration
        }, owner);
        second = { ...second, lease: reclaim };
        console.log("PASS membership removal closed the active stream and readmission did not restore the unexpired worker token");
      } finally {
        observer.socket.close();
      }
    } finally {
      await request("/product/membership", 200, { ...member, operation: "revoke" }, owner);
    }
    console.log("PASS owner takeover closed the agent viewer and fenced stale navigation while the other worker Space kept its account");
    const token = await request("/product/worker-tokens", 201, {
      spaceId: second.spaceId, runtimeGeneration: second.lease.runtimeGeneration, operation: "pages.list"
    }, owner);
    assert.equal((await request("/product/worker-command", 200,
      envelope(second, "pages.list"), token.token)).status, "applied");
    await runtime(second.spaceId, "stop");
    const reopened = await runtime(second.spaceId, "open");
    assert.equal(reopened.location, "cloud");
    assert.ok(reopened.lease.runtimeGeneration > second.lease.runtimeGeneration);
    const stale = await request("/product/worker-command", 409, envelope(reopened, "pages.list"), token.token);
    assert.equal(stale.errorCode, "RUNTIME_REPLACED");
    await visit(reopened, await tab(reopened), "/account", "d");
    await visit(first, one, "/account", "c");
    console.log("PASS two Linux worker Spaces isolated same-origin accounts; runtime replacement preserved cookies and rejected the old worker token");
  } finally {
    await runtime(second.spaceId, "stop");
  }
}

async function assertNoGuestSpaces(sessionId: string): Promise<void> {
  const spaces = await request("/product/spaces", 200, undefined, sessionId);
  assert.ok(Array.isArray(spaces) && spaces.length === 0, "Guest can see unexpected product Spaces");
}

async function ready(): Promise<void> {
  const until = Date.now() + 30_000;
  while (Date.now() < until) {
    const available = await fetch(new URL("/healthz", worker), {
      tls, signal: AbortSignal.timeout(1_000)
    }).then((response) => response.ok, () => false);
    if (available) return;
    await Bun.sleep(100);
  }
  throw new Error("Product HTTPS gateway did not become ready");
}

async function request(path: string, status: number, body?: unknown, bearer?: string): Promise<any> {
  const response = await fetch(new URL(path, worker), {
    method: body === undefined ? "GET" : "POST",
    headers: {
      ...(body === undefined ? {} : { "content-type": "application/json" }),
      ...(bearer === undefined ? {} : { authorization: "Bearer " + bearer })
    },
    body: body === undefined ? undefined : JSON.stringify(body),
    tls, signal: AbortSignal.timeout(path === "/product/runtime" ? 90_000 : 30_000)
  }).catch((error: unknown) => {
    throw new Error(path + " request failed: " + (error instanceof Error ? error.name : "transport error"));
  });
  assert.equal(response.status, status, path + " returned an unexpected status");
  return response.json();
}

function viewerSocket(ticket: string) {
  const url = new URL("/viewer/ws", worker);
  url.protocol = "wss:";
  // Both CLI and viewer trust the fixture CA through NODE_EXTRA_CA_CERTS.
  return new WebSocket(url.href, "cloud-chrome.viewer." + ticket);
}

function openViewer(ticket: string) {
  const socket = viewerSocket(ticket);
  socket.binaryType = "arraybuffer";
  const closed = new Promise<number>((resolve) => {
    socket.addEventListener("close", (event) => resolve(event.code), { once: true });
  });
  const firstFrame = new Promise<number>((resolve, reject) => {
    let ready = false;
    const timeout = setTimeout(() => {
      socket.close();
      reject(new Error("Product viewer did not receive a frame"));
    }, 8_000);
    socket.addEventListener("message", (event) => {
      if (typeof event.data === "string") {
        const surface = JSON.parse(event.data);
        ready ||= surface.type === "surface_ready" && surface.descriptor.codec === "jpeg";
        return;
      }
      if (ready && event.data instanceof ArrayBuffer) {
        const bytes = new Uint8Array(event.data);
        if (bytes[0] === 0xff && bytes[1] === 0xd8) {
          clearTimeout(timeout);
          resolve(bytes.length);
        }
      }
    });
    socket.addEventListener("error", () => {
      clearTimeout(timeout);
      reject(new Error("Product viewer TLS connection failed"));
    }, { once: true });
  });
  return { socket, closed, firstFrame };
}
