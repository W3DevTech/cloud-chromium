#!/usr/bin/env bun
/**
 * Usability tour driver.
 *
 * Runs inside an X session (Xvfb + openbox, started by start-desktop.sh) while
 * record.sh films the display. Input goes through xdotool (trusted OS events);
 * results are read back from independent sources: X window queries, the
 * accessibility tree, DevTools target lists, Chromium's own Local State file
 * and the product API, never from the driver's own bookkeeping.
 *
 * Environment:
 *   CLOUD_CHROME_TEST_CHROME_BINARY  extracted fork binary (required)
 *   VNC_RUN_DIR                      raw run directory (required; contains video-start.json)
 *   VNC_COMMAND_BAR=true             pass the command bar flag and run its steps
 *   VNC_FIXTURE_DIR                  private native-login fixture (default ~/ci-fixture/native-login)
 *   VNC_TOUR_TIMEOUT_S               whole-tour watchdog (default 900)
 *   VNC_SCREEN                       expected screen geometry (default 1440x900)
 *   VNC_SANDBOX=1                    keep Chromium's sandbox (default off on hosted runners)
 */
import { existsSync, mkdirSync, readdirSync, readFileSync, writeFileSync } from "node:fs";
import { homedir } from "node:os";
import { join, resolve } from "node:path";
import { spawnSync } from "node:child_process";
import {
  checkActiveTabSane, checkControlState, checkFocusFollows, checkNewWindow, checkSidebarVisible,
  checkSpaceListed, checkTabCount, checkTabOrder, checkTitle, checkWindowUsable, measureBlankness, type Verdict,
} from "./assertions";
import { runCommandBarSteps } from "./command-bar-steps";
import { focusedNode, spaceButtons } from "./lib/atspi";
import { BrowserProcess, binaryHasFeature, COMMAND_BAR_FEATURE, evaluate, readLocalSpaces } from "./lib/chrome";
import type { SpaceRef, TourContext } from "./lib/context";
import { ControlPlaneLog, EventLog } from "./lib/events";
import { serveTourPages } from "./lib/fixture-pages";
import { buildMeta } from "./lib/meta";
import { copyControlPlaneLog, fixtureSubject, loadFixture, ProductApi, startLeasePoller } from "./lib/product";
import { skip, TourRunner, verdict, type StepResult } from "./lib/tour-runner";
import { clickNamed, clickNode, escapeRegex, pollUntil, sleep, snapshot, waitSnapshot } from "./lib/ui";
import {
  activeWindowId, browserWindows, ewmhActiveWindow, focusedWindowId, grabGray, key, screenGeometry,
  screenshot, typeText,
} from "./lib/x11";
import { signInAndPairNativeProfile } from "../../../tests/fixtures/native-two-space-journey";

const startedAt = new Date();
const runDir = requiredEnv("VNC_RUN_DIR");
const binary = resolve(requiredEnv("CLOUD_CHROME_TEST_CHROME_BINARY"));
const commandBarRequested = process.env.VNC_COMMAND_BAR === "true";
const expectedScreen = process.env.VNC_SCREEN ?? "1440x900";
const watchdogMs = Number(process.env.VNC_TOUR_TIMEOUT_S ?? "900") * 1000;
const fixtureDir = process.env.VNC_FIXTURE_DIR ?? join(homedir(), "ci-fixture", "native-login");

function requiredEnv(name: string): string {
  const value = process.env[name];
  if (!value) {
    console.error(`${name} is required`);
    process.exit(2);
  }
  return value;
}

mkdirSync(runDir, { recursive: true });
const videoStartFile = join(runDir, "video-start.json");
const videoStartMs = existsSync(videoStartFile)
  ? (JSON.parse(readFileSync(videoStartFile, "utf8")) as { epochMs?: number }).epochMs
  : undefined;
const events = new EventLog({ dir: runDir, ...(videoStartMs === undefined ? {} : { videoStartMs }) });
const controlLog = new ControlPlaneLog(runDir, Date.now, videoStartMs);
const runner = new TourRunner({ runDir, events, screenshot, defaultTimeoutMs: 60_000 });
if (videoStartMs === undefined) events.note("tour", "video-start.json missing; tVideoMs will be null");

