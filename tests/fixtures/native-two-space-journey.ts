import assert from "node:assert/strict";
import { access, readFile, realpath } from "node:fs/promises";
import { createHash } from "node:crypto";
import { join, resolve } from "node:path";
import {
  CloudChromeClient, createCommand, HttpCommandTransport, SpaceHandle,
} from "../../packages/sdk/src";
import type { FixtureLogin } from "./dex-login";
import type { NativeCommandGateControl } from "./native-command-gate";
import type { SpaceWindowInput } from "./space-window-input";

export interface NativePairWindow {
  cdp: CdpConnection;
  localTabCdp?: CdpConnection;
  productSpaceId: string;
  localSpaceId: string;
  runtimeGeneration: number;
  epoch: number;
}

export interface NativePairPageTarget {
  id: string;
  type: string;
  url: string;
  webSocketDebuggerUrl: string;
}

/** Assert secret rotation without printing either secret on a failing check. */
export function assertSecretRotated(
  current: string,
  previous: string,
  failureMessage: string,
): void {
  assert(current !== previous, failureMessage);
}

/** Assert a product command fails without serializing its request or error body. */
async function expectHttpCommandDenied(
  command: () => Promise<unknown>,
  status: number,
  errorCode: string,
  label: string,
): Promise<void> {
  let observedError: unknown;
  try {
    await command();
  } catch (error) {
    observedError = error;
  }
  assert(observedError !== undefined, label + " unexpectedly succeeded");
  const response = observedError as { status?: unknown; body?: unknown };
  assert(response.status === status, label + " returned an unexpected HTTP status");
  const body = response.body as { errorCode?: unknown } | undefined;
  assert(body?.errorCode === errorCode, label + " returned an unexpected error code");
}

/** Creates a local Space only by clicking Chromium's native sidebar button. */
export async function createLocalSpaceFromSidebar(input: {
  browserUserDataDir: string;
  cdp: CdpConnection;
  pages(): Promise<NativePairPageTarget[]>;
  windowIdForTarget(targetId: string): Promise<number>;
  device: SpaceWindowInput;
}): Promise<{ id: string; page: NativePairPageTarget }> {
  await input.cdp.call("Page.bringToFront");
  const before = await readLocalSpaces(input.browserUserDataDir);
  const originalPages = (await input.pages()).filter(page => page.type === "page");
  const targetsBefore = new Set(originalPages.map(page => page.id));
  const windowsBefore = new Set(await Promise.all(
    originalPages.map(page => input.windowIdForTarget(page.id))
  ));
  // A new native window appears before Chromium flushes its catalog to disk.
  const button = await waitFor(async () => input.device.buttonCenter("Create local Space"), "native Create local Space button");
  assert(button);
  input.device.click(button.x, button.y);
  const page = await waitFor(async () => {
    for (const candidate of await input.pages()) {
      if (candidate.type === "page" && !targetsBefore.has(candidate.id) &&
          !windowsBefore.has(await input.windowIdForTarget(candidate.id))) return candidate;
    }
  }, "new profile window after clicking Create local Space");
  assert(page);
  const id = await waitFor(async () => {
    const created = [...(await readLocalSpaces(input.browserUserDataDir)).keys()].filter(value => !before.has(value));
    assert(created.length <= 1, "Creating a local Space added multiple catalog entries");
    return created[0];
  }, "durable local Space catalog write", 10_000);
  assert(id);
  return { id, page };
}

async function readLocalSpaces(userDataDir: string): Promise<Map<string, string>> {
  const state = JSON.parse(await readFile(join(userDataDir, "Local State"), "utf8")) as {
    cloud_chrome?: { local_spaces?: Array<{ id?: unknown; name?: unknown }> };
  };
  return new Map((state.cloud_chrome?.local_spaces ?? []).flatMap(space =>
    typeof space.id === "string" && typeof space.name === "string" && space.name.trim()
      ? [[space.id, space.name] as const] : []));
}

/** Signs in through the real native viewer and Dex loopback flow. */
async function signInNativeViewer(input: {
  cdp: CdpConnection;
  connect(url: string): Promise<CdpConnection>;
  pages(): Promise<NativePairPageTarget[]>;
  issuer: URL;
  credential: FixtureLogin;
  label?: string;
}): Promise<void> {
  await input.cdp.call("Runtime.enable");
  await waitFor(async () => evaluate<boolean>(input.cdp,
    "document.readyState === 'complete' && !!document.querySelector('#sign-in')"), "native sign-in UI");
  await clickElement(input.cdp, "#sign-in");
  const authPage = await waitFor(async () => (await input.pages()).find(page =>
    page.type === "page" && page.url.startsWith(input.issuer.origin + "/dex/auth")), "Dex authorization tab");
  assert(authPage, "Dex authorization tab did not open from the native viewer");
  const auth = await input.connect(authPage.webSocketDebuggerUrl);
  try {
    await auth.call("Runtime.enable");
    await waitFor(async () => evaluate<boolean>(auth,
      "document.readyState === 'complete' && !!document.querySelector('input[type=password]')"), "Dex login form");
    await evaluate(auth, `(() => {
      const inputs = [...document.querySelectorAll('input')];
      const account = inputs.find(input => ['email','login','username'].includes(input.name.toLowerCase()) || input.type === 'email') ||
        inputs.find(input => input.type !== 'password' && input.type !== 'hidden');
      const password = inputs.find(input => input.type === 'password');
      if (!account || !password) throw new Error('Dex login form fields not found');
      account.value = ${JSON.stringify(input.credential.email)};
      password.value = ${JSON.stringify(input.credential.password)};
      account.dispatchEvent(new Event('input', {bubbles:true}));
      password.dispatchEvent(new Event('input', {bubbles:true}));
      document.querySelector('form')?.requestSubmit();
      return true;
    })()`);
  } finally {
    auth.socket.close();
  }
  await waitFor(async () => evaluate<boolean>(input.cdp,
    "document.querySelector('#account-status').textContent.startsWith('Signed in')"),
    `${input.label ?? "Native viewer"} product sign-in`, 25_000);
}

/** Signs in and pairs through the real native viewer UI and typed Mojo handler. */
export async function signInAndPairNativeProfile(input: {
  cdp: CdpConnection;
  connect(url: string): Promise<CdpConnection>;
  pages(): Promise<NativePairPageTarget[]>;
  issuer: URL;
  credential: FixtureLogin;
  productSpaceId: string;
  label?: string;
}): Promise<NativePairWindow> {
  await signInNativeViewer(input);
  await input.cdp.call("Page.bringToFront");
  await waitFor(async () => evaluate<boolean>(input.cdp,
    `Array.from(document.querySelector('#native-pair-space').options).some(option => option.value === ${JSON.stringify(input.productSpaceId)})`),
  "requested product Space in the signed-in native UI", 25_000);
  await evaluate(input.cdp, `(() => {
    const select = document.querySelector('#native-pair-space');
    select.value = ${JSON.stringify(input.productSpaceId)};
    select.dispatchEvent(new Event('change', {bubbles:true}));
    return true;
  })()`);
  await clickElement(input.cdp, "#native-pair-action");
  let pairingStatus = "";
  try {
    const activeStatus = await waitFor(async () => {
      const status = await evaluate<string>(input.cdp,
        "document.querySelector('#native-pair-status').textContent");
      return status.startsWith("Paired local profile ") &&
        !status.includes("waiting for a fresh control lease") ? status : undefined;
    }, "native profile pairing and initial control ACK", 30_000);
    pairingStatus = activeStatus ?? "";
  } catch {
    const status = await evaluate<string>(input.cdp,
      "document.querySelector('#native-pair-status').textContent");
    const safeStatus = status.startsWith("Paired local profile ")
      ? status.includes("waiting for a fresh control lease")
        ? "paired; waiting for initial control ACK"
        : "paired; initial control ACK active"
      : status.startsWith("Pairing failed")
        ? "pairing failed"
        : status === "Pairing this browser profile…"
          ? "pairing still in progress"
          : "pairing status unavailable";
    throw new Error("Native profile pairing and initial control ACK timed out (" + safeStatus + ")");
  }
  assert(
    pairingStatus.startsWith("Paired local profile ") &&
      !pairingStatus.includes("waiting for a fresh control lease"),
    "Native pairing result did not confirm an active initial control ACK: " + pairingStatus,
  );
  const localSpaceId = /^Paired local profile (.+)$/.exec(pairingStatus)?.[1];
  assert(localSpaceId, "Native UI did not report the local profile selected by Chromium");
  const productSpaceId = await evaluate<string>(input.cdp, "document.querySelector('#space-id').value");
  const runtimeGeneration = Number(await evaluate<string>(input.cdp,
    "document.querySelector('#runtime-generation').value"));
  const epoch = Number(await evaluate<string>(input.cdp, "document.querySelector('#lease-epoch').value"));
  assert.equal(productSpaceId, input.productSpaceId, "Native UI paired a different product Space");
  assert(Number.isSafeInteger(runtimeGeneration) && runtimeGeneration > 0);
  assert(Number.isSafeInteger(epoch) && epoch > 0);
  return { cdp: input.cdp, productSpaceId, localSpaceId, runtimeGeneration, epoch };
}

/**
 * Exercises the paired native windows through the product SDK and real XTest
 * input. Call only after each profile was signed in and paired through the
 * production chrome://cloud-chrome-remote UI.
 */
