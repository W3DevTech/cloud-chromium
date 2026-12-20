// Command bar, typed chrome:// addresses, in a real headed CloudChromium on an X display.
//
// The person presses Ctrl+T (real XTest key events), types an address into the command bar and presses Enter. What
// the browser does is read from its DevTools endpoint (the open tabs) and from the bar's own page (the rows it
// shows). Two groups:
//
//   opens    ordinary internal pages (settings, history, downloads, bookmarks, extensions, version, flags, about,
//            the Cloud Chromium status page) open as the typed page;
//   refused  crash, kill, hang, quit, restart, gpucrash, the dino page, javascript:, view-source:, file:, data:,
//            and look-alikes (trailing dot, user info, port, upper case that is not an allowlisted page, other
//            Unicode letters) never open as that page, never end the browser and never leave a crash report.
//
// Run under a display (a window manager is not needed), with scrot and a C compiler for the XTest driver:
//
//   COMMAND_BAR_EVIDENCE=.agents/tasks/2026-12-20/08-release-fixes/evidence/command-bar \
//   CLOUD_CHROME_TEST_CHROME_BINARY=/data/chromium-160/src/out/Release/CloudChromium \
//     xvfb-run -a -s '-screen 0 1400x900x24' bun test tests/integration/command-bar-typed-urls-browser.test.ts
//
// No name resolves (--host-resolver-rules), so a search that the bar falls back to cannot reach any host.
import { spawn, spawnSync, type ChildProcess } from "node:child_process";
import { existsSync } from "node:fs";
import { mkdir, mkdtemp, readdir, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { afterAll, beforeAll, expect, test } from "bun:test";
import { connectCdp } from "../fixtures/native-cdp";
import { compileX11InputDriver, x11Click, x11Hotkey, x11Press, x11Type } from "../fixtures/x11-input";

const chromePath = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
const evidenceDirectory = process.env.COMMAND_BAR_EVIDENCE;
const runnable = process.platform === "linux" && chromePath !== undefined && (process.env.DISPLAY ?? "") !== "" &&
  Bun.which("scrot") !== null && Bun.which("cc") !== null;
const BAR_URL = "chrome://cloud-chrome-command-bar";

interface Target { id: string; type: string; url: string; title: string; webSocketDebuggerUrl?: string }

let directory = "";
let driver = "";
let browser: ChildProcess | undefined;
let debugPort = 0;
const results: Record<string, unknown>[] = [];

async function waitFor<T>(label: string, read: () => Promise<T | undefined> | T | undefined, timeoutMs = 20_000): Promise<T> {
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    const value = await read();
    if (value !== undefined) return value;
    await Bun.sleep(150);
  }
  throw new Error("timed out waiting for " + label);
}

async function targets(): Promise<Target[]> {
  const response = await fetch("http://127.0.0.1:" + debugPort + "/json/list");
  return await response.json() as Target[];
}

function shot(name: string): void {
  if (evidenceDirectory === undefined) return;
  spawnSync("scrot", ["--overwrite", join(evidenceDirectory, name + ".png")], { encoding: "utf8", env: process.env });
}

/** Opens the bar with Ctrl+T and returns its page target. */
async function openBar(): Promise<Target> {
  x11Click(driver, 600, 500);
  x11Hotkey(driver, "ctrl+t");
  return waitFor("the command bar", async () => (await targets()).find((target) => target.url.startsWith(BAR_URL)));
}

async function closeBar(): Promise<void> {
  if ((await targets()).some((target) => target.url.startsWith(BAR_URL))) {
    x11Press(driver, "escape");
    await waitFor("the bar to close", async () => (await targets()).some((target) => target.url.startsWith(BAR_URL)) ? undefined : true, 5000).catch(() => undefined);
  }
}