const commandBarDetected = commandBarRequested && binaryHasFeature(binary, COMMAND_BAR_FEATURE);
const fixture = loadFixture(fixtureDir);
const pages = serveTourPages();
const profileDir = join(runDir, "profile-throwaway");
mkdirSync(profileDir, { recursive: true });
mkdirSync(join(runDir, "crashes"), { recursive: true });

const sampler = startResourceSampler(runDir);
let crashed: string | undefined;
let hung = false;
let finished = false;

const fixtureArgs = fixture
  ? [
      `--ignore-certificate-errors-spki-list=${fixture.spkiPins}`,
      `--cloud-chrome-native-bridge-token-file=${fixture.bridgeTokenFile}`,
      `--cloud-chrome-remote-worker-origin=${fixture.productOrigin}`,
      `--cloud-chrome-product-origin=${fixture.productOrigin}`,
      `--cloud-chrome-product-issuer=${fixture.issuer.href.replace(/\/$/, "")}`,
    ]
  : [];
const browser = BrowserProcess.launch({
  binary,
  profileDir,
  crashDir: join(runDir, "crashes"),
  commandBar: commandBarDetected,
  sandbox: process.env.VNC_SANDBOX === "1",
  startUrl: "chrome://cloud-chrome-remote/",
  extraArgs: fixtureArgs,
}, join(runDir, "chrome.log"), process.env);
events.note("tour", "browser launched", { pid: browser.pid, commandBarRequested, commandBarDetected, fixtureAvailable: fixture !== undefined });
browser.child.on("exit", (code, signal) => {
  if (!finished) {
    crashed = `browser exited unexpectedly (code ${code ?? "none"}, signal ${signal ?? "none"})`;
    events.note("watchdog", crashed);
  }
});

const heartbeat = setInterval(async () => {
  if (finished || !browser.alive) return;
  const answered = (await browser.version(5_000)) !== undefined;
  if (!answered && !hung) {
    hung = true;
    events.note("watchdog", "DevTools stopped answering for more than 5 seconds");
  } else if (answered && hung) {
    hung = false;
    events.note("watchdog", "DevTools answers again");
  }
}, 10_000);

const watchdog = setTimeout(() => {
  events.note("watchdog", `tour exceeded ${watchdogMs / 1000}s`);
  events.step({
    stepId: "no_crash_or_hang", action: "whole-tour watchdog", expected: "tour completes within its time limit",
    actual: `watchdog fired after ${watchdogMs / 1000}s`, status: "fail", reason: "watchdog_timeout",
  });
  void shutdown(4);
}, watchdogMs);

const ctx: TourContext = {
  runner, browser, profileDir, pages, controlLog,
  ...(fixture ? { fixture, api: new ProductApi(fixture) } : {}),
  commandBar: { requested: commandBarRequested, detected: commandBarDetected },
};

let stopLeasePoller: (() => void) | undefined;

try {
  await runTour();
} catch (error) {
  events.note("tour", "tour driver error", { error: error instanceof Error ? error.message.slice(0, 300) : "unknown" });
  await shutdown(1);
}
await shutdown(runner.failed().length === 0 && !crashed ? 0 : 1);

