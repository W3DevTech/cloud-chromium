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

/** Creates a local Space only by clicking Chromium's native sidebar button. */
export async function createLocalSpaceFromSidebar(input: {
  browserUserDataDir: string;
  cdp: CdpConnection;
  pages(): Promise<NativePairPageTarget[]>;
  device: SpaceWindowInput;
}): Promise<{ id: string; page: NativePairPageTarget }> {
  await input.cdp.call("Page.bringToFront");
  const before = await readLocalSpaces(input.browserUserDataDir);
  const targetsBefore = new Set((await input.pages()).map(page => page.id));
  // The Create local Space button is in the left native sidebar. Probe only
  // its narrow column and verify the durable catalog changed after each click.
  let createdId: string | undefined;
  for (const y of [65, 95, 125, 155, 185, 215, 245]) {
    input.device.click(38, y);
    try {
      createdId = await waitFor(async () => {
        const after = await readLocalSpaces(input.browserUserDataDir);
        return after.find(id => !before.includes(id));
      }, "native sidebar Create local Space action", 700);
      if (createdId) break;
    } catch {
      // The next point remains within the native sidebar column; no browser
      // service or Local State write is used to create the profile.
    }
  }
  assert(createdId, "Native sidebar click did not create a durable local Space");
  const page = await waitFor(async () => (await input.pages()).find(target =>
    !targetsBefore.has(target.id) && target.type === "page"), "new native Space browser window", 20_000);
  assert(page, "Native local Space creation did not open a browser window");
  return { id: createdId, page };
}

async function readLocalSpaces(userDataDir: string): Promise<string[]> {
  const state = JSON.parse(await readFile(join(userDataDir, "Local State"), "utf8")) as {
    cloud_chrome?: { local_spaces?: Array<{ id?: unknown; name?: unknown }> };
  };
  return (state.cloud_chrome?.local_spaces ?? []).flatMap(space =>
    typeof space.id === "string" && typeof space.name === "string" && space.name.trim()
      ? [space.id] : []);
}