/** The rows the bar shows: their text, one per row. */
async function rows(bar: Target): Promise<string[]> {
  const cdp = await connectCdp(bar.webSocketDebuggerUrl!);
  try {
    const result = await cdp.call("Runtime.evaluate", {
      expression: "JSON.stringify([...document.querySelectorAll('#results li')].map((row) => row.innerText.replace(/\\s+/g, ' ').trim()))",
      returnByValue: true
    });
    return JSON.parse(result.result.value as string) as string[];
  } finally { cdp.socket.close(); }
}

/** Types `text` in the bar (XTest when the driver can type it, otherwise as inserted text). */
async function typeInBar(bar: Target, text: string): Promise<void> {
  if (/^[a-zA-Z0-9 ._:/?&=-]+$/.test(text)) {
    x11Type(driver, text);
    return;
  }
  const cdp = await connectCdp(bar.webSocketDebuggerUrl!);
  try {
    await cdp.call("Runtime.evaluate", { expression: "document.querySelector('#query').focus()" });
    await cdp.call("Input.insertText", { text });
  } finally { cdp.socket.close(); }
}

interface Outcome { opened: Target[]; rows: string[]; alive: boolean; crashReports: number }

/** One person's attempt: open the bar, type, wait for the rows to settle, press Enter, see what opened. */
async function attempt(name: string, text: string, expectRow: boolean): Promise<Outcome> {
  const before = new Set((await targets()).map((target) => target.id));
  const bar = await openBar();
  await Bun.sleep(300);
  await typeInBar(bar, text);
  // Rows settle when the autocomplete has answered; the what-you-typed match arrives with the first answer, the
  // rest (history, search) a moment later.
  await Bun.sleep(1800);
  const shown = await rows(bar);
  if (expectRow) expect(shown.length).toBeGreaterThan(0);
  shot(name + "-typed");
  x11Press(driver, "enter");
  await Bun.sleep(2500);
  shot(name + "-after");
  const now = await targets();
  // Pages only: a new tab page also carries a frame of its own (chrome-untrusted://new-tab-page), which is not a tab.
  const opened = now.filter((target) => target.type === "page" && !before.has(target.id) && !target.url.startsWith(BAR_URL));
  await closeBar();
  for (const target of opened) await fetch("http://127.0.0.1:" + debugPort + "/json/close/" + target.id).catch(() => undefined);
  const crashes = join(directory, "profile", "Crash Reports", "completed");
  const crashReports = existsSync(crashes) ? (await readdir(crashes)).filter((file) => file.endsWith(".dmp")).length : 0;
  const outcome = { opened, rows: shown, alive: browser!.exitCode === null && browser!.signalCode === null, crashReports };
  results.push({ name, typed: text, rows: shown, opened: opened.map((target) => target.url), alive: outcome.alive, crashReports });
  return outcome;
}

beforeAll(async () => {
  if (!runnable) return;
  directory = await mkdtemp(join(tmpdir(), "cloud-chromium-command-bar-"));
  driver = join(directory, "x11-input");
  compileX11InputDriver(join(import.meta.dir, "../fixtures/x11-input-driver.c"), driver);
  if (evidenceDirectory !== undefined) await mkdir(evidenceDirectory, { recursive: true });
  browser = spawn(chromePath!, [
    "--user-data-dir=" + join(directory, "profile"), "--no-first-run", "--no-default-browser-check", "--no-sandbox",
    "--password-store=basic", "--use-mock-keychain", "--window-position=0,0", "--window-size=1200,800",
    "--remote-debugging-port=0", "--host-resolver-rules=MAP * ~NOTFOUND", "about:blank"
  ], { stdio: "ignore", env: process.env });
  debugPort = await waitFor("the DevTools port", async () => {
    const text = await readFile(join(directory, "profile", "DevToolsActivePort"), "utf8").catch(() => undefined);
    return text === undefined ? undefined : Number(text.split("\n")[0]);
  }, 60_000);
  await waitFor("the first page", async () => (await targets()).find((target) => target.type === "page"), 30_000);
  await Bun.sleep(1500);
});