async function runTour(): Promise<void> {
  const { runner } = ctx;
  const pid = browser.pid;

  await runner.step({
    id: "desktop_ready", action: "Query the X display and window manager",
    expected: `display is ${expectedScreen} with an EWMH window manager`,
  }, async () => {
    const screen = screenGeometry();
    const wm = spawnSync("xprop", ["-root", "_NET_SUPPORTING_WM_CHECK"], { encoding: "utf8" }).stdout;
    const actual = `${screen.display} ${screen.width}x${screen.height}, window manager ${/window id #/.test(wm) ? "present" : "absent"}`;
    return verdict(`${screen.width}x${screen.height}` === expectedScreen && /window id #/.test(wm)
      ? { pass: true, actual }
      : { pass: false, reason: "desktop_not_ready", actual });
  });

  await runner.step({
    id: "browser_launch", action: "Launch the fork with a throwaway profile",
    expected: "the process stays alive and DevTools reports its version and a first page",
    requires: ["desktop_ready"], timeoutMs: 90_000,
  }, async () => {
    const version = await pollUntil(async () => browser.alive ? await browser.version(3_000) : undefined, 60_000, 500);
    if (!browser.alive) return verdict({ pass: false, reason: "browser_exited", actual: `browser exited with code ${browser.exitCode}` });
    if (!version) return verdict({ pass: false, reason: "no_devtools", actual: "DevTools never answered" });
    const first = await pollUntil(async () => (await browser.pages()).length > 0, 30_000, 500);
    return verdict(first
      ? { pass: true, actual: `${version.Browser}, ${(await browser.pages()).length} page target(s)` }
      : { pass: false, reason: "no_page", actual: "the browser has no page target" });
  });

  await runner.step({
    id: "window_visible_nonblank", action: "Find the browser window and sample its pixels",
    expected: "a mapped window of at least 800x600 whose pixels are not uniform",
    requires: ["browser_launch"], timeoutMs: 60_000,
  }, async () => {
    let windows = await pollUntil(() => { const found = browserWindows(pid); return found.length > 0 ? found : undefined; }, 30_000, 500) ?? [];
    let result: Verdict = { pass: false, reason: "no_visible_window", actual: "no window" };
    for (let attempt = 0; attempt < 20; attempt += 1) {
      windows = browserWindows(pid);
      const largest = [...windows].sort((a, b) => b.w * b.h - a.w * a.h)[0];
      let blankness;
      try { blankness = largest ? measureBlankness(grabGray(largest)) : undefined; } catch { blankness = undefined; }
      result = checkWindowUsable(windows, blankness);
      if (result.pass) break;
      await sleep(1_000);
    }
    return verdict(result);
  });

  await runner.step({
    id: "sidebar_visible_default", action: "Read the native accessibility tree of the active window",
    expected: "the Spaces group and Create local Space button are showing on the leading edge",
    requires: ["browser_launch"], timeoutMs: 60_000,
  }, async () => {
    const found = await waitSnapshot(pid, (window) => window !== undefined && checkSidebarVisible(window).pass, 40_000);
    if (found.error && !found.window) return verdict({ pass: false, reason: "a11y_unavailable", actual: `accessibility tree unavailable: ${found.error}` });
    return verdict(checkSidebarVisible(found.window));
  });

  await signInStep();

  await createSpaceStep("space_create_local", "first");

  await runner.step({
    id: "space_selector_lists_created", action: "Read the Space selector in the new Space window",
    expected: "the selector lists the created Space by name",
    requires: ["space_create_local"],
  }, async () => {
    const space = ctx.first!;
    const found = await waitSnapshot(pid, (window) => checkSpaceListed(window, space.name).pass, 20_000);
    const result = checkSpaceListed(found.window, space.name);
    const inCatalog = readLocalSpaces(profileDir).has(space.id);
    if (result.pass && !inCatalog) return verdict({ pass: false, reason: "not_in_catalog", actual: "listed in the sidebar but absent from Chromium's Local State" }, { spaceId: space.id });
    return verdict(result, { spaceId: space.id });
  });

  await controlSteps();

  await runner.step({
    id: "navigate_fixture_url", action: "Press Ctrl+L, type the fixture URL and press Enter",
    expected: "the page loads and its title is the fixture title",
    requires: ["space_create_local"], timeoutMs: 60_000,
  }, async () => {
    const target = await navigateActiveTab("a");
    if (!target) return verdict({ pass: false, reason: "navigation_failed", actual: "no page target reached the fixture URL" }, { spaceId: ctx.first?.id });
    const cdp = await browser.connect(target);
    const title = await pollUntil(async () => {
      const value = await evaluate<string>(cdp, "document.title");
      return value === pages.title("a") ? value : undefined;
    }, 15_000, 300) ?? await evaluate<string>(cdp, "document.title");
    cdp.socket.close();
    return verdict(checkTitle(title, pages.title("a")), { spaceId: ctx.first?.id, pageId: target.id });
  });

  let tabsBefore = 0;
  await runner.step({
    id: "new_tab", action: ctx.commandBar.detected ? "Click the New Tab button" : "Press Ctrl+T",
    expected: "one more page target exists and it can navigate",
    requires: ["navigate_fixture_url"], timeoutMs: 60_000,
  }, async () => {
    tabsBefore = (await browser.pages()).length;
    if (ctx.commandBar.detected) await clickNamed(pid, "push button", /^New Tab$/i);
    else key("ctrl+t");
    const added = await pollUntil(async () => (await browser.pages()).length > tabsBefore, 10_000, 300);
    const after = (await browser.pages()).length;
    const count = checkTabCount(tabsBefore, after, 1);
    if (!added || !count.pass) return verdict(count, { spaceId: ctx.first?.id });
    const target = await navigateActiveTab("c");
    return verdict(target
      ? { pass: true, actual: `${count.actual}; new tab navigated to the fixture` }
      : { pass: false, reason: "new_tab_cannot_navigate", actual: `${count.actual}; the new tab did not load the fixture` },
    { spaceId: ctx.first?.id, ...(target ? { pageId: target.id } : {}) });
  });

  await runner.step({
    id: "tab_close_active_sane", action: "Press Ctrl+W on the new tab",
    expected: "one tab fewer and exactly one remaining tab is selected",
    requires: ["new_tab"],
  }, async () => {
    key("ctrl+w");
    const closed = await pollUntil(async () => (await browser.pages()).length === tabsBefore, 10_000, 300);
    const remaining = await browser.pages();
    const count = checkTabCount(tabsBefore + 1, remaining.length, -1);
    if (!closed || !count.pass) return verdict(count, { spaceId: ctx.first?.id });
    const found = await waitSnapshot(pid, (window) => (window?.nodes.filter((node) => node.role === "page tab" && node.selected).length ?? 0) === 1, 10_000);
    const selected = found.window?.nodes.filter((node) => node.role === "page tab" && node.selected).map((node) => node.name) ?? [];
    return verdict(checkActiveTabSane(selected, remaining.map((page) => page.title)), { spaceId: ctx.first?.id });
  });

  await createSpaceStep("space_create_second", "second");

  await runner.step({
    id: "space_switch_focus_follows", action: "Click each Space's sidebar button in turn",
    expected: "the clicked Space's window becomes the active window and holds focus",
    requires: ["space_create_second"], timeoutMs: 90_000,
  }, async () => {
    const first = ctx.first!;
    const second = ctx.second!;
    const hops: Array<[SpaceRef, string]> = [[first, "first"], [second, "second"], [first, "first"]];
    const notes: string[] = [];
    for (const [target, label] of hops) {
      const found = await waitSnapshot(pid, (window) => spaceButtons(window).some((button) => button.name === target.name), 15_000);
      const button = spaceButtons(found.window).find((candidate) => candidate.name === target.name);
      if (!button) return verdict({ pass: false, reason: "space_button_missing", actual: `no sidebar button for the ${label} Space` });
      clickNode(button.node);
      const arrived = await pollUntil(() => activeWindowId() === target.windowId, 8_000, 250);
      const result = checkFocusFollows(activeWindowId(), focusedWindowId(), target.windowId);
      if (!arrived || !result.pass) return verdict({ ...result, pass: false, actual: `${label} hop: ${result.actual}` });
      if (ewmhActiveWindow() !== target.windowId) return verdict({ pass: false, reason: "wm_active_mismatch", actual: `${label} hop: the window manager reports another active window` });
      notes.push(`${label} ok`);
    }
    return verdict({ pass: true, actual: `three switches: ${notes.join(", ")}` }, { spaceId: first.id });
  });

  await runner.step({
    id: "keyboard_tab_order_sidebar", action: "Press Tab repeatedly and record the focused control each time",
    expected: "keyboard focus reaches the Create local Space button and a Space button",
    requires: ["space_create_second"], timeoutMs: 120_000,
  }, async () => {
    const trail: string[] = [];
    const expected = [/^Create local Space$/, new RegExp("^" + escapeRegex(ctx.first!.name))];
    for (let press = 0; press < 40; press += 1) {
      key("Tab");
      await sleep(150);
      const focused = focusedNode(snapshot(pid).window);
      trail.push(focused?.name ?? "");
      if (expected.every((pattern) => trail.some((name) => pattern.test(name)))) break;
    }
    return verdict(checkTabOrder(trail, expected));
  });

  await runCommandBarSteps(ctx);

  await runner.step({
    id: "no_crash_or_hang", action: "Check process liveness, DevTools responsiveness, crash dumps and pixels",
    expected: "the browser is alive and responsive, wrote no crash dump, and its window is not blank",
  }, async () => {
    if (crashed) return verdict({ pass: false, reason: "browser_crashed", actual: crashed });
    if (!browser.alive) return verdict({ pass: false, reason: "browser_exited", actual: "the browser is not running" });
    if (hung || (await browser.version(8_000)) === undefined) return verdict({ pass: false, reason: "browser_hung", actual: "DevTools did not answer within 8 seconds" });
    const dumps = readdirSafe(join(runDir, "crashes")).filter((name) => name.endsWith(".dmp"));
    if (dumps.length > 0) return verdict({ pass: false, reason: "crash_dump_written", actual: `${dumps.length} crash dump(s) were written` });
    const windows = browserWindows(pid);
    const largest = [...windows].sort((a, b) => b.w * b.h - a.w * a.h)[0];
    let blankness;
    try { blankness = largest ? measureBlankness(grabGray(largest)) : undefined; } catch { blankness = undefined; }
    return verdict(checkWindowUsable(windows, blankness));
  });
}