export async function exerciseNativeTwoSpaceJourney(input: {
  browserUserDataDir: string;
  productOrigin: string;
  gatewayFetch: typeof fetch;
  issuer: URL;
  ownerCredential: FixtureLogin;
  connect(url: string): Promise<CdpConnection>;
  pages(): Promise<NativePairPageTarget[]>;
  browserPid: number;
  chromeBinary: string;
  ownerSessionId: string;
  agentSessionId: string;
  agentSubjectId: string;
  fixtureUrl: string;
  windows: readonly [NativePairWindow, NativePairWindow];
  device: SpaceWindowInput;
  commandGate: NativeCommandGateControl;
  bridgeToken: string;
  initialUiSessionIds: readonly [string, string];
  restartBrowser(): Promise<{ browserPid: number; device: SpaceWindowInput }>;
  track(cdp: CdpConnection): void;
}): Promise<void> {
  const [a, b] = input.windows;
  assert.notEqual(a.productSpaceId, b.productSpaceId, "A and B must be different product Spaces");
  assert.notEqual(a.localSpaceId, b.localSpaceId, "A and B must be different native local Spaces");
  await a.cdp.call("Page.bringToFront");
  const [statusA, statusB] = await Promise.all([
    evaluate<string>(a.cdp, "document.querySelector('#native-pair-status').textContent"),
    evaluate<string>(b.cdp, "document.querySelector('#native-pair-status').textContent"),
  ]);
  assert(statusA.startsWith("Paired local profile ") && !statusA.includes("waiting for a fresh control lease"),
    "A's production native UI did not confirm an active pairing");
  assert(statusB.startsWith("Paired local profile ") && !statusB.includes("waiting for a fresh control lease"),
    "B's production native UI did not confirm an active pairing");

  const localFixtureUrl = new URL("/local-space", input.fixtureUrl).href;
  a.localTabCdp = await openOrdinaryTabFromNativeUi(a.cdp, input.pages, input.connect,
    localFixtureUrl, input.device);
  b.localTabCdp = await openOrdinaryTabFromNativeUi(b.cdp, input.pages, input.connect,
    localFixtureUrl, input.device);

  await assertCookieIsolation(a.localTabCdp, b.localTabCdp, input.fixtureUrl);

  await waitFor(async () => {
    const bindings = await readNativeBindings(input.browserUserDataDir);
    return input.windows.every(window => bindings.some(binding =>
      binding.productSpaceId === window.productSpaceId && binding.localSpaceId === window.localSpaceId));
  }, "durable browser-owned A/B native bindings");
  await assertRealNativeProfiles(input.browserUserDataDir,
    input.browserPid, input.chromeBinary, input.windows, localFixtureUrl);

  const ownerSpaces = await productJson(input.gatewayFetch, input.productOrigin, "/product/spaces", input.ownerSessionId) as Array<{
    id: string; lease?: { epoch: number; runtimeGeneration: number; holder: string };
  }>;
  const bLease = ownerSpaces.find(space => space.id === b.productSpaceId)?.lease;
  assert(bLease && bLease.holder === "human", "B must start with an active human lease");
  const bLocalName = (await readLocalSpaces(input.browserUserDataDir)).get(b.localSpaceId);
  assert(bLocalName, "B's native local Space name was missing from Chromium's catalog");
  await postProduct(input.gatewayFetch, input.productOrigin, "/product/membership", input.ownerSessionId, {
    spaceId: b.productSpaceId, subjectId: input.agentSubjectId, operation: "grant-agent",
  });

  const titleA = await evaluate<string>(a.localTabCdp, "document.title");
  const titleB = await evaluate<string>(b.localTabCdp, "document.title");
  assert.equal(titleA, "Local profile input fixture", "A is not an ordinary local Space website tab");
  assert.equal(titleB, "Local profile input fixture", "B is not an ordinary local Space website tab");

  await a.localTabCdp.call("Page.bringToFront");
  const inputGeometry = await evaluate<{ width: number; height: number; rect: { left: number; top: number; right: number; bottom: number } }>(
    a.localTabCdp, `(() => { const element=document.querySelector('#human-input'); const rect=element.getBoundingClientRect();
      return {width:innerWidth,height:innerHeight,rect:{left:rect.left,top:rect.top,right:rect.right,bottom:rect.bottom}}; })()`);
  assert(inputGeometry.width > 0 && inputGeometry.height > 0);
  assert(inputGeometry.rect.left <= 0 && inputGeometry.rect.top <= 0 &&
    inputGeometry.rect.right >= inputGeometry.width && inputGeometry.rect.bottom >= inputGeometry.height,
  "The OS click target must cover the whole ordinary web content viewport");
  input.device.click(640, 430);
  input.device.type("s2-human-a");
  await waitFor(async () => (await evaluate<string>(a.localTabCdp!, "document.title")) ===
    "Typed s2-human-a [trusted true]", "trusted operating-system input in A's local website tab");
  const focusBefore = input.device.focusedWindow();
  assert(focusBefore, "Could not identify A's focused native browser window");

  async function checkSidebarHolder(holder: "human" | "agent") {
    const expected = bLocalName + " (" + holder + " control)";
    const previous = bLocalName + (holder === "human" ? " (agent control)" : " (human control)");
    await waitFor(async () => input.device.buttonCenter(expected) && !input.device.buttonCenter(previous),
      "B's sidebar button to show " + holder + " control");
    assert.equal(input.device.focusedWindow(), focusBefore, "Updating B's sidebar label moved focus from A");
  }
  await checkSidebarHolder("human");

  const delegateResponse = await input.gatewayFetch(new URL("/product/control", input.productOrigin), {
    method: "POST",
    headers: { authorization: `Bearer ${input.ownerSessionId}`, "content-type": "application/json" },
    body: JSON.stringify({
      spaceId: b.productSpaceId,
      operation: "delegate",
      subjectId: input.agentSubjectId,
      expectedEpoch: bLease.epoch,
      expectedRuntimeGeneration: bLease.runtimeGeneration,
      transitionId: crypto.randomUUID(),
    }),
    credentials: "omit",
    redirect: "error",
    signal: AbortSignal.timeout(30_000),
  });
  assert.equal(delegateResponse.status, 200, "B delegation did not complete through native ACK");
  const agentLease = await delegateResponse.json() as { holder: string; epoch: number; runtimeGeneration: number };
  assert.equal(agentLease.holder, "agent");
  assert(agentLease.epoch > bLease.epoch);
  assert.equal(agentLease.runtimeGeneration, bLease.runtimeGeneration);
  await checkSidebarHolder("agent");

  const gatedRequestId = Promise.withResolvers<string>();
  const gatedNavigationUrl = new URL("/stale-queued-b", input.fixtureUrl).href;
  const transport = new HttpCommandTransport({
    endpoint: new URL("/product/commands", input.productOrigin).href,
    fetch: Object.assign(async (url: RequestInfo | URL, init?: RequestInit | BunFetchRequestInit) => {
      assert(init?.body, "SDK command transport omitted its command body");
      const command = JSON.parse(init.body as string) as {
        requestId: string; method: string; params?: { url?: string };
      };
      if (command.method === "page.goto" && command.params?.url === gatedNavigationUrl) {
        await input.commandGate.arm(command.requestId);
        gatedRequestId.resolve(command.requestId);
      }
      const headers = new Headers(init?.headers);
      headers.set("authorization", `Bearer ${input.agentSessionId}`);
      return input.gatewayFetch(url, { ...init, headers, credentials: "omit", redirect: "error" });
    }, { preconnect: fetch.preconnect }),
  });
  const client = new CloudChromeClient(transport);
  const bSpace = new SpaceHandle(client, b.productSpaceId, agentLease.epoch,
    bLease.runtimeGeneration);
  const list = await bSpace.listPages();
  assert.equal(list.status, "applied", "Agent SDK could not list B's pages after native ACK");
  const pages = (list.result as { pages?: Array<{
    pageId: string; documentGeneration: number; url: string;
  }> }).pages;
  let localPage = pages?.find(page => page.url === localFixtureUrl);
  assert(localPage, "SDK pages.list did not observe B's ordinary local website tab");
  const initialBPage = localPage;
  let remotePage = bSpace.page(localPage.pageId, localPage.documentGeneration);

  const agentVisibleSpaces = await productJson(input.gatewayFetch, input.productOrigin,
    "/product/spaces", input.agentSessionId) as Array<{ id?: unknown }>;
  assert(agentVisibleSpaces.some(space => space.id === b.productSpaceId),
    "The agent could not list its authorized B Space");
  assert(!agentVisibleSpaces.some(space => space.id === a.productSpaceId),
    "Read-only Space listing disclosed A to the B-only agent");

  const readOnlySnapshot = await remotePage.snapshot();
  assert.equal(readOnlySnapshot.status, "applied",
    "The paired B agent could not read its current native page snapshot");
  const snapshotResult = readOnlySnapshot.result as {
    page?: { url?: unknown };
    snapshot?: { nodes?: unknown[] };
  } | undefined;
  assert(snapshotResult?.page?.url === localFixtureUrl,
    "The read-only snapshot was not scoped to B's ordinary native tab");
  assert(Array.isArray(snapshotResult?.snapshot?.nodes) && snapshotResult.snapshot.nodes.length > 0,
    "The authorized native read-only snapshot contained no accessible nodes");

  await expectHttpCommandDenied(
    () => remotePage.evaluate("document.title"), 400, "INVALID_ARGUMENT",
    "Native SDK page.evaluate",
  );
  await expectHttpCommandDenied(
    () => client.dispatch(createCommand({
      spaceId: b.productSpaceId,
      expectedEpoch: agentLease.epoch,
      expectedRuntimeGeneration: b.runtimeGeneration,
      pageId: initialBPage.pageId,
      expectedDocumentGeneration: initialBPage.documentGeneration,
    }, "Runtime.evaluate", {})),
    400, "INVALID_ARGUMENT", "Raw browser protocol dispatch",
  );
  const foreignSpace = new SpaceHandle(client, a.productSpaceId, a.epoch,
    a.runtimeGeneration);
  await expectHttpCommandDenied(
    () => foreignSpace.listPages(), 403, "NOT_AUTHORIZED",
    "B-only agent read of A's native Space",
  );
  console.log("PASS native SDK scope: B snapshot applied; A was omitted and denied; raw protocol and evaluate were rejected");

  // Hold B's real SDK top-level navigation before its response commits while
  // the user types into A. The route status proves B requested the navigation;
  // its receipt stays pending until the fixture releases the response.
  await a.localTabCdp.call("Page.navigate", { url: localFixtureUrl });
  await waitFor(async () => (await evaluate<string>(a.localTabCdp!, "document.title")) ===
    "Local profile input fixture", "reset A's input fixture before concurrent input");
  await evaluate(a.localTabCdp, `(() => {
    window.s2InputEvents = [];
    document.querySelector('#human-input').addEventListener('input', event => {
      window.s2InputEvents.push({ wall: Date.now(), trusted: event.isTrusted });
    });
  })()`);
  const concurrentNavigationId = crypto.randomUUID();
  const concurrentNavigationRoute = `/s2-concurrent/${concurrentNavigationId}`;
  const concurrentNavigationUrl = new URL(`${concurrentNavigationRoute}/page`, input.fixtureUrl).href;
  const concurrentNavigationStartedAt = Date.now();
  // Put A in the foreground before dispatching B's SDK navigation. The held
  // response below lets us test whether that navigation steals focus without
  // correcting focus after dispatch.
  await a.localTabCdp.call("Page.bringToFront");
  const concurrentFocusBefore = input.device.focusedWindow();
  assert.equal(concurrentFocusBefore, focusBefore,
    "A was not still the foreground window before concurrent SDK dispatch");
  let concurrentNavigationSettled = false;
  const concurrentNavigation = remotePage.goto(concurrentNavigationUrl);
  void concurrentNavigation.then(
    () => { concurrentNavigationSettled = true; },
    () => { concurrentNavigationSettled = true; },
  );
  let heldNavigationObserved = false;
  try {
    await waitFor(async () => {
      const response = await fetch(new URL(`${concurrentNavigationRoute}/status`, input.fixtureUrl), {
        cache: "no-store", credentials: "omit", redirect: "error",
      });
      assert.equal(response.status, 200);
      const status = await response.json() as { waiting?: boolean };
      heldNavigationObserved = status.waiting === true;
      return heldNavigationObserved;
    }, "B's real navigation held before the fixture response commits", 15_000);
    assert.equal(concurrentNavigationSettled, false,
      "B's SDK navigation completed before the fixture response was released");
    assert.equal(input.device.focusedWindow(), concurrentFocusBefore,
      "B SDK dispatch stole operating-system focus before A input");
    input.device.click(640, 430);
    input.device.type("s2-concurrent-human-a");
    await waitFor(async () => (await evaluate<string>(a.localTabCdp!, "document.title")) ===
      "Typed s2-concurrent-human-a [trusted true]", "trusted A input during B's held SDK navigation");
    assert.equal(input.device.focusedWindow(), concurrentFocusBefore,
      "A input or B SDK navigation changed OS focus away from A");
    assert.equal(concurrentNavigationSettled, false,
      "B's SDK navigation completed before the held fixture response was released");
  } finally {
    const released = await fetch(new URL(`${concurrentNavigationRoute}/release`, input.fixtureUrl), {
      method: "POST", credentials: "omit", redirect: "error",
    });
    assert(heldNavigationObserved ? released.status === 204 :
      released.status === 204 || released.status === 409,
    "Could not release B's held navigation response");
  }
  const concurrentNavigationReceipt = await concurrentNavigation;
  assert.equal(concurrentNavigationReceipt.status, "applied",
    "B's SDK navigation did not complete after releasing the held response");
  const concurrentNavigationCompletedAt = Date.now();
  assert.equal(await evaluate<string>(b.localTabCdp!, "document.title"), "Concurrent B navigation",
    "The in-flight SDK navigation did not reach B's ordinary local tab");
  const humanInputEvents = await evaluate<Array<{ wall: number; trusted: boolean }>>(
    a.localTabCdp, "window.s2InputEvents",
  );
  assert(humanInputEvents.length > 0 && humanInputEvents.every(event => event.trusted),
    "A did not receive trusted keyboard input while B's native navigation was active");
  assert(humanInputEvents.some(event => event.wall >= concurrentNavigationStartedAt &&
    event.wall <= concurrentNavigationCompletedAt),
  "Trusted A input did not overlap B's held native SDK navigation");
  const refreshedConcurrentPages = await bSpace.listPages();
  assert.equal(refreshedConcurrentPages.status, "applied");
  const loadingPage = (refreshedConcurrentPages.result as { pages?: Array<{
    pageId: string; documentGeneration: number; url: string;
  }> }).pages?.find(page => page.pageId === initialBPage.pageId);
  assert(loadingPage && loadingPage.url === concurrentNavigationUrl,
    "B's product SDK observation did not confirm the concurrent navigation");
  assert(loadingPage.documentGeneration > initialBPage.documentGeneration,
    "B's held native navigation did not advance its document generation");
  localPage = loadingPage;
  remotePage = bSpace.page(loadingPage.pageId, loadingPage.documentGeneration);

  const navigationUrl = new URL("/second", input.fixtureUrl).href;
  const sdkNavigation = await remotePage.goto(navigationUrl);
  assert.equal(sdkNavigation.status, "applied", "Agent SDK navigation in B was not applied to its local profile");
  await waitFor(async () => (await evaluate<string>(b.localTabCdp!, "document.title")) === "Second document",
    "SDK navigation visible in B's ordinary local website tab");
  const afterNavigation = await bSpace.listPages();
  assert.equal(afterNavigation.status, "applied", "Could not refresh B's page/document generation after navigation");
  const navigatedPages = (afterNavigation.result as { pages?: Array<{
    pageId: string; documentGeneration: number; url: string;
  }> }).pages;
  const navigatedPage = navigatedPages?.find(page => page.pageId === localPage.pageId);
  assert(navigatedPage && navigatedPage.url === new URL("/second", input.fixtureUrl).href,
    "Fresh pages.list did not observe SDK navigation in the native B profile");
  assert(navigatedPage.documentGeneration > localPage.documentGeneration,
    "Successful navigation did not advance B's document generation");
  remotePage = bSpace.page(navigatedPage.pageId, navigatedPage.documentGeneration);
  assert.equal(await evaluate<string>(a.localTabCdp!, "document.title"), "Typed s2-concurrent-human-a [trusted true]",
  "SDK navigation in B disturbed A's user page");
  assert.equal(input.device.focusedWindow(), concurrentFocusBefore,
    "B SDK dispatch stole operating-system focus from A");

  const queuedCommand = client.dispatch(createCommand({
    spaceId: b.productSpaceId,
    expectedEpoch: agentLease.epoch,
    expectedRuntimeGeneration: b.runtimeGeneration,
    pageId: navigatedPage.pageId,
    expectedDocumentGeneration: navigatedPage.documentGeneration,
  }, "page.goto", { url: gatedNavigationUrl }, { timeoutMs: 60_000 }));
  const queuedRequestId = await gatedRequestId.promise;
  await input.commandGate.waitUntilDelivered(queuedRequestId);
  const takeoverResponse = await input.gatewayFetch(new URL("/product/control", input.productOrigin), {
    method: "POST",
    headers: { authorization: `Bearer ${input.ownerSessionId}`, "content-type": "application/json" },
    body: JSON.stringify({
      spaceId: b.productSpaceId,
      operation: "takeover",
      expectedEpoch: agentLease.epoch,
      expectedRuntimeGeneration: b.runtimeGeneration,
      transitionId: crypto.randomUUID(),
    }),
    credentials: "omit",
    redirect: "error",
    signal: AbortSignal.timeout(30_000),
  });
  assert.equal(takeoverResponse.status, 200, "B takeover did not complete through native ACK");
  const humanLease = await takeoverResponse.json() as { holder: string; epoch: number };
  assert.equal(humanLease.holder, "human");
  assert(humanLease.epoch > agentLease.epoch, "B takeover did not advance the fencing epoch");
  await checkSidebarHolder("human");
  await input.commandGate.release(queuedRequestId);
  await expectLeaseFenced(queuedCommand, "Queued stale B SDK navigation");
  const directStale = await remotePage.goto(new URL("/stale-after-takeover-b", input.fixtureUrl).href);
  assert.equal(directStale.status, "failed", "Direct stale B SDK command did not fail as a receipt");
  assert.equal(directStale.errorCode, "NOT_AUTHORIZED", "Former agent was not denied as a non-holder");
  const staleReadOnly = await remotePage.snapshot();
  assert.equal(staleReadOnly.status, "failed",
    "A former agent retained native read-only access after takeover");
  assert.equal(staleReadOnly.errorCode, "NOT_AUTHORIZED",
    "A former agent's post-takeover snapshot was not denied as a non-holder");
  await expectHttpCommandDenied(
    () => remotePage.evaluate("document.title"), 400, "INVALID_ARGUMENT",
    "Former agent native SDK page.evaluate after takeover",
  );
  await expectHttpCommandDenied(
    () => client.dispatch(createCommand({
      spaceId: b.productSpaceId,
      expectedEpoch: agentLease.epoch,
      expectedRuntimeGeneration: b.runtimeGeneration,
      pageId: initialBPage.pageId,
      expectedDocumentGeneration: initialBPage.documentGeneration,
    }, "Runtime.evaluate", { expression: "document.title", returnByValue: true })),
    400, "INVALID_ARGUMENT", "Former agent raw browser protocol after takeover",
  );
  console.log("PASS native read-only access was revoked for the former B agent after takeover");
  assert.equal(await evaluate<string>(b.localTabCdp!, "document.title"), "Second document",
    "A fenced SDK command navigated B after takeover");
  const fixtureObservations = await (await fetch(new URL("/observations", input.fixtureUrl), {
    cache: "no-store", credentials: "omit", redirect: "error",
  })).json() as { stalePathRequests?: Record<string, number> };
  assert.deepEqual(fixtureObservations.stalePathRequests ?? {}, {},
    "A stale SDK navigation reached the ordinary website fixture");

  const bStateBeforePostTakeoverInput = await evaluate<{ title: string; url: string }>(b.localTabCdp!,
    "({title: document.title, url: location.href})");
  const aValueBeforePostTakeoverInput = await evaluate<string>(a.localTabCdp!,
    "document.querySelector('#human-input').value");
  assert.equal(aValueBeforePostTakeoverInput, "s2-concurrent-human-a",
    "A's active input did not retain the pre-takeover physical typing");
  assert.equal(await evaluate<string>(a.localTabCdp!, "document.activeElement?.id"), "human-input",
    "A's real input field lost focus before the takeover-continuation check");
  const aInputCountBeforeSuffix = await evaluate<number>(a.localTabCdp!,
    "window.s2InputEvents.length");
  assert.equal(input.device.focusedWindow(), focusBefore,
    "A was not the foreground native window after B takeover");
  const aContinuedInputSuffix = "-s3-after-takeover";
  const aContinuedInput = aValueBeforePostTakeoverInput + aContinuedInputSuffix;
  input.device.type(aContinuedInputSuffix);
  await waitFor(async () => (await evaluate<string>(a.localTabCdp!, "document.title")) ===
    `Typed ${aContinuedInput} [trusted true]`,
  "trusted operating-system input in A after B takeover");
  assert.equal(await evaluate<string>(a.localTabCdp!, "document.querySelector('#human-input').value"),
    aContinuedInput, "A's focused field did not receive the post-takeover keyboard input");
  const aInputAfterTakeover = await evaluate<Array<{ wall: number; trusted: boolean }>>(
    a.localTabCdp!, "window.s2InputEvents.slice(" + aInputCountBeforeSuffix + ")",
  );
  assert(aInputAfterTakeover.length > 0 && aInputAfterTakeover.every(event => event.trusted),
    "A did not receive trusted physical input after B takeover");
  assert.deepEqual(await evaluate<{ title: string; url: string }>(b.localTabCdp!,
    "({title: document.title, url: location.href})"), bStateBeforePostTakeoverInput,
  "Post-takeover human input in A changed B's native page");
  assert.equal(input.device.focusedWindow(), focusBefore,
    "Post-takeover human input did not remain scoped to A's native window");

  const redelegate = await postProductReceipt(input.gatewayFetch, input.productOrigin, "/product/control", input.ownerSessionId, {
    spaceId: b.productSpaceId,
    operation: "delegate",
    subjectId: input.agentSubjectId,
    expectedEpoch: humanLease.epoch,
    expectedRuntimeGeneration: b.runtimeGeneration,
    transitionId: crypto.randomUUID(),
  });
  assert.equal(redelegate.status, 200, "Owner could not regrant B after native takeover");
  const renewedLease = await redelegate.json() as { holder: string; epoch: number; runtimeGeneration: number };
  assert.equal(renewedLease.holder, "agent");
  assert(renewedLease.epoch > humanLease.epoch);
  await checkSidebarHolder("agent");
  const renewedSpace = new SpaceHandle(client, b.productSpaceId, renewedLease.epoch,
    renewedLease.runtimeGeneration);
  const refreshedPages = await renewedSpace.listPages();
  assert.equal(refreshedPages.status, "applied", "Regranted SDK could not refresh B's native tabs");
  const refreshedPage = (refreshedPages.result as { pages?: Array<{
    pageId: string; documentGeneration: number; url: string;
  }> }).pages?.find(page => page.pageId === localPage.pageId);
  assert(refreshedPage && refreshedPage.documentGeneration === navigatedPage.documentGeneration,
    "Fresh post-regrant observation lost B's current native document generation");
  const axObservation = await renewedSpace.page(refreshedPage.pageId,
    refreshedPage.documentGeneration).waitFor("text:Native B page marker", { timeoutMs: 10_000 });
  assert.equal(axObservation.status, "applied", "Native AX observation did not find B's current page marker");
  const axResult = axObservation.result as {
    matched?: unknown; text?: unknown;
    page?: { pageId?: unknown; documentGeneration?: unknown; url?: unknown };
  } | undefined;
  assert.equal(axResult?.matched, true, "Native AX query did not report a positive match");
  assert.equal(axResult?.text, "Native B page marker", "Native AX query returned different page text");
  assert.equal(axResult?.page?.pageId, localPage.pageId,
    "Native AX observation referred to a different ordinary tab");
  assert.equal(axResult?.page?.documentGeneration, refreshedPage.documentGeneration,
    "Native AX observation used a stale document generation");
  assert.equal(axResult?.page?.url, new URL("/second", input.fixtureUrl).href,
    "Native AX observation read a different page URL");
  assert.equal(input.device.focusedWindow(), focusBefore,
    "B regrant/AX observation stole OS focus from A");

  await exerciseNativeBrowserProcessRestart({
    ...input,
    client,
    expectedAgentEpoch: renewedLease.epoch,
    expectedRuntimeGeneration: b.runtimeGeneration,
    expectedPageId: refreshedPage.pageId,
    expectedDocumentGeneration: refreshedPage.documentGeneration,
    agentSessionId: input.agentSessionId,
    agentSubjectId: input.agentSubjectId,
  });
}