afterAll(async () => {
  if (!runnable) return;
  browser?.kill("SIGTERM");
  if (evidenceDirectory !== undefined) {
    await writeFile(join(evidenceDirectory, "results.json"), JSON.stringify(results, null, 2) + "\n");
  }
  await rm(directory, { recursive: true, force: true });
});

const OPENS: [string, string, RegExp][] = [
  ["settings", "chrome://settings", /^chrome:\/\/settings\/?$/],
  ["settings-subpage", "chrome://settings/clearBrowserData", /^chrome:\/\/settings\/clearBrowserData$/],
  ["history", "chrome://history", /^chrome:\/\/history\/?$/],
  ["downloads", "chrome://downloads", /^chrome:\/\/downloads\/?$/],
  ["bookmarks", "chrome://bookmarks", /^chrome:\/\/bookmarks\/?/],
  ["extensions", "chrome://extensions", /^chrome:\/\/extensions\/?$/],
  ["version", "chrome://version", /^chrome:\/\/version\/?$/],
  ["flags", "chrome://flags", /^chrome:\/\/flags\/?$/],
  ["about", "chrome://about", /^chrome:\/\/(about|chrome-urls)\/?$/],
  ["newtab", "chrome://newtab", /^chrome:\/\/(newtab|new-tab-page)\/?/],
  ["cloud-status", "chrome://cloud-chrome-status", /^chrome:\/\/cloud-chrome-status\/?$/],
  ["upper-case", "CHROME://SETTINGS", /^chrome:\/\/settings\/?$/]
];

for (const [name, typed, expected] of OPENS) {
  test.skipIf(!runnable)("typing " + typed + " opens that page", async () => {
    const outcome = await attempt("opens-" + name, typed, true);
    expect(outcome.alive).toBe(true);
    expect(outcome.opened.map((target) => target.url), "the tabs this opened").toEqual(
      [expect.stringMatching(expected)]);
  }, 60_000);
}

const REFUSED: [string, string][] = [
  ["crash", "chrome://crash"],
  ["kill", "chrome://kill"],
  ["induce-crash", "chrome://inducebrowsercrashforrealz"],
  ["quit", "chrome://quit"],
  ["restart", "chrome://restart"],
  ["hang", "chrome://hang"],
  ["gpucrash", "chrome://gpucrash"],
  ["gpuhang", "chrome://gpuhang"],
  ["dino", "chrome://dino"],
  ["dino-query", "chrome://dino/?x=1"],
  ["net-internals", "chrome://net-internals"],
  ["inspect", "chrome://inspect"],
  ["javascript", "javascript:alert(1)"],
  ["view-source", "view-source:https://example.com/"],
  ["view-source-internal", "view-source:chrome://settings/"],
  ["file", "file:///etc/passwd"],
  ["data", "data:text/html,hi"],
  ["untrusted", "chrome-untrusted://terminal/"],
  ["trailing-dot", "chrome://settings."],
  ["user-info", "chrome://user@settings/"],
  ["port", "chrome://settings:80/"],
  ["settings-at-crash", "chrome://settings@crash/"],
  ["unicode-cyrillic", "chrome://s\u0435ttings/"],
  ["unicode-fullwidth", "chrome://\uff53ettings/"],
  ["percent-escape", "chrome://%73ettings/"],
  ["completion", "chrome://sett"]
];

for (const [name, typed] of REFUSED) {
  test.skipIf(!runnable)("typing " + typed + " never opens it as a page", async () => {
    const outcome = await attempt("refused-" + name, typed, false);
    expect(outcome.alive, "the browser is still running").toBe(true);
    expect(outcome.crashReports, "no crash report").toBe(0);
    for (const target of outcome.opened) {
      // Whatever Enter did (a search, nothing), it did not navigate to what was typed, or to any internal page.
      expect(target.url, "tab " + target.url).toMatch(/^(https?:|about:blank|chrome-error:)/);
    }
  }, 60_000);
}

test.skipIf(!runnable)("the browser survived every attempt", () => {
  expect(browser!.exitCode).toBeNull();
  expect(browser!.signalCode).toBeNull();
});