/** Sign in through the real Dex login form, pair a native product Space, and start the lease poller. */
async function signInStep(): Promise<void> {
  await runner.step({
    id: "signin_dex", action: "Click Sign in on the viewer page, complete the Dex form, pair a native Space",
    expected: "the viewer reports Signed in and pairs a local profile with a fresh product Space",
    requires: ["browser_launch"], timeoutMs: 150_000,
  }, async (): Promise<StepResult> => {
    const { fixture: config, api } = ctx;
    if (!config || !api) return skip("fixture_unavailable", `no private fixture found at ${fixtureDir}`);
    if (!process.env.NODE_EXTRA_CA_CERTS) return skip("fixture_unavailable", "NODE_EXTRA_CA_CERTS does not trust the fixture gateway");
    const owner = await api.authenticate(config.logins[0]!);
    const agentSubjectId = await fixtureSubject(config, 1);
    const productSpace = await api.createNativeSpace(owner.sessionId);
    const viewer = await pollUntil(async () => (await browser.pages()).find((page) => page.url === "chrome://cloud-chrome-remote/"), 30_000, 500);
    if (!viewer) return verdict({ pass: false, reason: "viewer_page_missing", actual: "chrome://cloud-chrome-remote/ is not open" });
    const cdp = await browser.connect(viewer);
    try {
      const pairing = await signInAndPairNativeProfile({
        cdp,
        connect: (url) => import("../../../tests/fixtures/native-cdp").then((module) => module.connectCdp(url)),
        pages: () => browser.pages(),
        issuer: config.issuer,
        credential: config.logins[0]!,
        productSpaceId: productSpace.spaceId,
        label: "tour",
      });
      const status = await evaluate<string>(cdp, "document.querySelector('#account-status').textContent");
      const name = readLocalSpaces(profileDir).get(pairing.localSpaceId);
      if (!status.startsWith("Signed in")) return verdict({ pass: false, reason: "not_signed_in", actual: "account status does not say Signed in" });
      if (!name) return verdict({ pass: false, reason: "paired_space_unnamed", actual: "the paired local Space has no name in Local State" });
      ctx.paired = { localSpaceId: pairing.localSpaceId, productSpaceId: pairing.productSpaceId, name, ownerSessionId: owner.sessionId, agentSubjectId };
      stopLeasePoller = startLeasePoller(api, owner.sessionId, controlLog);
      controlLog.append("transition", { action: "pair", epoch: pairing.epoch, runtimeGeneration: pairing.runtimeGeneration }, pairing.productSpaceId);
      return verdict({ pass: true, actual: `Signed in; paired ${name} at epoch ${pairing.epoch}` }, { spaceId: pairing.productSpaceId });
    } finally {
      cdp.socket.close();
    }
  });
}