/**
 * Physically drags an ordinary tab chip from A onto B's Space button, then
 * verifies both cancellation and affirmative URL reopen in B's real profile.
 */
export async function exerciseNativeCrossSpaceDrag(input: {
  browserUserDataDir: string;
  browserPid: number;
  chromeBinary: string;
  fixtureUrl: string;
  windows: readonly [NativePairWindow, NativePairWindow];
  pages(): Promise<NativePairPageTarget[]>;
  connect(url: string): Promise<CdpConnection>;
  track(cdp: CdpConnection): void;
  device: SpaceWindowInput;
}): Promise<void> {
  const [a, b] = input.windows;
  assert.notEqual(a.localSpaceId, b.localSpaceId,
    "Cross-Space drag requires two distinct native profiles");
  const device = input.device as SpaceWindowInput & {
    tabCenter(name: string): { x: number; y: number } | undefined;
    drag(x: number, y: number, endX: number, endY: number): void;
    dialogState(sourceTitle: string): {
      promptVisible: boolean; cancelVisible: boolean; yesVisible: boolean; visited: number;
    };
    dialogButtonCenter?(sourceTitle: string, label: "Cancel" | "Yes"):
      { x: number; y: number } | undefined;
    closeTab(): void;
    focusButton?(...names: string[]): string;
  };
  assert(typeof device.tabCenter === "function" && typeof device.drag === "function" &&
    typeof device.closeTab === "function" && typeof device.dialogState === "function",
    "Full cross-Space acceptance requires native drag, keyboard, and dialog accessibility input");
  const { sourceUrl, sourceTitle, sourceTarget } = await exerciseNativeRegisteredSpaceTabReorderAndClose({
    ...input, device,
  });
  assert.equal(await seedFixtureAccount(a.localTabCdp!, "a"), "Fixture account a",
    "Could not seed A's fixture-origin account without navigating its source tab");
  assert.equal(await seedFixtureAccount(b.localTabCdp!, "b"), "Fixture account b",
    "Could not seed B's fixture-origin account without navigating its ordinary tab");
  assert.equal(await fixtureAccountTitle(a.localTabCdp!), "Fixture account a",
    "A's ordinary source tab did not retain A's fixture-origin account before drag");
  assert.equal(await fixtureAccountTitle(b.localTabCdp!), "Fixture account b",
    "B's ordinary tab did not retain B's fixture-origin account before drag");
  const catalog = await readLocalSpaces(input.browserUserDataDir);
  const destinationName = catalog.get(b.localSpaceId);
  assert(destinationName, "B's native Space name is missing from Chromium's local catalog");
  const destinationLabels = [destinationName + " (human control)", destinationName];

  const bTargetInfo = await b.localTabCdp!.call("Target.getTargetInfo");
  const bTargetId = bTargetInfo.targetInfo?.targetId as string;
  assert(bTargetId, "Could not identify B's existing ordinary browser tab");
  const bCdpWindowId = (await a.cdp.call("Browser.getWindowForTarget", { targetId: bTargetId })).windowId;
  assert(Number.isSafeInteger(bCdpWindowId), "Could not identify B's existing CDP window");
  const aCdpWindowId = (await a.cdp.call("Browser.getWindowForTarget", {
    targetId: sourceTarget.id,
  })).windowId;
  assert(Number.isSafeInteger(aCdpWindowId) && aCdpWindowId !== bCdpWindowId,
    "A and B must have different CDP window identities");
  await a.localTabCdp!.call("Page.bringToFront");
  const aOsWindowId = Number(device.focusedWindow());
  assert(Number.isSafeInteger(aOsWindowId), "Could not identify A's existing OS window");
  await b.localTabCdp!.call("Page.bringToFront");
  await waitFor(async () => Number(device.focusedWindow()) !== aOsWindowId,
    "B's existing OS window activation");
  const bOsWindowId = Number(device.focusedWindow());
  assert(bOsWindowId !== aOsWindowId,
    "A and B must have different operating-system window identities");
  assert(Number.isSafeInteger(bOsWindowId), "Could not identify B's existing OS window");

  if (process.platform === "darwin") {
    assert(typeof device.focusButton === "function",
      "Packaged Mac acceptance requires native AX focus and keyboard activation of a Space button");
    await a.cdp.call("Page.bringToFront");
    await waitFor(async () => Number(device.focusedWindow()) === aOsWindowId,
      "A's existing OS window before keyboard activation");
    assert(destinationLabels.includes(device.focusButton(...destinationLabels)),
      "AX did not focus the intended native Space control");
    device.enter();
    await waitFor(async () => Number(device.focusedWindow()) === bOsWindowId,
      "keyboard activation of the focused B Space control");
    assert.equal(Number(device.focusedWindow()), bOsWindowId,
      "Keyboard activation did not focus B's existing native window");
    await a.cdp.call("Page.bringToFront");
  }

  async function locateDragEndpoints() {
    await a.cdp.call("Page.bringToFront");
    await waitFor(async () => Number(device.focusedWindow()) === aOsWindowId,
      "A's existing OS window before reading drag coordinates");
    const source = await waitFor(async () => device.tabCenter(sourceTitle),
      "accessible native source tab chip in A");
    const destination = await waitFor(async () => device.buttonCenter(...destinationLabels),
      "accessible native B Space button in A's sidebar");
    assert(source && destination,
      "Native source tab chip or B Space button is not available through accessibility");
    return { source, destination };
  }
  async function performDropAndWaitForPrompt() {
    const { source, destination } = await locateDragEndpoints();
    device.drag(source.x, source.y, destination.x, destination.y);
    const prompt = await waitFor(async () => {
      const state = device.dialogState(sourceTitle);
      return state.promptVisible && state.cancelVisible && state.yesVisible ? state : undefined;
    }, "native cross-Space URL confirmation with accessible Cancel and Yes buttons", 15_000).catch(async () => {
      const state = device.dialogState(sourceTitle);
      const focused = Number(device.focusedWindow());
      let sourceWindowAfter: number | undefined;
      try {
        const sourceWindow = await a.cdp.call("Browser.getWindowForTarget", {
          targetId: sourceTarget.id,
        });
        if (Number.isSafeInteger(sourceWindow.windowId)) {
          sourceWindowAfter = Number(sourceWindow.windowId);
        }
      } catch {
        // A missing CDP binding is reported as an unknown outcome below.
      }
      const sourceDisposition = sourceWindowAfter === undefined
        ? "source tab window unavailable"
        : sourceWindowAfter === aCdpWindowId
          ? "source tab stayed in A; native prompt may be a sheet"
          : sourceWindowAfter === bCdpWindowId
            ? "source tab moved into B"
            : "source tab detached into another window";
      const promptState = state.promptVisible && state.cancelVisible && state.yesVisible
        ? "accessible prompt present"
        : state.promptVisible ? "prompt text found but buttons unavailable"
          : "prompt not found in focused window AX tree";
      throw new Error(
        "Cross-Space drop confirmation timed out (" + sourceDisposition +
        "; " + promptState + `; focused A=${focused === aOsWindowId}; ` +
        `focused B=${focused === bOsWindowId}; AX nodes=${Math.min(state.visited, 10000)})`,
      );
    });
    assert(prompt);
    assert(prompt.visited > 0);
  }
  async function clickPromptButton(label: "Cancel" | "Yes") {
    const center = await waitFor(async () => device.dialogButtonCenter
      ? device.dialogButtonCenter(sourceTitle, label)
      : device.buttonCenter(label),
      `accessible native confirmation ${label} button`);
    assert(center);
    device.click(center.x, center.y);
    await waitFor(async () => !device.dialogState(sourceTitle).promptVisible,
      `native confirmation ${label} dismissal`);
  }

  await performDropAndWaitForPrompt();
  await clickPromptButton("Cancel");
  const afterCancel = await input.pages();
  assert(afterCancel.some(page => page.id === sourceTarget.id && page.url === sourceUrl),
    "Cancel did not retain A's original local tab");
  assert(afterCancel.filter(page => page.type === "page" && page.url === sourceUrl).length === 1,
    "Cancel copied or moved A's URL into another native tab");

  await performDropAndWaitForPrompt();
  await clickPromptButton("Yes");
  const reopenedTarget = await waitFor(async () => (await input.pages()).find(page =>
    page.type === "page" && page.id !== sourceTarget.id && page.url === sourceUrl),
  "affirmatively reopened B tab with A's source URL", 15_000);
  assert(reopenedTarget, "Yes did not open the URL in B as a separate native tab");
  const reopenedWindowId = (await a.cdp.call("Browser.getWindowForTarget", {
    targetId: reopenedTarget.id,
  })).windowId;
  assert.equal(reopenedWindowId, bCdpWindowId,
    "Accepted URL did not open in B's existing native browser window");
  const afterAccept = await input.pages();
  assert(afterAccept.some(page => page.id === sourceTarget.id && page.url === sourceUrl),
    "Accept moved or closed A's original source tab");
  assert.equal(afterAccept.filter(page => page.type === "page" && page.url === sourceUrl).length, 2,
    "Accept did not preserve the source while opening one destination copy");

  const moved = await input.connect(reopenedTarget.webSocketDebuggerUrl);
  input.track(moved);
  await moved.call("Page.enable");
  await moved.call("Page.navigate", { url: "chrome://version/" });
  const movedProfilePath = await waitFor(async () => {
    const path = await evaluate<string | undefined>(moved,
      "document.querySelector('#profile_path')?.textContent?.trim()");
    return path || undefined;
  }, "destination tab's native Chrome profile path after URL reopen");
  assert(movedProfilePath);
  const expectedBProfile = expectedProfilePath(input.browserUserDataDir, b.localSpaceId);
  assert(await realpath(movedProfilePath) === await realpath(expectedBProfile),
    "Accepted URL was not reopened inside B's distinct native profile");
  await moved.call("Page.navigate", { url: sourceUrl });
  await waitFor(async () => (await evaluate<string>(moved, "document.title")) === sourceTitle,
    "accepted source URL restored in B's ordinary website tab");
  assert.equal(await fixtureAccountTitle(moved), "Fixture account b",
    "Reopened B tab did not use B's existing fixture-origin account");
  const survivingSource = a.localTabCdp;
  assert(survivingSource, "A's surviving local tab connection was lost");
  assert.equal(await evaluate<string>(survivingSource, "document.title"), sourceTitle,
    "A's source document did not remain open after affirmative reopen");
  assert.equal(await fixtureAccountTitle(survivingSource), "Fixture account a",
    "A's surviving source tab lost A's fixture-origin account during B's reopen");
  console.log("PASS native cross-Space drag: Cancel retained A without a B copy; Yes reopened the URL in B's isolated profile while A remained");
}

