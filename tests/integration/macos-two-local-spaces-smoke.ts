import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { mkdtemp, readFile, realpath, rm } from "node:fs/promises";
import { readdir } from "node:fs/promises";
import { tmpdir } from "node:os";
import { isAbsolute, join, relative, sep } from "node:path";
import { connectCdp, type CdpConnection, waitFor } from "../fixtures/native-cdp";
import { createLocalSpaceFromSidebar } from "../fixtures/native-two-space-journey";
import { macosBrowserInput } from "../fixtures/macos-input";
import type { SpaceWindowInput } from "../fixtures/space-window-input";

assert(process.platform === "darwin" && process.env.GITHUB_ACTIONS === "true",
  "This Space-window check requires a hosted Mac session");
const binary = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
assert(binary, "Select a test browser executable");

interface Target {
  id: string;
  type: string;
  url: string;
  webSocketDebuggerUrl: string;
}

const scratch = await mkdtemp(join(tmpdir(), "cloud-chromium-space-window-"));
const profileRoot = join(scratch, "profile");
let browser: ReturnType<typeof Bun.spawn> | undefined;
let browserCdp: CdpConnection | undefined;
const tracked: CdpConnection[] = [];

function track(connection: CdpConnection): CdpConnection {
  tracked.push(connection);
  return connection;
}

async function pages(port: number): Promise<Target[]> {
  const response = await fetch(`http://127.0.0.1:${port}/json/list`);
  assert(response.ok, "Could not query the disposable browser's target list");
  return await response.json() as Target[];
}

async function windowIdForTarget(targetId: string): Promise<number> {
  assert(browserCdp);
  const result = await browserCdp.call("Browser.getWindowForTarget", { targetId });
  assert(Number.isSafeInteger(result.windowId), "Chromium did not report a window for the page target");
  return result.windowId as number;
}

async function profilePath(target: Target): Promise<string> {
  const cdp = track(await connectCdp(target.webSocketDebuggerUrl));
  await cdp.call("Page.enable");
  await cdp.call("Runtime.enable");
  await cdp.call("Page.navigate", { url: "chrome://version/" });
  const result = await waitFor(async () => {
    const result = await cdp.call("Runtime.evaluate", {
      expression: "document.querySelector('#profile_path')?.textContent?.trim()",
      returnByValue: true,
    });
    return typeof result.result?.value === "string" && result.result.value.length
      ? result.result.value as string : undefined;
  }, "profile path for a native local Space window");
  assert(result);
  return result;
}

async function readCatalog(): Promise<Map<string, string>> {
  const state = JSON.parse(await readFile(join(profileRoot, "Local State"), "utf8")) as {
    cloud_chrome?: { local_spaces?: Array<{ id?: unknown; name?: unknown }> };
  };
  return new Map((state.cloud_chrome?.local_spaces ?? []).flatMap(space =>
    typeof space.id === "string" && typeof space.name === "string" && space.name.trim()
      ? [[space.id, space.name] as const] : []));
}

async function cloudProfileDirectories(): Promise<string[]> {
  return (await readdir(profileRoot, { withFileTypes: true }))
    .filter(entry => entry.isDirectory() && entry.name.startsWith("CloudSpace-"))
    .map(entry => entry.name).sort();
}

function expectedProfileDirectory(spaceId: string): string {
  return "CloudSpace-" + createHash("sha256").update(spaceId).digest("hex").toUpperCase();
}