/** Create a local Space from the sidebar button and prove it got its own window and catalog entry. */
async function createSpaceStep(id: "space_create_local" | "space_create_second", slot: "first" | "second"): Promise<void> {
  await runner.step({
    id, action: "Click Create local Space in the sidebar",
    expected: "exactly one new window and one new Space in Chromium's catalog",
    requires: ["sidebar_visible_default"], timeoutMs: 60_000,
  }, async () => {
    const pid = browser.pid;
    const windowsBefore = browserWindows(pid);
    const catalogBefore = readLocalSpaces(profileDir);
    await clickNamed(pid, "push button", "Create local Space");
    const appeared = await pollUntil(() => browserWindows(pid).length > windowsBefore.length, 20_000, 300);
    const windowsAfter = browserWindows(pid);
    const windowCheck = checkNewWindow(windowsBefore.map((window) => window.id), windowsAfter);
    const created = await pollUntil(() => {
      const added = [...readLocalSpaces(profileDir)].filter(([spaceId]) => !catalogBefore.has(spaceId));
      return added.length > 0 ? added : undefined;
    }, 10_000, 300);
    if (!appeared || !windowCheck.pass) return verdict(windowCheck);
    if (!created || created.length !== 1) return verdict({ pass: false, reason: "catalog_not_updated", actual: `${created?.length ?? 0} new catalog entries, expected 1` });
    const [spaceId, name] = created[0]!;
    const windowId = windowsAfter.find((window) => !windowsBefore.some((before) => before.id === window.id))!.id;
    await pollUntil(() => activeWindowId() === windowId, 8_000, 250);
    ctx[slot] = { id: spaceId, name, windowId };
    if (slot === "first") {
      const buttons = spaceButtons((await waitSnapshot(pid, (window) => spaceButtons(window).some((b) => b.name === name), 10_000)).window);
      ctx.baselineFirstState = buttons.find((button) => button.name === name)?.state ?? "none";
    } else {
      const target = await navigateActiveTab("b");
      if (!target) return verdict({ pass: false, reason: "second_space_navigation_failed", actual: "the second Space window could not load the fixture" }, { spaceId });
    }
    return verdict({ pass: true, actual: `${windowCheck.actual}; catalog gained ${name}` }, { spaceId });
  });
}