/** Reorders and closes ordinary website tabs in the actual paired A profile. */
export async function exerciseNativeRegisteredSpaceTabReorderAndClose(input: {
  browserUserDataDir: string;
  browserPid: number;
  chromeBinary: string;
  fixtureUrl: string;
  windows: readonly [NativePairWindow, NativePairWindow];
  pages(): Promise<NativePairPageTarget[]>;
  connect(url: string): Promise<CdpConnection>;
  track(cdp: CdpConnection): void;
  device: SpaceWindowInput & {
    tabCenter(name: string): { x: number; y: number } | undefined;
    drag(x: number, y: number, endX: number, endY: number): void;
    closeTab(): void;
  };
}): Promise<{ sourceUrl: string; sourceTitle: string; sourceTarget: NativePairPageTarget }> {
  const [a, b] = input.windows;
  const fixtureUrl = new URL("/local-space", input.fixtureUrl).href;
  a.localTabCdp = await openOrdinaryTabFromNativeUi(a.cdp, input.pages, input.connect,
    fixtureUrl, input.device);
  b.localTabCdp = await openOrdinaryTabFromNativeUi(b.cdp, input.pages, input.connect,
    fixtureUrl, input.device);
  input.track(a.localTabCdp);
  input.track(b.localTabCdp);
  await waitFor(async () => {
    const bindings = await readNativeBindings(input.browserUserDataDir);
    return input.windows.every(window => bindings.some(binding =>
      binding.productSpaceId === window.productSpaceId && binding.localSpaceId === window.localSpaceId));
  }, "durable browser-owned A/B native bindings");
  await assertRealNativeProfiles(input.browserUserDataDir, input.browserPid,
    input.chromeBinary, input.windows, fixtureUrl);

  const sourceUrl = new URL(`/second?cross-space=${crypto.randomUUID()}`, input.fixtureUrl).href;
  const sourceTitle = "Second document";
  await a.localTabCdp.call("Page.navigate", { url: sourceUrl });
  await waitFor(async () => (await evaluate<string>(a.localTabCdp!, "document.title")) === sourceTitle,
    "ordinary A source document before native tab operations");
  const sourceTarget = await waitFor(async () => (await input.pages()).find(page =>
    page.type === "page" && page.url === sourceUrl), "A source tab target before native tab operations");
  assert(sourceTarget);
  await a.localTabCdp.call("Page.bringToFront");
  const sourceInfo = await a.localTabCdp.call("Target.getTargetInfo");
  const sourceId = sourceInfo.targetInfo?.targetId as string;
  assert(sourceId);
  const sourceWindow = (await a.cdp.call("Browser.getWindowForTarget", { targetId: sourceId })).windowId;
  const bInfo = await b.localTabCdp.call("Target.getTargetInfo");
  const bId = bInfo.targetInfo?.targetId as string;
  assert(bId);
  const bWindow = (await a.cdp.call("Browser.getWindowForTarget", { targetId: bId })).windowId;
  const activeWindow = input.device.focusedWindow();
  assert(Number.isSafeInteger(sourceWindow) && Number.isSafeInteger(bWindow) && sourceWindow !== bWindow,
    "Registered A and B tabs must belong to distinct native browser windows");

  const before = new Set((await input.pages()).map(page => page.id));
  input.device.newTab();
  const disposable = await waitFor(async () => {
    for (const page of await input.pages()) {
      if (page.type !== "page" || before.has(page.id)) continue;
      const ownerWindow = (await a.cdp.call("Browser.getWindowForTarget", { targetId: page.id })).windowId;
      if (ownerWindow === sourceWindow) return page;
    }
  }, "physically opened disposable tab in native Space A");
  assert(disposable);
  const disposableCdp = await input.connect(disposable.webSocketDebuggerUrl);
  input.track(disposableCdp);
  await disposableCdp.call("Page.enable");
  const disposableUrl = new URL(`/local-space?tab-order=${crypto.randomUUID()}`, input.fixtureUrl).href;
  await disposableCdp.call("Page.navigate", { url: disposableUrl });
  await waitFor(async () => (await evaluate<string>(disposableCdp, "document.title")) ===
    "Local profile input fixture", "ordinary disposable tab in A's paired profile");
  assert((await input.pages()).some(page => page.id === sourceId && page.url === sourceUrl),
    "The existing A source tab changed while opening a disposable tab");

  const device = input.device;
  const firstTitle = "Second document";
  const secondTitle = "Local profile input fixture";
  const first = await waitFor(async () => device.tabCenter(firstTitle), "A source tab chip for physical reorder");
  const second = await waitFor(async () => device.tabCenter(secondTitle), "A disposable tab chip for physical reorder");
  assert(first && second);
  const horizontal = Math.abs(first.x - second.x) > Math.abs(first.y - second.y);
  const axis = horizontal ? "x" : "y";
  const direction = Math.sign(first[axis] - second[axis]);
  assert(direction !== 0, "Registered A tab chips have indistinguishable native positions");
  device.drag(second.x, second.y,
    first.x + (horizontal ? 8 * direction : 0), first.y + (horizontal ? 0 : 8 * direction));
  await waitFor(async () => {
    const moved = device.tabCenter(secondTitle);
    const previous = device.tabCenter(firstTitle);
    return !!moved && !!previous && Math.sign(moved[axis] - previous[axis]) === direction;
  }, "physical tab reorder inside registered Space A");
  assert.equal(device.focusedWindow(), activeWindow,
    "Reordering A's tabs changed the active native browser window");

  const currentDisposableCenter = await waitFor(async () => device.tabCenter(secondTitle),
    "reordered disposable tab chip before native close");
  assert(currentDisposableCenter);
  device.click(currentDisposableCenter.x, currentDisposableCenter.y);
  assert.equal(device.focusedWindow(), activeWindow, "Selecting A's disposable tab changed windows");
  device.closeTab();
  await waitFor(async () => !(await input.pages()).some(page => page.id === disposable.id),
    "native keyboard close of the selected disposable A tab");

  const after = await input.pages();
  const survivor = after.find(page => page.id === sourceId);
  const bSurvivor = after.find(page => page.id === bId);
  assert(survivor && survivor.url === sourceUrl,
    "Native close removed or changed the surviving A source tab");
  assert(bSurvivor && bSurvivor.url === new URL("/local-space", input.fixtureUrl).href,
    "Closing A's selected disposable tab changed B's independent tab");
  assert(!after.some(page => page.url === disposableUrl),
    "Closing A's disposable tab left its target alive in another profile");
  assert.equal((await a.cdp.call("Browser.getWindowForTarget", { targetId: sourceId })).windowId,
    sourceWindow, "A's surviving target changed native windows");
  assert.equal((await a.cdp.call("Browser.getWindowForTarget", { targetId: bId })).windowId,
    bWindow, "B's target changed native windows after A's close");
  console.log("PASS registered-Space tabs: physical reorder and native keyboard close preserved A's survivor and B's separate target/window/profile");
  return { sourceUrl, sourceTitle, sourceTarget };
}

