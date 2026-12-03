import assert from "node:assert/strict";
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import { createStandaloneControlPlaneAsync } from "../../services/control-plane/src/standalone-server";
import { readProductCredential } from "../../apps/cli/src/product-session";
import { signInThroughFixture } from "../fixtures/cli-sign-in";
import type { FixtureLogin } from "../fixtures/dex-login";

const sourcePlatform = process.platform === "darwin" ? "macOS" : process.platform;
const chrome = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
const issuer = process.env.CLOUD_CHROME_TEST_DEX_ISSUER;
const credentialsPath = process.env.CLOUD_CHROME_TEST_DEX_CREDENTIALS;
const workerOrigin = process.env.CLOUD_CHROME_TEST_PRODUCT_ORIGIN;
const fixtureUrl = process.env.CLOUD_CHROME_TEST_REMOTE_URL;
const destinationId = process.env.CLOUD_CHROME_TEST_SPACE_ID;
assert(chrome && issuer && credentialsPath && workerOrigin && fixtureUrl && destinationId,
  "Hosted move smoke requires the pinned worker, Dex owner fixture, and SSH-forwarded site");
const worker = new URL(workerOrigin);
assert.equal(worker.protocol, "https:");
const owner = (await Bun.file(credentialsPath).json() as FixtureLogin[])[0];
assert(owner, "Fixture owner credential is missing");
const root = await mkdtemp(join(tmpdir(), "cloud-chrome-local-source-move-"));
const productSessionFile = join(root, "worker-session.json");
let local: Awaited<ReturnType<typeof createStandaloneControlPlaneAsync>> | undefined;
let destinationSession: string | undefined;
const cli = fileURLToPath(new URL("../../apps/cli/src/entry.ts", import.meta.url));

async function request(path: string, token: string, body?: unknown): Promise<Response> {
  return fetch(new URL(path, worker), {
    method: body === undefined ? "GET" : "POST",
    redirect: "error",
    headers: {
      authorization: "Bearer " + token,
      ...(body === undefined ? {} : { "content-type": "application/json" })
    },
    body: body === undefined ? undefined : JSON.stringify(body),
    signal: AbortSignal.timeout(30_000)
  });
}