async function controlSteps(): Promise<void> {
  const pid = browser.pid;
  const labelCheck = async (expected: "human" | "agent", activeBefore: string | undefined): Promise<Verdict> => {
    const paired = ctx.paired!;
    const unaffected = [{ name: ctx.first!.name, state: ctx.baselineFirstState ?? "none" }];
    const found = await waitSnapshot(pid, (window) => checkControlState(window, paired.name, expected, unaffected).pass, 20_000);
    const result = checkControlState(found.window, paired.name, expected, unaffected);
    if (result.pass && activeWindowId() !== activeBefore) return { pass: false, reason: "focus_moved", actual: "updating the sidebar label moved window focus" };
    return result;
  };
  const currentLease = async () => {
    const paired = ctx.paired!;
    const lease = (await ctx.api!.listSpaces(paired.ownerSessionId)).find((space) => space.id === paired.productSpaceId)?.lease;
    if (!lease) throw new Error("the paired Space has no readable lease");
    return lease;
  };

  await runner.step({
    id: "control_indicator_human", action: "Read the paired Space's sidebar label and its product lease",
    expected: "the sidebar says human control and the product API agrees",
    requires: ["signin_dex", "space_selector_lists_created"], timeoutMs: 60_000,
  }, async () => {
    const lease = await currentLease();
    const label = await labelCheck("human", activeWindowId());
    if (lease.holder !== "human") return verdict({ pass: false, reason: "lease_not_human", actual: `product API reports holder ${lease.holder}` });
    return verdict(label.pass ? { pass: true, actual: `${label.actual}; product holder human at epoch ${lease.epoch}` } : label, { spaceId: ctx.paired!.productSpaceId });
  });

  let agentEpoch = 0;
  await runner.step({
    id: "control_delegate_agent_scoped", action: "Grant and delegate the paired Space to the agent account",
    expected: "only the paired Space shows agent control; the other Space and window focus are unchanged; the epoch advances",
    requires: ["control_indicator_human"], timeoutMs: 90_000,
  }, async () => {
    const { api, paired } = ctx;
    const before = await currentLease();
    const activeBefore = activeWindowId();
    await api!.grantAgent(paired!.ownerSessionId, paired!.productSpaceId, paired!.agentSubjectId);
    const lease = await api!.control(paired!.ownerSessionId, {
      operation: "delegate", spaceId: paired!.productSpaceId, subjectId: paired!.agentSubjectId,
      expectedEpoch: before.epoch, expectedRuntimeGeneration: before.runtimeGeneration,
    });
    controlLog.append("transition", { action: "delegate", holder: lease.holder, epoch: lease.epoch }, paired!.productSpaceId);
    agentEpoch = lease.epoch;
    if (lease.holder !== "agent" || lease.epoch <= before.epoch || lease.runtimeGeneration !== before.runtimeGeneration) {
      return verdict({ pass: false, reason: "delegate_not_fenced", actual: `holder ${lease.holder}, epoch ${before.epoch} -> ${lease.epoch}, generation ${before.runtimeGeneration} -> ${lease.runtimeGeneration}` });
    }
    const label = await labelCheck("agent", activeBefore);
    return verdict(label.pass ? { pass: true, actual: `${label.actual}; epoch ${before.epoch} -> ${lease.epoch}` } : label, { spaceId: paired!.productSpaceId });
  });

  await runner.step({
    id: "control_takeover_scoped", action: "Take the paired Space back as the human owner",
    expected: "the sidebar returns to human control for that Space only and the epoch advances again",
    requires: ["control_delegate_agent_scoped"], timeoutMs: 90_000,
  }, async () => {
    const { api, paired } = ctx;
    const before = await currentLease();
    const activeBefore = activeWindowId();
    const lease = await api!.control(paired!.ownerSessionId, {
      operation: "takeover", spaceId: paired!.productSpaceId,
      expectedEpoch: before.epoch, expectedRuntimeGeneration: before.runtimeGeneration,
    });
    controlLog.append("transition", { action: "takeover", holder: lease.holder, epoch: lease.epoch }, paired!.productSpaceId);
    if (lease.holder !== "human" || lease.epoch <= agentEpoch) {
      return verdict({ pass: false, reason: "takeover_not_fenced", actual: `holder ${lease.holder}, epoch ${agentEpoch} -> ${lease.epoch}` });
    }
    const label = await labelCheck("human", activeBefore);
    return verdict(label.pass ? { pass: true, actual: `${label.actual}; epoch ${agentEpoch} -> ${lease.epoch}` } : label, { spaceId: paired!.productSpaceId });
  });
}