async function exerciseNativeBrowserProcessRestart(input: {
  browserUserDataDir: string;
  productOrigin: string;
  gatewayFetch: typeof fetch;
  issuer: URL;
  ownerCredential: FixtureLogin;
  client: CloudChromeClient;
  connect(url: string): Promise<CdpConnection>;
  pages(): Promise<NativePairPageTarget[]>;
  browserPid: number;
  chromeBinary: string;
  ownerSessionId: string;
  agentSessionId: string;
  agentSubjectId: string;
  fixtureUrl: string;
  windows: readonly [NativePairWindow, NativePairWindow];
  device: SpaceWindowInput;
  commandGate: NativeCommandGateControl;
  bridgeToken: string;
  initialUiSessionIds: readonly [string, string];
  restartBrowser(): Promise<{ browserPid: number; device: SpaceWindowInput }>;
  track(cdp: CdpConnection): void;
  expectedAgentEpoch: number;
  expectedRuntimeGeneration: number;
  expectedPageId: string;
  expectedDocumentGeneration: number;
}): Promise<void> {
  const [a, b] = input.windows;
  const oldBindings = await readNativeBindings(input.browserUserDataDir);
  const oldBindingA = oldBindings.find(binding => binding.productSpaceId === a.productSpaceId);
  const oldBindingB = oldBindings.find(binding => binding.productSpaceId === b.productSpaceId);
  assert(oldBindingA && oldBindingB, "Paired bindings were not persisted before browser restart");
  assert.equal(oldBindingB.localSpaceId, b.localSpaceId);
  assert.equal(oldBindingB.runtimeGeneration, input.expectedRuntimeGeneration);
  assert.equal(oldBindingA.nativeInstanceId, oldBindingB.nativeInstanceId,
    "A and B were not owned by the same browser process before restart");
  const oldBChannel = oldBindingB.channelToken;
  const oldNativeInstance = oldBindingB.nativeInstanceId;
  const catalog = await readLocalSpaces(input.browserUserDataDir);
  const localSpaceIds = [...catalog.keys()];
  assert.deepEqual(new Set(localSpaceIds), new Set([a.localSpaceId, b.localSpaceId]));

  const gatewayBefore = await input.gatewayFetch(new URL("/healthz", input.productOrigin));
  assert.equal(gatewayBefore.status, 200, "Product/worker was not healthy before browser restart");
  const restarted = await input.restartBrowser();
  const gatewayAfter = await input.gatewayFetch(new URL("/healthz", input.productOrigin));
  assert.equal(gatewayAfter.status, 200,
    "Browser restart unexpectedly restarted or interrupted the product/worker gateway");

  const profilePaths = new Map(localSpaceIds.map(id => [id, expectedProfilePath(input.browserUserDataDir, id)]));
  const profileWindows = new Map<string, CdpConnection>();
  const inspectedTargets = new Set<string>();
  let sidebarPage: CdpConnection | undefined;

  async function inspectTargets(): Promise<void> {
    for (const target of await input.pages()) {
      if (target.type !== "page" || inspectedTargets.has(target.id)) continue;
      inspectedTargets.add(target.id);
      const cdp = await input.connect(target.webSocketDebuggerUrl);
      input.track(cdp);
      await cdp.call("Page.enable");
      await cdp.call("Runtime.enable");
      const originalUrl = target.url;
      await cdp.call("Page.navigate", { url: "chrome://version/" });
      const actualProfilePath = await waitFor(async () => {
        const path = await evaluate<string | undefined>(cdp,
          "document.querySelector('#profile_path')?.textContent?.trim()");
        return path || undefined;
      }, "profile path after native browser restart");
      assert(actualProfilePath);
      const actualPath = await realpath(actualProfilePath);
      const matchingSpaceId = await matchingLocalSpace(profilePaths, actualPath);
      await cdp.call("Page.navigate", { url: originalUrl });
      if (matchingSpaceId) {
        profileWindows.set(matchingSpaceId, cdp);
      } else if (originalUrl === "chrome://cloud-chrome-remote/") {
        sidebarPage = cdp;
      } else {
        cdp.socket.close();
      }
    }
  }

  await inspectTargets();
  if (!sidebarPage) {
    const pickerTarget = (await input.pages()).find(target =>
      target.type === "browser_ui" && target.url.startsWith("chrome://profile-picker/"));
    if (pickerTarget) {
      const picker = await input.connect(pickerTarget.webSocketDebuggerUrl);
      input.track(picker);
      await picker.call("Page.enable");
      await picker.call("Runtime.enable");
      const expectedShellProfile = await realpath(join(input.browserUserDataDir, "Default"));
      const pickerCardScan = `(() => {
        const app = document.querySelector('profile-picker-app');
        const main = app?.shadowRoot?.querySelector('profile-picker-main-view');
        const cards = [...(main?.shadowRoot?.querySelectorAll('profile-card') ?? [])];
        const matches = cards.filter(card => card.profileState?.profilePath === ${JSON.stringify(expectedShellProfile)});
        if (matches.length !== 1) return {loaded: main?.profilesListLoaded_ === true,
          cardCount: cards.length, matchCount: matches.length, buttonCount: 0};
        const button = matches[0].shadowRoot?.querySelector('#profileCardButton');
        if (!(button instanceof HTMLElement) || button.id !== 'profileCardButton') {
          return {loaded: main?.profilesListLoaded_ === true,
            cardCount: cards.length, matchCount: 1, buttonCount: 0};
        }
        button.scrollIntoView({block: 'center', inline: 'center'});
        const rect = button.getBoundingClientRect();
        return {loaded: main?.profilesListLoaded_ === true,
          cardCount: cards.length, matchCount: 1, buttonCount: 1,
          x: (rect.left + rect.right) / 2, y: (rect.top + rect.bottom) / 2};
      })()`;
      const profileCard = await waitFor(async () => {
        const state = await evaluate<{
          loaded: boolean; cardCount: number; matchCount: number; buttonCount: number; x?: number; y?: number;
        }>(picker, pickerCardScan);
        return state.loaded ? state : undefined;
      }, "profile cards loaded in Chromium profile picker");
      assert(profileCard, "Chromium profile picker never finished loading its profile cards");
      assert.equal(profileCard.matchCount, 1,
        `Profile picker must contain one original shell profile card (cards=${profileCard.cardCount}, matches=${profileCard.matchCount})`);
      assert.equal(profileCard.buttonCount, 1,
        "Original shell profile card did not expose its actual profileCardButton");
      assert(Number.isFinite(profileCard.x) && Number.isFinite(profileCard.y),
        "Original shell profile button has no visible hit target");
      await picker.call("Input.dispatchMouseEvent", {
        type: "mouseMoved", x: profileCard.x, y: profileCard.y,
      });
      await picker.call("Input.dispatchMouseEvent", {
        type: "mousePressed", x: profileCard.x, y: profileCard.y,
        button: "left", clickCount: 1,
      });
      await picker.call("Input.dispatchMouseEvent", {
        type: "mouseReleased", x: profileCard.x, y: profileCard.y,
        button: "left", clickCount: 1,
      });
      await waitFor(async () => (await input.pages()).some(target => target.type === "page"),
        "normal browser page after selecting the original shell profile", 20_000);
      await inspectTargets();
    }
  }
  if (!sidebarPage) {
    const rootTarget = (await input.pages()).find(target => target.type === "page");
    assert(rootTarget, "Restarted browser has no native browser window");
    sidebarPage = await input.connect(rootTarget.webSocketDebuggerUrl);
    input.track(sidebarPage);
    await sidebarPage.call("Page.enable");
    await sidebarPage.call("Page.navigate", { url: "chrome://cloud-chrome-remote/" });
    await sidebarPage.call("Runtime.enable");
  }

  for (const localSpaceId of localSpaceIds) {
    if (profileWindows.has(localSpaceId)) continue;
    const name = catalog.get(localSpaceId);
    assert(name, "Missing persisted Space display name");
    await sidebarPage.call("Page.bringToFront");
    const labels = ["", " (human control)", " (agent control)", " (unowned)", " (expired)"].map(suffix => name + suffix);
    const button = await waitFor(async () => restarted.device.buttonCenter(...labels), "persisted Space button in the active window");
    assert(button);
    if (process.platform === "darwin") {
      const device = restarted.device;
      assert("focusButton" in device && typeof device.focusButton === "function",
        "Packaged Mac restart acceptance requires native AX Space focus");
      assert(labels.includes(device.focusButton(...labels)),
        "Accessibility did not focus the persisted Space button");
      device.enter();
    } else {
      restarted.device.click(button.x, button.y);
    }
    await waitFor(async () => {
      await inspectTargets();
      assert.deepEqual(await readLocalSpaces(input.browserUserDataDir), catalog,
        "Selecting a persisted Space changed the local catalog");
      return profileWindows.has(localSpaceId);
    }, "native sidebar opened the matching on-disk Space profile", 15_000);
  }

  const cdpA = profileWindows.get(a.localSpaceId);
  const cdpB = profileWindows.get(b.localSpaceId);
  assert(cdpA && cdpB, "Restarted browser did not reopen both paired local profiles");
  for (const cdp of [cdpA, cdpB]) {
    await cdp.call("Page.bringToFront");
    await cdp.call("Page.navigate", { url: "chrome://cloud-chrome-remote/" });
    await cdp.call("Runtime.enable");
    await waitFor(async () => evaluate<boolean>(cdp,
      "document.readyState === 'complete' && !!document.querySelector('#sign-in')"),
    "restarted paired-profile native viewer UI");
  }

  const reauthAIndex = await input.commandGate.sessionCount();
  await signInNativeViewer({
    cdp: cdpA, connect: input.connect, pages: input.pages, issuer: input.issuer,
    credential: input.ownerCredential, label: "Restarted Space A",
  });
  const reauthASession = await waitFor(async () => input.commandGate.sessionAt(reauthAIndex),
    "reauthenticated owner session in local Space A");
  assert(reauthASession);
  const reauthBIndex = await input.commandGate.sessionCount();
  await signInNativeViewer({
    cdp: cdpB, connect: input.connect, pages: input.pages, issuer: input.issuer,
    credential: input.ownerCredential, label: "Restarted Space B",
  });
  const reauthBSession = await waitFor(async () => input.commandGate.sessionAt(reauthBIndex),
    "reauthenticated owner session in local Space B");
  assert(reauthBSession);
  assertSecretRotated(reauthASession, input.initialUiSessionIds[0],
    "A reauthentication did not issue a fresh product session");
  assertSecretRotated(reauthBSession, input.initialUiSessionIds[1],
    "B reauthentication did not issue a fresh product session");

  const newBindings = await waitFor(async () => {
    const bindings = await readNativeBindings(input.browserUserDataDir);
    const bindingA = bindings.find(value => value.productSpaceId === a.productSpaceId);
    const binding = bindings.find(value => value.productSpaceId === b.productSpaceId);
    return bindingA && bindingA.nativeInstanceId !== oldNativeInstance &&
      bindingA.channelToken !== oldBindingA.channelToken &&
      bindingA.runtimeGeneration > oldBindingA.runtimeGeneration &&
      binding && binding.nativeInstanceId !== oldNativeInstance &&
      binding.channelToken !== oldBChannel && binding.runtimeGeneration > input.expectedRuntimeGeneration
      ? bindings : undefined;
  }, "native A and B automatic reattach after owner sign-in", 30_000);
  assert(newBindings);
  const newBindingA = newBindings.find(binding => binding.productSpaceId === a.productSpaceId);
  const newBindingB = newBindings.find(binding => binding.productSpaceId === b.productSpaceId);
  assert(newBindingA && newBindingB);
  assert.notEqual(newBindingB.nativeInstanceId, oldNativeInstance,
    "Browser restart reused the old native instance ID");
  assert.equal(newBindingA.nativeInstanceId, newBindingB.nativeInstanceId,
    "Reattached Spaces do not belong to the relaunched browser process");
  assert.notEqual(newBindingA.nativeInstanceId, oldBindingA.nativeInstanceId,
    "A reattachment retained the old browser instance identity");
  assertSecretRotated(newBindingA.channelToken, oldBindingA.channelToken,
    "Browser restart did not rotate A's native channel token");
  assert(newBindingA.runtimeGeneration > oldBindingA.runtimeGeneration,
    "Browser restart did not advance A's runtime generation");
  assert.equal(newBindingA.localSpaceId, a.localSpaceId, "A profile identity changed after browser restart");
  assert.equal(newBindingA.profileRef, oldBindingA.profileRef, "A profile path changed after browser restart");
  assertSecretRotated(newBindingB.channelToken, oldBChannel,
    "Browser restart did not rotate B's native channel token");
  assert(newBindingB.runtimeGeneration > input.expectedRuntimeGeneration,
    "Browser restart did not advance B's runtime generation");
  assert.equal(newBindingB.localSpaceId, b.localSpaceId, "B profile identity changed after browser restart");

  const staleChannel = await input.gatewayFetch(new URL("/product/native-spaces/pending", input.productOrigin), {
    method: "POST",
    headers: {
      authorization: `Bearer ${reauthBSession}`,
      "content-type": "application/json",
      "x-cloud-chrome-native-bridge": input.bridgeToken,
    },
    body: JSON.stringify({
      channelToken: oldBChannel,
      localSpaceId: newBindingB.localSpaceId,
      profileRef: newBindingB.profileRef,
      nativeInstanceId: newBindingB.nativeInstanceId,
    }),
    credentials: "omit", redirect: "error", signal: AbortSignal.timeout(15_000),
  });
  assert.equal(staleChannel.status, 403, "Prior browser channel remained authorized after process restart");
  assert.equal((await staleChannel.json() as { errorCode?: string }).errorCode, "NOT_AUTHORIZED");

  const oldAgentSpace = new SpaceHandle(input.client, b.productSpaceId,
    input.expectedAgentEpoch, input.expectedRuntimeGeneration);
  const staleAgentReceipt = await oldAgentSpace.page(input.expectedPageId,
    input.expectedDocumentGeneration).goto(new URL("/stale-after-browser-restart-b", input.fixtureUrl).href);
  assert.equal(staleAgentReceipt.status, "failed",
    "Old agent epoch remained able to control B after browser process restart");
  assert(["LEASE_STALE", "RUNTIME_REPLACED", "NOT_AUTHORIZED"].includes(String(staleAgentReceipt.errorCode)),
    "Old agent request did not fail with an authority or runtime fence");
  const staleBrowserRestartRequests = await (await fetch(new URL("/observations", input.fixtureUrl), {
    cache: "no-store", credentials: "omit", redirect: "error",
  })).json() as { stalePathRequests?: Record<string, number> };
  assert.equal(staleBrowserRestartRequests.stalePathRequests?.["/stale-after-browser-restart-b"], undefined,
    "A stale agent navigation reached B's ordinary website after browser restart");
  const oldOwnerSpaces = await productJson(input.gatewayFetch, input.productOrigin, "/product/spaces", reauthBSession) as Array<{
    id: string; location?: string; lease?: {
      holder: string; heldByYou?: boolean; epoch: number; runtimeGeneration: number;
    };
  }>;
  const aSpace = oldOwnerSpaces.find(space => space.id === a.productSpaceId);
  const bSpaceAfterRestart = oldOwnerSpaces.find(space => space.id === b.productSpaceId);
  assert(aSpace && bSpaceAfterRestart, "Browser restart removed a product Space membership");
  assert.equal(aSpace.location, "local");
  assert.equal(bSpaceAfterRestart.location, "local");
  assert.equal(aSpace.lease?.holder, "human", "A's owner membership or human lease was lost");
  assert.equal(aSpace.lease?.heldByYou, true, "A's restarted native profile is not controlled by its owner");
  assert.equal(aSpace.lease?.runtimeGeneration, newBindingA.runtimeGeneration,
    "A's native reattachment does not match the current runtime generation");
  assert.equal(bSpaceAfterRestart.lease?.holder, "human",
    "Native process reattach did not restore B to its owner human lease");
  assert.equal(bSpaceAfterRestart.lease?.heldByYou, true,
    "B's restarted native profile is not controlled by its owner");
  assert(bSpaceAfterRestart.lease!.epoch > input.expectedAgentEpoch);
  assert.equal(bSpaceAfterRestart.lease!.runtimeGeneration, newBindingB.runtimeGeneration);

  const agentSpaces = await productJson(input.gatewayFetch, input.productOrigin, "/product/spaces", input.agentSessionId) as Array<{
    id: string;
  }>;
  assert(agentSpaces.some(space => space.id === b.productSpaceId),
    "B's agent membership did not survive the browser process restart");
  assert(!agentSpaces.some(space => space.id === a.productSpaceId),
    "A's private local Space was unexpectedly granted to the agent");

  const localFixtureUrl = new URL("/local-space", input.fixtureUrl).href;
  const tabA = await openOrdinaryTabFromNativeUi(cdpA, input.pages, input.connect,
    localFixtureUrl, restarted.device);
  input.track(tabA);
  const tabB = await openOrdinaryTabFromNativeUi(cdpB, input.pages, input.connect,
    localFixtureUrl, restarted.device);
  input.track(tabB);
  await tabA.call("Page.navigate", { url: new URL("/account", input.fixtureUrl).href });
  await tabB.call("Page.navigate", { url: new URL("/account", input.fixtureUrl).href });
  assert.equal(await waitFor(async () => {
    const title = await evaluate<string>(tabA, "document.title");
    return title === "Fixture account a" ? title : undefined;
  }, "A's browser profile account cookie after process restart"), "Fixture account a");
  assert.equal(await waitFor(async () => {
    const title = await evaluate<string>(tabB, "document.title");
    return title === "Fixture account b" ? title : undefined;
  }, "B's browser profile account cookie after process restart"), "Fixture account b");

  await tabB.call("Page.navigate", { url: new URL("/second", input.fixtureUrl).href });
  await waitFor(async () => (await evaluate<string>(tabB, "document.title")) === "Second document",
    "actual ordinary B page after browser process restart");
  const ownerClientFor = (sessionId: string): CloudChromeClient => new CloudChromeClient(
    new HttpCommandTransport({
      endpoint: new URL("/product/commands", input.productOrigin).href,
      fetch: Object.assign((url: RequestInfo | URL, init?: RequestInit | BunFetchRequestInit) => {
        const headers = new Headers(init?.headers);
        headers.set("authorization", `Bearer ${sessionId}`);
        return input.gatewayFetch(url, { ...init, headers, credentials: "omit", redirect: "error" });
      }, { preconnect: fetch.preconnect }),
    })
  );
  const restartedASpace = new SpaceHandle(ownerClientFor(reauthASession), a.productSpaceId,
    aSpace.lease!.epoch, newBindingA.runtimeGeneration);
  const restartedBSpace = new SpaceHandle(ownerClientFor(reauthBSession), b.productSpaceId,
    bSpaceAfterRestart.lease!.epoch, newBindingB.runtimeGeneration);

  const waitForNativeReadyAuthority = async (
    sessionId: string,
    binding: { channelToken: string; localSpaceId: string; productSpaceId: string;
      profileRef: string; nativeInstanceId: string; runtimeGeneration: number },
    expectedEpoch: number,
    label: string,
  ): Promise<void> => {
    const spaces = await productJson(input.gatewayFetch, input.productOrigin,
      "/product/spaces", sessionId) as Array<{
        id: string; lease?: { heldByYou?: boolean; epoch?: number; runtimeGeneration?: number };
      }>;
    const ownerSpace = spaces.find(space => space.id === binding.productSpaceId);
    assert(ownerSpace, `${label} reauthenticated profile cannot list its restored native Space`);
    assert.equal(ownerSpace?.lease?.heldByYou, true,
      `${label} reauthenticated profile does not own its restored native Space`);
    assert.equal(ownerSpace.lease?.epoch, expectedEpoch,
      `${label} owner session sees a different restored lease epoch`);
    assert.equal(ownerSpace.lease?.runtimeGeneration, binding.runtimeGeneration,
      `${label} owner session sees a different restored runtime generation`);

    let lastObservation = "no poll response";
    try {
      await waitFor(async () => {
        const response = await input.gatewayFetch(
          new URL("/product/native-spaces/pending", input.productOrigin), {
            method: "POST",
            headers: {
              authorization: `Bearer ${sessionId}`,
              "content-type": "application/json",
              "x-cloud-chrome-native-bridge": input.bridgeToken,
            },
            body: JSON.stringify({
              channelToken: binding.channelToken,
              localSpaceId: binding.localSpaceId,
              profileRef: binding.profileRef,
              nativeInstanceId: binding.nativeInstanceId,
            }),
            credentials: "omit",
            redirect: "error",
            signal: AbortSignal.timeout(15_000),
          }
        );
        const body = await response.json() as {
          errorCode?: string;
          lease?: { spaceId?: string; holder?: string; epoch?: number;
            runtimeGeneration?: number; expiresAtMs?: number } | null;
          transitions?: unknown[];
        };
        if (response.status !== 200) {
          lastObservation = `http_${response.status}:${body.errorCode ?? "unknown"}`;
          if (body.errorCode === "RUNTIME_REPLACED" || body.errorCode === "LEASE_STALE") return;
          assert.equal(response.status, 200, `${label} native poll rejected (${lastObservation})`);
        }
        const lease = body.lease;
        if (Array.isArray(body.transitions) && body.transitions.length > 0) {
          lastObservation = `pending_transitions:${body.transitions.length}`;
          return;
        }
        if (!lease || lease.spaceId !== binding.productSpaceId || lease.holder !== "human" ||
            lease.epoch !== expectedEpoch || lease.runtimeGeneration !== binding.runtimeGeneration ||
            !Number.isFinite(lease.expiresAtMs) || lease.expiresAtMs! <= Date.now()) {
          lastObservation = "current_lease_not_ready";
          return;
        }
        lastObservation = "ready";
        return lease;
      }, `${label} current-generation native authority`, 20_000);
    } catch (error) {
      throw new Error(`${label} native reattachment did not become ready (${lastObservation})`, { cause: error });
    }
  };

  await Promise.all([
    waitForNativeReadyAuthority(reauthASession, newBindingA, aSpace.lease!.epoch, "A"),
    waitForNativeReadyAuthority(reauthBSession, newBindingB, bSpaceAfterRestart.lease!.epoch, "B"),
  ]);
  const [ownerAPages, ownerBPages] = await Promise.all([
    restartedASpace.listPages(), restartedBSpace.listPages(),
  ]);
  for (const [label, pages] of [["A", ownerAPages], ["B", ownerBPages]] as const) {
    assert.equal(pages.status, "failed",
      `${label}'s human owner unexpectedly used the agent-only native pages command`);
    assert.equal(pages.errorCode, "NOT_AUTHORIZED",
      `${label}'s human-owned native pages command did not preserve the agent-lease guard`);
  }
  const foreignAgentA = new SpaceHandle(input.client, a.productSpaceId,
    aSpace.lease!.epoch, newBindingA.runtimeGeneration);
  await expectHttpCommandDenied(
    () => foreignAgentA.listPages(), 403, "NOT_AUTHORIZED",
    "B-only agent read of A after browser restart",
  );
  const humanHeldAgentB = new SpaceHandle(input.client, b.productSpaceId,
    bSpaceAfterRestart.lease!.epoch, newBindingB.runtimeGeneration);
  const humanHeldAgentPages = await humanHeldAgentB.listPages();
  assert.equal(humanHeldAgentPages.status, "failed",
    "The previous B agent kept page access after restart restored human ownership");
  assert.equal(humanHeldAgentPages.errorCode, "NOT_AUTHORIZED",
    "B's human lease did not fence the prior agent session");

  const aName = catalog.get(a.localSpaceId);
  const bName = catalog.get(b.localSpaceId);
  assert(aName && bName, "Restarted native Space names were not restored");
  const aRestoredTabTitle = "Restarted native profile A human input";
  const bRestoredTabTitle = "Restarted native profile B human input";
  assert.equal(await evaluate<string>(tabA,
    `(() => { document.title = ${JSON.stringify(aRestoredTabTitle)}; return document.title; })()`),
  aRestoredTabTitle);
  assert.equal(await evaluate<string>(tabB,
    `(() => { document.title = ${JSON.stringify(bRestoredTabTitle)}; return document.title; })()`),
  bRestoredTabTitle);
  function readFocusedWindowId(): number | undefined {
    const windowId = Number(restarted.device.focusedWindow());
    return Number.isSafeInteger(windowId) && windowId > 0 ? windowId : undefined;
  }
  function focusedWindowId(): number {
    const windowId = readFocusedWindowId();
    assert(windowId !== undefined, "Could not identify the focused native profile window");
    return windowId;
  }
  async function focusedWindowFor(
    tab: CdpConnection,
    tabTitle: string,
    label: string,
  ): Promise<number> {
    await tab.call("Page.bringToFront");
    await waitFor(async () => restarted.device.tabCenter(tabTitle),
      `${label} ordinary tab in its native focused window`);
    return focusedWindowId();
  }
  const aWindowId = await focusedWindowFor(tabA, aRestoredTabTitle, "A");
  const bWindowId = await focusedWindowFor(tabB, bRestoredTabTitle, "B");
  assert.notEqual(aWindowId, bWindowId,
    "Restarted A and B do not have distinct native profile windows");

  async function selectRestoredSpace(
    sourceTab: CdpConnection,
    sourceTabTitle: string,
    sourceWindowId: number,
    destinationName: string,
    expectedWindowId: number,
    label: string,
  ): Promise<void> {
    await sourceTab.call("Page.bringToFront");
    await waitFor(async () => readFocusedWindowId() === sourceWindowId,
      `${label} known source native profile window activation`);
    await waitFor(async () => restarted.device.tabCenter(sourceTabTitle),
      `${label} source tab in its native focused window`);
    assert.equal(focusedWindowId(), sourceWindowId,
      `${label} inspected the sidebar before the known source profile window was focused`);
    assert.notEqual(sourceWindowId, expectedWindowId,
      `${label} was already focused before sidebar selection`);
    const button = await waitFor(async () => restarted.device.buttonCenter(
      destinationName + " (human control)", destinationName,
    ), `${label} human-owned Space button in the native sidebar`);
    assert(button, `${label} human-owned Space button has no native accessibility bounds`);
    restarted.device.click(button.x, button.y);
    await waitFor(async () => focusedWindowId() === expectedWindowId,
      `${label} sidebar selection activated the existing profile window`);
    const expectedTabTitle = expectedWindowId === aWindowId ? aRestoredTabTitle : bRestoredTabTitle;
    await waitFor(async () => restarted.device.tabCenter(expectedTabTitle),
      `${label} destination tab in its native focused window`);
  }

  async function verifyRestartedHumanInput(
    tab: CdpConnection,
    account: "a" | "b",
    marker: string,
    expectedWindowId: number,
  ): Promise<void> {
    await tab.call("Page.navigate", { url: localFixtureUrl });
    await waitFor(async () => (await evaluate<string>(tab, "document.title")) ===
      "Local profile input fixture", `A/B ${account.toUpperCase()} trusted-input fixture`);
    const geometry = await evaluate<{ width: number; height: number; rect: {
      left: number; top: number; right: number; bottom: number;
    } }>(tab, `(() => { const element=document.querySelector('#human-input'); const rect=element.getBoundingClientRect();
      return {width:innerWidth,height:innerHeight,rect:{left:rect.left,top:rect.top,right:rect.right,bottom:rect.bottom}}; })()`);
    assert(geometry.width > 0 && geometry.height > 0 &&
      geometry.rect.left <= 0 && geometry.rect.top <= 0 &&
      geometry.rect.right >= geometry.width && geometry.rect.bottom >= geometry.height,
    `Restarted ${account.toUpperCase()} human input fixture does not cover the visible page`);
    await waitFor(async () => readFocusedWindowId() === expectedWindowId,
      `Restarted ${account.toUpperCase()} profile activation before human input`);
    restarted.device.click(640, 430);
    await waitFor(async () => (await evaluate<string>(tab, "document.title")) ===
      "Local field focused [trusted true]",
    `trusted physical click in restarted ${account.toUpperCase()} human-owned profile`);
    restarted.device.type(marker);
    await waitFor(async () => (await evaluate<string>(tab, "document.title")) ===
      `Typed ${marker} [trusted true]`,
    `trusted physical typing in restarted ${account.toUpperCase()} human-owned profile`);
    assert.equal(await fixtureAccountTitle(tab), `Fixture account ${account}`,
      `Restarted ${account.toUpperCase()} human input changed its separate fixture account`);
    assert.equal(focusedWindowId(), expectedWindowId,
      `Restarted ${account.toUpperCase()} trusted input changed native window focus`);
  }

  await selectRestoredSpace(tabA, aRestoredTabTitle, aWindowId, bName, bWindowId, "A-to-B");
  await verifyRestartedHumanInput(tabB, "b", "restart-human-b", bWindowId);
  const bTitleAfterHumanInput = await evaluate<string>(tabB, "document.title");
  await selectRestoredSpace(tabB, bTitleAfterHumanInput, bWindowId, aName, aWindowId, "B-to-A");
  await verifyRestartedHumanInput(tabA, "a", "restart-human-a", aWindowId);
  assert.equal(await evaluate<string>(tabB, "document.title"), bTitleAfterHumanInput,
    "A's trusted human input affected B after sidebar profile selection");
  assert.equal(focusedWindowId(), aWindowId,
    "A's trusted human input escaped its selected native profile window");
  console.log("PASS native sidebar restored human-owned A/B windows; trusted input stayed in each selected profile; owner and stale-agent SDK commands were denied");
  const pairA: NativePairWindow = {
    cdp: cdpA,
    localTabCdp: tabA,
    productSpaceId: a.productSpaceId,
    localSpaceId: a.localSpaceId,
    runtimeGeneration: newBindingA.runtimeGeneration,
    epoch: aSpace.lease!.epoch,
  };
  const pairB: NativePairWindow = {
    cdp: cdpB,
    localTabCdp: tabB,
    productSpaceId: b.productSpaceId,
    localSpaceId: b.localSpaceId,
    runtimeGeneration: newBindingB.runtimeGeneration,
    epoch: bSpaceAfterRestart.lease!.epoch,
  };
  await assertRealNativeProfiles(input.browserUserDataDir, restarted.browserPid,
    input.chromeBinary, [pairA, pairB], localFixtureUrl);
  await tabA.call("Page.navigate", { url: new URL("/account", input.fixtureUrl).href });
  await tabB.call("Page.navigate", { url: new URL("/second", input.fixtureUrl).href });
  assert.equal(await waitFor(async () => {
    const title = await evaluate<string>(tabA, "document.title");
    return title === "Fixture account a" ? title : undefined;
  }, "A account restored after profile identity verification"), "Fixture account a");
  await waitFor(async () => (await evaluate<string>(tabB, "document.title")) === "Second document",
    "B document restored after profile identity verification");
  await tabA.call("Page.bringToFront");
  const focusedWindowBefore = restarted.device.focusedWindow();
  const currentHumanLease = bSpaceAfterRestart.lease!;
  const delegate = await postProductReceipt(input.gatewayFetch, input.productOrigin, "/product/control", reauthBSession, {
    spaceId: b.productSpaceId,
    operation: "delegate",
    subjectId: input.agentSubjectId,
    expectedEpoch: currentHumanLease.epoch,
    expectedRuntimeGeneration: newBindingB.runtimeGeneration,
    transitionId: crypto.randomUUID(),
  });
  assert.equal(delegate.status, 200, "Owner could not explicitly regrant B after browser restart");
  const regrantedLease = await delegate.json() as {
    holder: string; epoch: number; runtimeGeneration: number;
  };
  assert.equal(regrantedLease.holder, "agent");
  assert(regrantedLease.epoch > currentHumanLease.epoch);
  assert.equal(regrantedLease.runtimeGeneration, newBindingB.runtimeGeneration);

  const ownerBWhileAgentHeld = new SpaceHandle(ownerClientFor(reauthBSession),
    b.productSpaceId, regrantedLease.epoch, newBindingB.runtimeGeneration);
  const ownerBWhileAgentHeldPages = await ownerBWhileAgentHeld.listPages();
  assert.equal(ownerBWhileAgentHeldPages.status, "failed",
    "B's human owner bypassed the agent-only native command guard after regrant");
  assert.equal(ownerBWhileAgentHeldPages.errorCode, "NOT_AUTHORIZED",
    "B's native command guard did not reject the human owner while the agent held control");

  const regrantedSpace = new SpaceHandle(input.client, b.productSpaceId,
    regrantedLease.epoch, regrantedLease.runtimeGeneration);
  const refreshed = await regrantedSpace.listPages();
  assert.equal(refreshed.status, "applied",
    "Regranted agent could not refresh native B tabs after process restart");
  const summaries = (refreshed.result as { pages?: Array<{
    pageId: string; documentGeneration: number; url: string;
  }> }).pages;
  const bPage = summaries?.find(page => page.url === new URL("/second", input.fixtureUrl).href);
  assert(bPage, "Fresh native observation did not include B's real ordinary tab");
  const reattachedObservation = await regrantedSpace.page(bPage.pageId,
    bPage.documentGeneration).waitFor("text:Native B page marker", { timeoutMs: 10_000 });
  assert.equal(reattachedObservation.status, "applied");
  const observedPage = reattachedObservation.result as {
    matched?: unknown; text?: unknown;
    page?: { pageId?: unknown; documentGeneration?: unknown; url?: unknown };
  } | undefined;
  assert.equal(observedPage?.matched, true);
  assert.equal(observedPage?.text, "Native B page marker");
  assert.equal(observedPage?.page?.pageId, bPage.pageId);
  assert.equal(observedPage?.page?.documentGeneration, bPage.documentGeneration);
  assert.equal(observedPage?.page?.url, new URL("/second", input.fixtureUrl).href);

  const nextUrl = new URL("/after-browser-restart", input.fixtureUrl).href;
  const nextNavigation = await regrantedSpace.page(bPage.pageId,
    bPage.documentGeneration).goto(nextUrl);
  assert.equal(nextNavigation.status, "applied",
    "Regranted SDK navigation after fresh native B observation was not applied");
  await waitFor(async () => (await evaluate<string>(tabB, "document.title")) === "After browser restart",
    "SDK's post-restart navigation in B's ordinary local tab");
  assert.equal(await evaluate<string>(tabA, "document.title"), "Fixture account a",
    "Post-restart B navigation affected A's persisted account state");
  assert.equal(restarted.device.focusedWindow(), focusedWindowBefore,
    "Post-restart SDK navigation in B stole OS focus from A");

  const finalBPages = await regrantedSpace.listPages();
  assert.equal(finalBPages.status, "applied");
  const finalSummary = (finalBPages.result as { pages?: Array<{
    pageId: string; documentGeneration: number; url: string;
  }> }).pages?.find(page => page.pageId === bPage.pageId);
  assert(finalSummary && finalSummary.url === nextUrl &&
    finalSummary.documentGeneration > bPage.documentGeneration,
  "Post-restart navigation did not publish a fresh B document generation");

  console.log("PASS native browser-only restart: persisted A/B profiles and memberships, reauthenticated binding, old channel/agent denied, B reset to human lease, explicit regrant, fresh native AX observation, and next SDK navigation");
}