try {
  browser = Bun.spawn([binary, `--user-data-dir=${profileRoot}`, "--remote-debugging-port=0",
    "--no-first-run", "--no-default-browser-check", "--force-renderer-accessibility", "chrome://version/"],
  { stdout: "ignore", stderr: "ignore" });
  const activePortPath = join(profileRoot, "DevToolsActivePort");
  const activePortValue = await waitFor(async () => {
    try {
      return Number((await readFile(activePortPath, "utf8")).split("\n", 1)[0]);
    } catch {
      return undefined;
    }
  }, "remote debugging endpoint");
  if (typeof activePortValue !== "number" || !Number.isSafeInteger(activePortValue) || activePortValue <= 0) {
    throw new Error("Browser wrote an invalid DevTools port");
  }
  const activePort = activePortValue;
  const version = await waitFor(async () => {
    try {
      const response = await fetch(`http://127.0.0.1:${activePort}/json/version`);
      return response.ok ? await response.json() as { webSocketDebuggerUrl?: string } : undefined;
    } catch {
      return undefined;
    }
  }, "browser-level DevTools endpoint");
  assert(version);
  assert(version.webSocketDebuggerUrl);
  browserCdp = track(await connectCdp(version.webSocketDebuggerUrl));
  const input = macosBrowserInput(scratch, browser.pid);

  let initialPages = await waitFor(async () => {
    const current = (await pages(activePort)).filter(target => target.type === "page");
    return current.length ? current : undefined;
  }, "initial browser page");
  assert(initialPages);
  const initialCatalog = await readCatalog();
  assert.equal(initialCatalog.size, 0, "Disposable browser must start with no local Spaces");
  assert.equal(new Set(await Promise.all(initialPages.map(target => windowIdForTarget(target.id)))).size, 1,
    "Disposable browser must start with one window");

  const createdA = await createLocalSpaceFromSidebar({
    browserUserDataDir: profileRoot,
    cdp: track(await connectCdp(initialPages[0]!.webSocketDebuggerUrl)),
    pages: () => pages(activePort),
    windowIdForTarget,
    device: input as SpaceWindowInput,
  });
  const createdB = await createLocalSpaceFromSidebar({
    browserUserDataDir: profileRoot,
    cdp: track(await connectCdp(createdA.page.webSocketDebuggerUrl)),
    pages: () => pages(activePort),
    windowIdForTarget,
    device: input as SpaceWindowInput,
  });
  assert.notEqual(createdA.id, createdB.id, "Sidebar creation must make two distinct local Spaces");

  const catalog = await readCatalog();
  assert.deepEqual(new Set(catalog.keys()), new Set([createdA.id, createdB.id]),
    "The profile catalog must contain exactly the two created local Spaces");
  const targets = await pages(activePort);
  const targetA = targets.find(target => target.id === createdA.page.id);
  const targetB = targets.find(target => target.id === createdB.page.id);
  assert(targetA && targetB, "Both created Space page targets must remain open");
  const cdpWindowA = await windowIdForTarget(targetA.id);
  const cdpWindowB = await windowIdForTarget(targetB.id);
  assert.notEqual(cdpWindowA, cdpWindowB, "The local Spaces must have separate Chromium windows");
  const profileA = await profilePath(targetA);
  const profileB = await profilePath(targetB);
  assert.notEqual(profileA, profileB, "The two Space windows must use distinct profile paths");
  const [canonicalRoot, canonicalProfileA, canonicalProfileB] = await Promise.all([
    realpath(profileRoot), realpath(profileA), realpath(profileB),
  ]);
  const profileARelative = relative(canonicalRoot, canonicalProfileA);
  const profileBRelative = relative(canonicalRoot, canonicalProfileB);
  assert(!isAbsolute(profileARelative) && profileARelative !== ".." &&
    !profileARelative.startsWith(".." + sep) && !isAbsolute(profileBRelative) &&
    profileBRelative !== ".." && !profileBRelative.startsWith(".." + sep),
    "Both Space profiles must belong to this disposable browser user-data directory");
  const expectedProfiles = [expectedProfileDirectory(createdA.id), expectedProfileDirectory(createdB.id)].sort();
  assert.deepEqual(await cloudProfileDirectories(), expectedProfiles,
    "The browser must have exactly the two profiles derived from the local Space catalog");
  assert.equal(canonicalProfileA, await realpath(join(profileRoot, expectedProfileDirectory(createdA.id))));
  assert.equal(canonicalProfileB, await realpath(join(profileRoot, expectedProfileDirectory(createdB.id))));
  console.log("Created two unpaired local Spaces through the native sidebar", {
    localSpaceIds: [createdA.id, createdB.id],
    profileDirectories: [expectedProfileDirectory(createdA.id), expectedProfileDirectory(createdB.id)],
    chromiumWindowIds: [cdpWindowA, cdpWindowB],
  });

  await track(await connectCdp(targetB.webSocketDebuggerUrl)).call("Page.bringToFront");
  await waitFor(async () => input.focusedWindow(), "B's pre-existing OS window");
  const osWindowB = input.focusedWindow();
  assert(osWindowB, "Could not identify B's pre-existing OS window");
  await track(await connectCdp(targetA.webSocketDebuggerUrl)).call("Page.bringToFront");
  await waitFor(async () => input.focusedWindow(), "A's active OS window");
  const osWindowA = input.focusedWindow();
  assert.notEqual(osWindowA, osWindowB, "The local Spaces must have different OS window identities");
  const pageCountBeforeSelection = (await pages(activePort)).filter(target => target.type === "page").length;
  const allWindowsBeforeSelection = new Set(await Promise.all(
    (await pages(activePort)).filter(target => target.type === "page")
      .map(target => windowIdForTarget(target.id))));
  const catalogBeforeSelection = await readCatalog();
  const profilesBeforeSelection = await cloudProfileDirectories();

  const nameB = catalog.get(createdB.id)!;
  const buttonB = input.buttonCenter(nameB, nameB + " (human control)");
  assert(buttonB, "A's sidebar must expose B as a local Space button");
  input.click(buttonB.x, buttonB.y);
  await waitFor(async () => input.focusedWindow() !== osWindowA &&
    input.focusedWindow() === osWindowB, "A's native sidebar selection to focus B's existing window");
  assert.equal(input.focusedWindow(), osWindowB,
    "Selecting B from A's sidebar must activate B's pre-existing OS window");
  assert.equal((await pages(activePort)).filter(target => target.type === "page").length,
    pageCountBeforeSelection, "Selecting B must not create another browser page");
  assert.deepEqual(new Set(await Promise.all((await pages(activePort)).filter(target => target.type === "page")
    .map(target => windowIdForTarget(target.id)))), allWindowsBeforeSelection,
  "Selecting B must not create another browser window");
  assert.deepEqual(await readCatalog(), catalogBeforeSelection,
    "Selecting B must not create a local Space or profile catalog entry");
  assert.deepEqual(await cloudProfileDirectories(), profilesBeforeSelection,
    "Selecting B must not create another local profile directory");
  console.log("PASS native A sidebar selection focused B's pre-existing window");

  const targetBNow = (await pages(activePort)).find(target => target.id === targetB.id);
  assert(targetBNow);
  await track(await connectCdp(targetBNow.webSocketDebuggerUrl)).call("Page.bringToFront");
  await waitFor(async () => input.focusedWindow() === osWindowB, "B's active OS window before selecting A");
  const buttonA = input.buttonCenter(catalog.get(createdA.id)!, catalog.get(createdA.id)! + " (human control)");
  assert(buttonA, "B's sidebar must expose A as a local Space button");
  input.click(buttonA.x, buttonA.y);
  await waitFor(async () => input.focusedWindow() === osWindowA,
    "B's native sidebar selection to focus A's existing window");
  assert.equal(input.focusedWindow(), osWindowA,
    "Selecting A from B's sidebar must activate A's pre-existing OS window");
  assert.equal((await pages(activePort)).filter(target => target.type === "page").length,
    pageCountBeforeSelection, "Selecting A must not create another browser page");
  assert.deepEqual(new Set(await Promise.all((await pages(activePort)).filter(target => target.type === "page")
    .map(target => windowIdForTarget(target.id)))), allWindowsBeforeSelection,
  "Selecting A must not create another browser window");
  assert.deepEqual(await readCatalog(), catalogBeforeSelection,
    "Selecting A must not create a local Space or profile catalog entry");
  assert.deepEqual(await cloudProfileDirectories(), profilesBeforeSelection,
    "Selecting A must not create another local profile directory");
  console.log("PASS native B sidebar selection focused A's pre-existing window");
  console.log("PASS selecting between two unpaired local Spaces reused their distinct windows and profiles");
} finally {
  for (const connection of tracked) connection.socket.close();
  if (browser && browser.exitCode === null) {
    browser.kill("SIGTERM");
    await Promise.race([browser.exited, Bun.sleep(5_000)]);
    if (browser.exitCode === null) browser.kill("SIGKILL");
    await browser.exited;
  }
  await rm(scratch, { recursive: true, force: true });
}