/** Ctrl+L, type a fixture URL, Enter; returns the page target that reached it. */
async function navigateActiveTab(slug: "a" | "b" | "c") {
  const url = pages.url(slug);
  key("ctrl+l");
  await sleep(300);
  typeText(url);
  key("Return");
  return pollUntil(async () => (await browser.pages()).find((page) => page.url === url), 15_000, 300);
}

function readdirSafe(dir: string): string[] {
  try { return readdirSync(dir); } catch { return []; }
}

function startResourceSampler(dir: string): () => void {
  const header = "utc\tchrome_processes\tchrome_sum_rss_kib\tmem_total_kib\tmem_available_kib\troot_used_kib\tchrome_sum_cpu_seconds\n";
  const file = join(dir, "system.tsv");
  writeFileSync(file, header);
  // Counts chrome processes that descend from this tour driver, so only the visible browser is sampled.
  const pidFile = join(dir, "tour.pid");
  writeFileSync(pidFile, `${process.pid}\n`);
  const script = join(import.meta.dir, "..", "worker-resource-sample.sh");
  const sample = () => {
    const result = spawnSync("bash", [script, pidFile], { encoding: "utf8", timeout: 10_000 });
    if (result.status === 0) writeFileSync(file, result.stdout, { flag: "a" });
  };
  sample();
  const timer = setInterval(sample, 5_000);
  return () => { clearInterval(timer); sample(); };
}

async function shutdown(code: number): Promise<never> {
  if (finished) process.exit(code);
  finished = true;
  clearTimeout(watchdog);
  clearInterval(heartbeat);
  stopLeasePoller?.();
  sampler();
  try {
    if (fixture) copyControlPlaneLog(fixture.controlPlaneLog, controlLog);
    if (ctx.api && ctx.paired) await ctx.api.logout(ctx.paired.ownerSessionId);
  } catch { /* the control-plane log is best effort */ }
  await browser.stop();
  pages.stop();
  const meta = buildMeta({
    env: process.env, startedAt, chromeBinary: binary,
    commandBarRequested, commandBarDetected, fixtureAvailable: fixture !== undefined,
    screen: (() => { try { const s = screenGeometry(); return `${s.width}x${s.height}`; } catch { return null; } })(),
  });
  writeFileSync(join(runDir, "meta.json"), JSON.stringify(meta, null, 2) + "\n");
  process.exit(code);
}