async function expectLeaseFenced(command: Promise<{
  status?: unknown; errorCode?: unknown;
}>, description: string): Promise<void> {
  let receipt: { status?: unknown; errorCode?: unknown };
  try {
    receipt = await command;
  } catch (error) {
    const response = error as { status?: unknown; body?: unknown };
    assert([403, 409].includes(Number(response.status)), `${description} failed for a non-authorization reason`);
    const body = response.body as { errorCode?: unknown } | undefined;
    assert(["LEASE_STALE", "NOT_AUTHORIZED"].includes(String(body?.errorCode)),
      `${description} did not report a lease fencing error`);
    return;
  }
  assert.equal(receipt.status, "failed", `${description} did not return a failed SDK receipt`);
  assert.equal(receipt.errorCode, "LEASE_STALE", `${description} receipt was not fenced by lease`);
}

async function assertCookieIsolation(a: CdpConnection, b: CdpConnection, fixtureUrl: string): Promise<void> {
  async function visit(cdp: CdpConnection, path: string, title: string) {
    await cdp.call("Page.navigate", { url: new URL(path, fixtureUrl).href });
    await waitFor(async () => (await evaluate<string>(cdp, "document.title")) === title,
      `ordinary local profile reached ${title}`);
  }
  await visit(a, "/account/a", "Fixture account a");
  await visit(b, "/account", "Fixture account none");
  await visit(b, "/account/b", "Fixture account b");
  await visit(a, "/account", "Fixture account a");
  await visit(b, "/account", "Fixture account b");
}