/** Signs in and pairs through the real native viewer UI and typed Mojo handler. */
export async function signInAndPairNativeProfile(input: {
  cdp: CdpConnection;
  connect(url: string): Promise<CdpConnection>;
  pages(): Promise<NativePairPageTarget[]>;
  issuer: URL;
  credential: FixtureLogin;
  productSpaceId: string;
}): Promise<NativePairWindow> {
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
    "document.querySelector('#account-status').textContent.startsWith('Signed in')"), "native product sign-in", 25_000);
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
  const pairingStatus = await waitFor(async () => {
    const status = await evaluate<string>(input.cdp,
      "document.querySelector('#native-pair-status').textContent");
    return status.startsWith("Paired local profile ") && !status.includes("waiting for a fresh control lease")
      ? status : undefined;
  }, "native profile pairing and initial control ACK", 30_000);
  assert(pairingStatus, "Native UI did not confirm pairing");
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

  await assertRealNativeProfiles(input.browserUserDataDir,
    input.browserPid, input.chromeBinary, input.windows, localFixtureUrl);

  const ownerSpaces = await productJson(input.productOrigin, "/product/spaces", input.ownerSessionId) as Array<{
    id: string; lease?: { epoch: number; runtimeGeneration: number; holder: string };
  }>;
  const bLease = ownerSpaces.find(space => space.id === b.productSpaceId)?.lease;
  assert(bLease && bLease.holder === "human", "B must start with an active human lease");
  await postProduct(input.productOrigin, "/product/membership", input.ownerSessionId, {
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

  const delegateResponse = await fetch(new URL("/product/control", input.productOrigin), {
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

  const gatedRequestId = Promise.withResolvers<string>();
  const gatedNavigationUrl = new URL("/stale-queued-b", input.fixtureUrl).href;
  const transport = new HttpCommandTransport({
    endpoint: new URL("/product/commands", input.productOrigin).href,
    fetch: async (url, init) => {
      const command = JSON.parse(init.body) as {
        requestId: string; method: string; params?: { url?: string };
      };
      if (command.method === "page.goto" && command.params?.url === gatedNavigationUrl) {
        await input.commandGate.arm(command.requestId);
        gatedRequestId.resolve(command.requestId);
      }
      const headers = new Headers(init?.headers);
      headers.set("authorization", `Bearer ${input.agentSessionId}`);
      return fetch(url, { ...init, headers, credentials: "omit", redirect: "error" });
    },
  });
  const client = new CloudChromeClient(transport);
  const bSpace = new SpaceHandle(client, b.productSpaceId, agentLease.epoch,
    bLease.runtimeGeneration);
  const list = await bSpace.listPages();
  assert.equal(list.status, "applied", "Agent SDK could not list B's pages after native ACK");
  const pages = (list.result as { pages?: Array<{
    pageId: string; documentGeneration: number; url: string;
  }> }).pages;
  const localPage = pages?.find(page => page.url === localFixtureUrl);
  assert(localPage, "SDK pages.list did not observe B's ordinary local website tab");
  let remotePage = bSpace.page(localPage.pageId, localPage.documentGeneration);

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
  assert.equal(await evaluate<string>(a.localTabCdp!, "document.title"), "Typed s2-human-a [trusted true]",
  "SDK navigation in B disturbed A's user page");
  assert.equal(input.device.focusedWindow(), focusBefore,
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
  const takeoverResponse = await fetch(new URL("/product/control", input.productOrigin), {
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
  await input.commandGate.release(queuedRequestId);
  await expectLeaseFenced(queuedCommand, "Queued stale B SDK navigation");
  const directStale = await remotePage.goto(new URL("/stale-after-takeover-b", input.fixtureUrl).href);
  assert.equal(directStale.status, "failed", "Direct stale B SDK command did not fail as a receipt");
  assert.equal(directStale.errorCode, "LEASE_STALE", "Direct stale B SDK receipt has the wrong fence code");
  assert.equal(await evaluate<string>(b.localTabCdp!, "document.title"), "Second document",
    "A fenced SDK command navigated B after takeover");
  const fixtureObservations = await (await fetch(new URL("/observations", input.fixtureUrl), {
    cache: "no-store", credentials: "omit", redirect: "error",
  })).json() as { stalePathRequests?: Record<string, number> };
  assert.deepEqual(fixtureObservations.stalePathRequests ?? {}, {},
    "A stale SDK navigation reached the ordinary website fixture");

  const redelegate = await postProductReceipt(input.productOrigin, "/product/control", input.ownerSessionId, {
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
  await visit(b, "/account/b", "Fixture account b");
  await visit(a, "/account", "Fixture account a");
  await visit(b, "/account", "Fixture account b");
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
  const point = await evaluate<{ x: number; y: number }>(cdp, `(() => {
    const element = document.querySelector(${JSON.stringify(selector)});
    if (!element) throw new Error('Required native viewer control is missing');
    const rect = element.getBoundingClientRect();
    return {x:(rect.left + rect.right) / 2, y:(rect.top + rect.bottom) / 2};
  })()`);
  await cdp.call("Input.dispatchMouseEvent", { type: "mouseMoved", ...point });
  await cdp.call("Input.dispatchMouseEvent", { type: "mousePressed", ...point, button: "left", clickCount: 1 });
  await cdp.call("Input.dispatchMouseEvent", { type: "mouseReleased", ...point, button: "left", clickCount: 1 });
}

async function productJson(origin: string, path: string, sessionId: string): Promise<unknown> {
  const response = await fetch(new URL(path, origin), {
    headers: { authorization: `Bearer ${sessionId}` }, credentials: "omit", redirect: "error",
    signal: AbortSignal.timeout(8_000),
  });
  assert.equal(response.status, 200, "Product API read failed");
  return response.json();
}

async function postProduct(origin: string, path: string, sessionId: string, body: object): Promise<void> {
  const response = await fetch(new URL(path, origin), {
    method: "POST", headers: { authorization: `Bearer ${sessionId}`, "content-type": "application/json" },
    body: JSON.stringify(body), credentials: "omit", redirect: "error", signal: AbortSignal.timeout(30_000),
  });
  assert.equal(response.status, 200, "Product API mutation failed");
}

async function postProductReceipt(
  origin: string, path: string, sessionId: string, body: object,
): Promise<Response> {
  return fetch(new URL(path, origin), {
    method: "POST", headers: { authorization: `Bearer ${sessionId}`, "content-type": "application/json" },
    body: JSON.stringify(body), credentials: "omit", redirect: "error", signal: AbortSignal.timeout(30_000),
  });
}