try {
  // Obtain the fixture owner session specifically for the destination product
  // API; the source CLI uses its own loopback operator credential.
  await signInThroughFixture(new URL("/product/commands", worker), productSessionFile,
    owner, new URL(issuer), process.env.NODE_EXTRA_CA_CERTS!);
  const productSession = await readProductCredential(worker, { kind: "file", path: productSessionFile });
  destinationSession = productSession;
  // A restored worker can list its persisted Spaces before the browser process is open.
  const opened = await request("/product/runtime", productSession, { spaceId: destinationId, action: "open" });
  assert.equal(opened.status, 200, "Fixture owner could not open the configured destination");
  const spacesResponse = await request("/product/spaces", productSession);
  assert.equal(spacesResponse.status, 200, "Fixture owner could not read destination Spaces");
  const spaces = await spacesResponse.json() as Array<{
    id: string; lease: { epoch: number; runtimeGeneration: number };
  }>;
  const destination = spaces.find((space) => space.id === destinationId);
  assert.ok(destination, "Fixture owner could not see the configured destination Space");
  assert(Number.isSafeInteger(destination.lease.epoch) && Number.isSafeInteger(destination.lease.runtimeGeneration),
    "Destination product API did not return current lease scope");

  local = await createStandaloneControlPlaneAsync({
    authToken: crypto.randomUUID(), runtime: "chromium", hostname: "127.0.0.1", port: 0,
    chromeBinary: chrome, userDataDir: join(root, "source-profile"), noSandbox: false,
    headless: false, principalId: "fixture-local-source-owner", teamId: "fixture-local-source-team",
    spaceId: "fixture-local-source-space", fixtureUrl: new URL("/", fixtureUrl).href,
    remoteDestination: {
      endpoint: new URL("/product/commands", worker).href,
      bearerToken: productSession,
      spaceId: destination.id,
      leaseEpoch: destination.lease.epoch,
      runtimeGeneration: destination.lease.runtimeGeneration
    }
  });
  const localCommand = async (method: string, params: unknown = {}, pageId?: string) => {
    const response = await fetch(local!.commandUrl, {
      method: "POST", redirect: "error",
      headers: { authorization: "Bearer " + local!.authToken, "content-type": "application/json" },
      body: JSON.stringify({ protocolVersion: "v1", requestId: crypto.randomUUID(),
        spaceId: local!.spaceId, ...(pageId === undefined ? {} : { pageId }), method, params,
        expectedEpoch: local!.epoch, expectedRuntimeGeneration: local!.runtimeGeneration,
        deadlineMs: Date.now() + 30_000 })
    });
    const receipt = await response.json() as { status: string; result?: any; errorCode?: string };
    assert.equal(receipt.status, "applied", `${method} failed: ${receipt.errorCode ?? response.status}`);
    return receipt.result;
  };
  const sourceUrl = new URL("/account/c", fixtureUrl).href;
  await localCommand("page.goto", { url: sourceUrl }, local.pageId);
  await localCommand("page.goto", { url: new URL("/account", fixtureUrl).href }, local.pageId);
  const createdSpare = await localCommand("pages.create", { url: new URL("/second", fixtureUrl).href });
  let sourcePages = (await localCommand("pages.list")).pages as Array<{
    pageId: string; url: string; title: string; active: boolean; lifecycleState: string; transferGeneration: number;
  }>;
  const sourceTab = sourcePages.find((page) => page.pageId === local!.pageId && page.lifecycleState === "open");
  assert(sourceTab, "The original local source tab is no longer open");
  assert.match(sourceTab.title, /account c/i, "The local profile did not retain the distinct C account");
  const spareTab = sourcePages.find((page) => page.pageId === createdSpare.page.pageId && page.active && page.lifecycleState === "open");
  assert(spareTab, "Expected a spare human tab to keep the source browser window open");
  await localCommand("page.activate", {}, sourceTab.pageId);
  sourcePages = (await localCommand("pages.list")).pages;
  assert(sourcePages.some((page) => page.pageId === sourceTab.pageId && page.active),
    "Could not reselect the intended source tab before CLI dispatch");

  // Seed the destination profile with account D and verify it through its
  // owner session before moving the source URL into that separate profile.
  const destinationPages = async () => {
    const response = await request("/product/commands", productSession, {
      protocolVersion: "v1", requestId: crypto.randomUUID(), spaceId: destination.id,
      method: "pages.list", params: {}, expectedEpoch: destination.lease.epoch,
      expectedRuntimeGeneration: destination.lease.runtimeGeneration, deadlineMs: Date.now() + 20_000
    });
    const receipt = await response.json() as { status: string; errorCode?: string; result: {
      pages: Array<{ pageId: string; url: string; title: string; active: boolean }>;
    } };
    assert.equal(receipt.status, "applied", "Destination page observation failed: " + receipt.errorCode);
    return receipt.result.pages;
  };
  const remoteTab = (await destinationPages()).find((page) => page.active);
  assert(remoteTab, "Remote destination has no selected tab");
  for (const suffix of ["/account/d", "/account"]) {
    const response = await request("/product/commands", productSession, {
      protocolVersion: "v1", requestId: crypto.randomUUID(), spaceId: destination.id,
      pageId: remoteTab.pageId, method: "page.goto", params: { url: new URL(suffix, fixtureUrl).href },
      expectedEpoch: destination.lease.epoch, expectedRuntimeGeneration: destination.lease.runtimeGeneration,
      deadlineMs: Date.now() + 20_000
    });
    assert.equal((await response.json() as { status: string }).status, "applied");
  }
  const verifyRemoteAccount = async () => {
    const retained = (await destinationPages()).find((page) => page.pageId === remoteTab.pageId);
    assert(retained);
    assert.match(retained.title, /account d/i, "Destination profile lost its independent D account");
  };
  await verifyRemoteAccount();

  const transferId = "hosted-move-" + crypto.randomUUID();
  const runMove = async (destinationEpoch: number, id: string, cancel = false) => {
    const child = Bun.spawn([
      process.execPath, "--no-env-file", cli, "move",
      "--source-space", local!.spaceId, "--source-epoch", String(local!.epoch),
      "--source-runtime-generation", String(local!.runtimeGeneration),
      "--destination-space", destination.id, "--destination-epoch", String(destinationEpoch),
      "--destination-runtime-generation", String(destination.lease.runtimeGeneration),
      "--transfer-id", id, ...(cancel ? ["--cancel"] : [])
    ], { env: { ...process.env, CLOUD_CHROME_COMMAND_URL: local!.commandUrl.href,
      CLOUD_CHROME_AUTH_TOKEN: local!.authToken, CLOUD_CHROME_PRODUCT_SESSION_PATH: undefined,
      CLOUD_CHROME_PRODUCT_SESSION_STORE: undefined }, stdout: "pipe", stderr: "pipe" });
    const [exitCode, stdout, stderr] = await Promise.all([
      child.exited, new Response(child.stdout).text(), new Response(child.stderr).text()
    ]);
    return { exitCode, stdout, stderr };
  };

  assert.ok(destination.lease.epoch >= 1, "Destination has no previous epoch");
  const stale = await runMove(destination.lease.epoch - 1, transferId + "-stale");
  assert.equal(stale.exitCode, 2, "A stale destination epoch unexpectedly moved the source");
  sourcePages = (await localCommand("pages.list")).pages;
  assert(sourcePages.some((page) => page.pageId === sourceTab.pageId),
    "The source tab was closed after destination authority rejection");

  const moved = await runMove(destination.lease.epoch, transferId);
  assert.equal(moved.exitCode, 0, `CLI move failed: ${moved.stderr}`);
  const output = JSON.parse(moved.stdout) as {
    result: { phase: string; destinationTabId?: string; result?: { outcome?: string } };
  };
  assert.equal(output.result.phase, "completed", "Hosted move did not reach native atomic completion");
  assert(output.result.destinationTabId, "Completed transfer omitted its remote tab identity");
  sourcePages = (await localCommand("pages.list")).pages;
  assert(!sourcePages.some((page) => page.pageId === sourceTab.pageId),
    "Completed move left its selected source tab open");
  assert(sourcePages.some((page) => page.pageId === spareTab.pageId),
    "Completed move closed the unrelated source tab");
  await verifyRemoteAccount();
  const movedPages = await destinationPages();
  assert(movedPages.some((page) => page.pageId === output.result.destinationTabId &&
    page.url === new URL("/account", fixtureUrl).href && /account d/i.test(page.title)),
  "Destination did not open the URL in its independent D account");
  const retried = await runMove(destination.lease.epoch, transferId);
  assert.equal(retried.exitCode, 0, "Retry after source close did not return the completed receipt");
  const retryOutput = JSON.parse(retried.stdout) as {
    result: { transferId: string; phase: string; destinationTabId?: string };
  };
  assert.equal(retryOutput.result.transferId, transferId);
  assert.equal(retryOutput.result.phase, "completed");
  assert.equal(retryOutput.result.destinationTabId, output.result.destinationTabId,
    "Retry after source close changed the destination tab identity");
  sourcePages = (await localCommand("pages.list")).pages;
  assert(sourcePages.some((page) => page.pageId === spareTab.pageId && page.active),
    "Idempotent retry acted on the different active source tab");
  assert.deepEqual((await destinationPages()).map(page => page.pageId).sort(),
    movedPages.map(page => page.pageId).sort(), "Successful retry changed the destination tabs");

  // Give the protected source a separate tab and transfer receipt.
  const guardedCreate = await localCommand("pages.create", { url: new URL("/account/c", fixtureUrl).href });
  const guardedTabId = guardedCreate.page.pageId as string;
  const guardedTransferId = crypto.randomUUID();
  const guardedUrl = new URL("/account?move=" + encodeURIComponent(guardedTransferId), fixtureUrl).href;
  await localCommand("page.goto", { url: guardedUrl }, guardedTabId);
  await localCommand("page.evaluate", {
    expression: `const draft = document.createElement("textarea");
      draft.id = "move-draft";
      document.body.appendChild(draft);
      window.onbeforeunload = event => { event.preventDefault(); event.returnValue = "unsaved synthetic draft"; return event.returnValue; };`
  }, guardedTabId);
  const draftValue = "draft-retained-2026";
  await localCommand("page.fill", {
    selector: { kind: "css", value: "#move-draft" }, value: draftValue
  }, guardedTabId);
  await localCommand("page.activate", {}, guardedTabId);
  sourcePages = (await localCommand("pages.list")).pages;
  const guardedSource = sourcePages.find((page) => page.pageId === guardedTabId);
  assert(guardedSource?.active, "Could not activate the separate beforeunload source tab");
  assert.equal(guardedSource.url, guardedUrl);
  const verifyLiveDraft = () => localCommand("page.evaluate", {
    expression: `(async () => {
      if (document.querySelector("#move-draft")?.value !== ${JSON.stringify(draftValue)})
        throw new Error("Source draft changed");
      const response = await fetch("/account", {cache: "no-store"});
      const account = new DOMParser().parseFromString(await response.text(), "text/html").title;
      if (!response.ok || account !== "Fixture account c")
        throw new Error("Source account changed");
    })()`
  }, guardedTabId);
  await verifyLiveDraft();

  const guarded = await runMove(destination.lease.epoch, guardedTransferId);
  assert.equal(guarded.exitCode, 1, "Beforeunload-protected move did not return partial status");
  const guardedOutput = JSON.parse(guarded.stdout) as {
    status: string;
    result: { transferId: string; phase: string; destinationTabId?: string; result?: {
      outcome?: string; destinationReady?: boolean; sourceClosed?: boolean; sourceRetained?: boolean;
      sourceState?: string; partial?: boolean;
    } };
  };
  assert.equal(guardedOutput.status, "failed");
  assert.equal(guardedOutput.result.transferId, guardedTransferId);
  assert.equal(guardedOutput.result.phase, "failed");
  assert.equal(guardedOutput.result.result?.outcome, "partial");
  assert.equal(guardedOutput.result.result?.destinationReady, true);
  assert.equal(guardedOutput.result.result?.sourceClosed, false);
  assert.equal(guardedOutput.result.result?.sourceRetained, true);
  assert.equal(guardedOutput.result.result?.sourceState, "open");
  assert.equal(guardedOutput.result.result?.partial, true);
  assert(guardedOutput.result.destinationTabId, "Partial transfer omitted its remote tab identity");
  sourcePages = (await localCommand("pages.list")).pages;
  const retainedGuarded = sourcePages.find((page) => page.pageId === guardedTabId);
  assert(retainedGuarded, "Beforeunload refusal closed the guarded source tab");
  assert.equal(retainedGuarded.url, guardedUrl);
  await verifyLiveDraft();
  await verifyRemoteAccount();
  const guardedCopies = (await destinationPages()).filter(page => page.url === guardedUrl);
  assert.equal(guardedCopies.length, 1, "Guarded move did not create exactly one destination copy");
  assert.equal(guardedCopies[0]?.pageId, guardedOutput.result.destinationTabId);
  assert.match(guardedCopies[0]?.title ?? "", /account d/i,
    "Guarded move did not use the destination profile's D account");

  const guardedRetry = await runMove(destination.lease.epoch, guardedTransferId);
  assert.equal(guardedRetry.exitCode, 1, "Guarded retry changed the partial terminal status");
  const guardedRetryOutput = JSON.parse(guardedRetry.stdout) as typeof guardedOutput;
  assert.equal(guardedRetryOutput.result.transferId, guardedTransferId);
  assert.equal(guardedRetryOutput.result.phase, "failed");
  assert.equal(guardedRetryOutput.result.result?.outcome, "partial");
  assert.equal(guardedRetryOutput.result.destinationTabId, guardedOutput.result.destinationTabId,
    "Guarded retry changed the destination tab identity");
  sourcePages = (await localCommand("pages.list")).pages;
  assert(sourcePages.some((page) => page.pageId === guardedTabId),
    "Guarded retry changed or closed the source tab");
  await verifyLiveDraft();
  const copiesAfterRetry = (await destinationPages()).filter(page => page.url === guardedUrl);
  assert.deepEqual(copiesAfterRetry.map(page => page.pageId), [guardedOutput.result.destinationTabId],
    "Guarded retry changed the destination copy");
  await localCommand("page.activate", {}, spareTab.pageId);
  const cancelId = crypto.randomUUID();
  const gate = new URL("/move-cancel/" + cancelId + "/", fixtureUrl);
  const cancelUrl = new URL("page", gate).href;
  await localCommand("page.goto", { url: cancelUrl }, spareTab.pageId);
  const pending = runMove(destination.lease.epoch, cancelId);
  let acknowledged: { transferId: string; phase: string; result: { sourceRetained: boolean; sourceClosed: boolean } };
  try {
    const until = Date.now() + 15_000;
    while (true) {
      const status = await fetch(new URL("status", gate), { signal: AbortSignal.timeout(3_000) });
      assert.equal(status.status, 200);
      if ((await status.json() as { waiting: boolean }).waiting) break;
      assert(Date.now() < until, "Linux destination never reached the held navigation");
      await Bun.sleep(100);
    }
    const cancelled = await runMove(destination.lease.epoch, cancelId, true);
    assert.equal(cancelled.exitCode, 0, "CLI cancellation across the private worker connection failed");
    acknowledged = JSON.parse(cancelled.stdout).result;
    assert.equal(acknowledged.transferId, cancelId);
    assert.equal(acknowledged.phase, "cancelled");
    assert.equal(acknowledged.result.sourceRetained, true);
    assert.equal(acknowledged.result.sourceClosed, false);
  } finally {
    try {
      const released = await fetch(new URL("release", gate), { method: "POST", signal: AbortSignal.timeout(3_000) });
      assert.equal(released.status, 204);
    } finally {
      await pending;
    }
  }
  const interrupted = await pending;
  assert.equal(interrupted.exitCode, 0);
  assert.deepEqual(JSON.parse(interrupted.stdout).result, acknowledged);
  const replay = await runMove(destination.lease.epoch, cancelId);
  assert.equal(replay.exitCode, 0);
  assert.deepEqual(JSON.parse(replay.stdout).result, acknowledged);
  sourcePages = (await localCommand("pages.list")).pages;
  assert(sourcePages.some((page) => page.pageId === spareTab.pageId && page.url === cancelUrl &&
    /account c/i.test(page.title)), "Cancelling the in-flight transfer lost the source tab or account");
  console.log(`PASS cancellation during Linux destination navigation retained the ${sourcePlatform} source and replayed the same receipt`);
  console.log(`PASS ordinary ${sourcePlatform} source move completed and replayed idempotently`);
  console.log(`PASS separate beforeunload-protected source returned partial, preserved actual draft/account, created one D destination copy, and replayed idempotently`);
} finally {
  try {
    if (destinationSession !== undefined) {
      const loggedOut = await request("/product/logout", destinationSession, {});
      assert.equal(loggedOut.status, 200, "Could not revoke the fixture destination session");
    }
  } finally {
    await local?.stop();
    await rm(root, { recursive: true, force: true });
  }
}