async function fixtureAccountTitle(cdp: CdpConnection): Promise<string> {
  return evaluate<string>(cdp, `fetch("/account", {cache:"no-store", credentials:"include"})
    .then(response => response.text())
    .then(html => new DOMParser().parseFromString(html, "text/html").title)`);
}

async function seedFixtureAccount(cdp: CdpConnection, account: "a" | "b"): Promise<string> {
  return evaluate<string>(cdp, `fetch("/account/${account}", {cache:"no-store", credentials:"include"})
    .then(response => response.text())
    .then(html => new DOMParser().parseFromString(html, "text/html").title)`);
}

async function assertRealNativeProfiles(
  userDataDir: string,
  browserPid: number,
  chromeBinary: string,
  windows: readonly [NativePairWindow, NativePairWindow],
  fixtureUrl: string,
): Promise<void> {
  assert(Number.isSafeInteger(browserPid) && browserPid > 0);
  let commandLine: string;
  if (process.platform === "darwin") {
    const processInfo = Bun.spawnSync(["/bin/ps", "-ww", "-p", String(browserPid), "-o", "command="]);
    assert.equal(processInfo.exitCode, 0, "Could not read the launched Mac browser process");
    commandLine = processInfo.stdout.toString();
  } else {
    commandLine = await readFile(`/proc/${browserPid}/cmdline`, "utf8");
  }
  assert(commandLine.includes(resolve(chromeBinary)), "Native browser PID does not match the Chromium binary");
  assert(commandLine.includes(`--user-data-dir=${userDataDir}`),
    "Native browser PID does not own the isolated test profile");
  const localState = JSON.parse(await readFile(join(userDataDir, "Local State"), "utf8")) as {
    cloud_chrome?: {
      local_spaces?: Array<{ id?: unknown; name?: unknown }>;
      native_space_bindings?: Array<{
        localSpaceId?: unknown; productSpaceId?: unknown; profileRef?: unknown;
        runtimeGeneration?: unknown; channelToken?: unknown;
      }>;
    };
  };
  const spaces = localState.cloud_chrome?.local_spaces ?? [];
  const bindings = localState.cloud_chrome?.native_space_bindings ?? [];
  const localIds = new Set(spaces.flatMap(space =>
    typeof space.id === "string" && typeof space.name === "string" && space.name.trim()
      ? [space.id] : []));
  for (const window of windows) {
    assert(window.localTabCdp, "Ordinary local profile tab was not opened through Chromium UI");
    assert(localIds.has(window.localSpaceId), "Native UI bound an unlisted local Space");
    const matches = bindings.filter(binding => binding.productSpaceId === window.productSpaceId);
    assert.equal(matches.length, 1, "Expected one browser-owned native binding for this product Space");
    const binding = matches[0]!;
    assert.equal(binding.localSpaceId, window.localSpaceId,
      "UI pairing status differs from the browser-owned binding");
    assert.equal(binding.runtimeGeneration, window.runtimeGeneration,
      "Native binding uses a different server runtime generation");
    assert(typeof binding.channelToken === "string" && binding.channelToken.length >= 32,
      "Native binding has no browser-owned bridge channel");
    const expectedProfile = join(userDataDir,
      "CloudSpace-" + createHash("sha256").update(window.localSpaceId).digest("hex").toUpperCase());
    assert.equal(await realpath(String(binding.profileRef)), await realpath(expectedProfile),
      "Native binding does not map to Chromium's derived local profile path");
    await access(join(expectedProfile, "Preferences"));

    await window.localTabCdp.call("Page.enable");
    await window.localTabCdp.call("Page.navigate", { url: "chrome://version/" });
    const profilePath = await waitFor(async () => {
      const path = await evaluate<string | undefined>(window.localTabCdp!,
        "document.querySelector('#profile_path')?.textContent?.trim()");
      return path || undefined;
    }, "native tab's chrome://version profile path");
    assert(profilePath);
    assert.equal(await realpath(profilePath), await realpath(expectedProfile),
      "Ordinary native tab did not run inside its paired Space profile");
    await window.localTabCdp.call("Page.navigate", { url: fixtureUrl });
    await waitFor(async () => (await evaluate<string>(window.localTabCdp!, "document.title")) ===
      "Local profile input fixture", "ordinary website restored in paired local profile");
  }
  assert.notEqual(windows[0].localSpaceId, windows[1].localSpaceId);
  assert.notEqual(
    join(userDataDir, "CloudSpace-" + createHash("sha256").update(windows[0].localSpaceId).digest("hex").toUpperCase()),
    join(userDataDir, "CloudSpace-" + createHash("sha256").update(windows[1].localSpaceId).digest("hex").toUpperCase()),
  );
}

interface PersistedNativeBinding {
  localSpaceId: string;
  productSpaceId: string;
  profileRef: string;
  runtimeGeneration: number;
  channelToken: string;
  nativeInstanceId: string;
}

async function readNativeBindings(userDataDir: string): Promise<PersistedNativeBinding[]> {
  const state = JSON.parse(await readFile(join(userDataDir, "Local State"), "utf8")) as {
    cloud_chrome?: { native_space_bindings?: Array<Record<string, unknown>> };
  };
  return (state.cloud_chrome?.native_space_bindings ?? []).flatMap(binding => {
    if (typeof binding.localSpaceId !== "string" || typeof binding.productSpaceId !== "string" ||
        typeof binding.profileRef !== "string" || typeof binding.runtimeGeneration !== "number" ||
        typeof binding.channelToken !== "string" || typeof binding.nativeInstanceId !== "string") {
      return [];
    }
    return [{
      localSpaceId: binding.localSpaceId,
      productSpaceId: binding.productSpaceId,
      profileRef: binding.profileRef,
      runtimeGeneration: binding.runtimeGeneration,
      channelToken: binding.channelToken,
      nativeInstanceId: binding.nativeInstanceId,
    }];
  });
}

function expectedProfilePath(userDataDir: string, localSpaceId: string): string {
  return join(userDataDir, "CloudSpace-" +
    createHash("sha256").update(localSpaceId).digest("hex").toUpperCase());
}

async function matchingLocalSpace(
  profilePaths: ReadonlyMap<string, string>, actualProfilePath: string,
): Promise<string | undefined> {
  const actual = await realpath(actualProfilePath);
  for (const [spaceId, profilePath] of profilePaths) {
    if (await realpath(profilePath) === actual) return spaceId;
  }
  return undefined;
}

async function openOrdinaryTabFromNativeUi(
  pairedViewer: CdpConnection,
  pages: () => Promise<NativePairPageTarget[]>,
  connect: (url: string) => Promise<CdpConnection>,
  fixtureUrl: string,
  device: SpaceWindowInput,
): Promise<CdpConnection> {
  const before = new Set((await pages()).map(page => page.id));
  await pairedViewer.call("Page.bringToFront");
  device.newTab();
  const newTab = await waitFor(async () => (await pages()).find(page =>
    !before.has(page.id) && page.type === "page"), "native New Tab in the paired profile");
  assert(newTab, "Native new-tab shortcut did not create an ordinary browser tab");
  device.address();
  device.type(fixtureUrl);
  device.enter();
  const target = await waitFor(async () => (await pages()).find(page =>
    page.id === newTab.id && page.url === fixtureUrl), "fixture URL in the native omnibox");
  assert(target);
  const cdp = await connect(target.webSocketDebuggerUrl);
  await cdp.call("Runtime.enable");
  await waitFor(async () => (await evaluate<string>(cdp, "document.title")) ===
    "Local profile input fixture", "ordinary local profile website");
  return cdp;
}

interface CdpConnection {
  socket: WebSocket;
  call(method: string, params?: object): Promise<Record<string, any>>;
}

async function evaluate<T>(cdp: CdpConnection, expression: string): Promise<T> {
  const response = await cdp.call("Runtime.evaluate", {
    expression, returnByValue: true, awaitPromise: true,
  });
  assert(!response.exceptionDetails, "Browser evaluation failed (expression redacted)");
  return response.result?.value as T;
}

async function waitFor<T>(condition: () => Promise<T>, description: string, timeoutMs = 20_000): Promise<T> {
  const deadline = Date.now() + timeoutMs;
  do {
    const result = await condition();
    if (result) return result;
    await Bun.sleep(75);
  } while (Date.now() < deadline);
  throw new Error("Timed out waiting for " + description);
}

async function clickElement(cdp: CdpConnection, selector: string): Promise<void> {
  await cdp.call("Page.bringToFront");
  const point = await waitFor(async () => evaluate<{ x: number; y: number } | undefined>(cdp, `(() => {
    const element = document.querySelector(${JSON.stringify(selector)});
    if (!element) throw new Error('Required native viewer control is missing');
    element.scrollIntoView({block: 'center', inline: 'center'});
    if (element.disabled || element.getAttribute('aria-disabled') === 'true') return;
    const rect = element.getBoundingClientRect();
    const x = (rect.left + rect.right) / 2;
    const y = (rect.top + rect.bottom) / 2;
    if (rect.width <= 0 || rect.height <= 0 || x < 0 || y < 0 ||
        x >= innerWidth || y >= innerHeight) return;
    const hit = document.elementFromPoint(x, y);
    if (hit !== element && !element.contains(hit)) return;
    return {x, y};
  })()`), "enabled and hit-tested native viewer control " + selector, 10_000);
  await cdp.call("Input.dispatchMouseEvent", { type: "mouseMoved", ...point });
  await cdp.call("Input.dispatchMouseEvent", { type: "mousePressed", ...point, button: "left", clickCount: 1 });
  await cdp.call("Input.dispatchMouseEvent", { type: "mouseReleased", ...point, button: "left", clickCount: 1 });
}

async function productJson(
  gatewayFetch: typeof fetch, origin: string, path: string, sessionId: string,
): Promise<unknown> {
  const response = await gatewayFetch(new URL(path, origin), {
    headers: { authorization: `Bearer ${sessionId}` }, credentials: "omit", redirect: "error",
    signal: AbortSignal.timeout(8_000),
  });
  assert.equal(response.status, 200, "Product API read failed");
  return response.json();
}

async function postProduct(
  gatewayFetch: typeof fetch, origin: string, path: string, sessionId: string, body: object,
): Promise<void> {
  const response = await gatewayFetch(new URL(path, origin), {
    method: "POST", headers: { authorization: `Bearer ${sessionId}`, "content-type": "application/json" },
    body: JSON.stringify(body), credentials: "omit", redirect: "error", signal: AbortSignal.timeout(30_000),
  });
  assert.equal(response.status, 200, "Product API mutation failed");
}

async function postProductReceipt(
  gatewayFetch: typeof fetch, origin: string, path: string, sessionId: string, body: object,
): Promise<Response> {
  return gatewayFetch(new URL(path, origin), {
    method: "POST", headers: { authorization: `Bearer ${sessionId}`, "content-type": "application/json" },
    body: JSON.stringify(body), credentials: "omit", redirect: "error", signal: AbortSignal.timeout(30_000),
  });
}
