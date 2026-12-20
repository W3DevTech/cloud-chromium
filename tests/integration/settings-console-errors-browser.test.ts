// chrome://settings, every section and subpage we added or changed, in a real headed CloudChromium on an X
// display: no JavaScript error, no failed assertion and no error in the console may appear while a page loads or
// while it is used. This is the check for "Assertion failed: Unreachable code hit" (shared.rollup.js), which was
// seen in the owner's log of a 155 build.
//
// The errors are collected over the DevTools protocol, from before the page starts (a tab is opened on about:blank,
// the Runtime, Log and Page domains are enabled, and only then is the address loaded): uncaught exceptions
// (Runtime.exceptionThrown), console.error and console.assert calls (Runtime.consoleAPICalled), and browser-side
// errors that the page reports (Log.entryAdded at level "error").
//
// Run under a display, with a C compiler for the XTest driver (clicks on the left menu are real mouse events):
//
//   SETTINGS_ERRORS_EVIDENCE=.agents/tasks/2026-12-20/08-release-fixes/evidence/settings-errors \
//   CLOUD_CHROME_TEST_CHROME_BINARY=/data/chromium-160/src/out/Release/CloudChromium \
//     xvfb-run -a -s '-screen 0 1400x900x24' bun test tests/integration/settings-console-errors-browser.test.ts
import { spawn, type ChildProcess } from "node:child_process";
import { mkdir, mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { afterAll, beforeAll, expect, test } from "bun:test";
import { connectCdp, type CdpConnection } from "../fixtures/native-cdp";

const chromePath = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
const evidenceDirectory = process.env.SETTINGS_ERRORS_EVIDENCE;
const runnable = process.platform === "linux" && chromePath !== undefined && (process.env.DISPLAY ?? "") !== "";

interface Target { id: string; type: string; url: string; webSocketDebuggerUrl: string }

let directory = "";
let browser: ChildProcess | undefined;
let debugPort = 0;
const report: Record<string, unknown>[] = [];

async function waitFor<T>(label: string, read: () => Promise<T | undefined> | T | undefined, timeoutMs = 20_000): Promise<T> {
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    const value = await read();
    if (value !== undefined) return value;
    await Bun.sleep(150);
  }
  throw new Error("timed out waiting for " + label);
}

/** A DEEP query over open shadow roots, as a source text that is put in front of a page script. */
const DEEP = `function deepAll(selector, root = document) {
  const found = [...root.querySelectorAll(selector)];
  for (const element of root.querySelectorAll('*')) if (element.shadowRoot) found.push(...deepAll(selector, element.shadowRoot));
  return found;
}`;

/**
 * With no network here (every name fails to resolve), the Search page asks for the search engines' icons and the
 * browser answers ERR_FAILED. That is the environment, not the page; every other message counts.
 */
const NO_NETWORK_ICON = /^log: Failed to load resource: net::ERR_FAILED chrome:\/\/image\/\?https?:\/\//;

/** Opens `url` in a fresh tab with error collection on from before the load; returns what was reported. */
async function visit(url: string, use?: (cdp: CdpConnection, evaluate: (expression: string) => Promise<unknown>) => Promise<void>): Promise<string[]> {
  const response = await fetch("http://127.0.0.1:" + debugPort + "/json/new?about:blank", { method: "PUT" });
  const target = await response.json() as Target;
  const cdp = await connectCdp(target.webSocketDebuggerUrl);
  const errors: string[] = [];
  cdp.socket.addEventListener("message", (event) => {
    const message = JSON.parse(event.data as string) as { method?: string; params?: Record<string, any> };
    const params = message.params ?? {};
    if (message.method === "Runtime.exceptionThrown") {
      const details = params.exceptionDetails ?? {};
      errors.push("exception: " + (details.exception?.description ?? details.text) + " at " + (details.url ?? "") + ":" + details.lineNumber);
    } else if (message.method === "Runtime.consoleAPICalled" && (params.type === "error" || params.type === "assert")) {
      errors.push("console." + params.type + ": " + (params.args ?? []).map((arg: any) => arg.value ?? arg.description ?? "").join(" "));
    } else if (message.method === "Log.entryAdded" && params.entry?.level === "error") {
      errors.push("log: " + params.entry.text + " " + (params.entry.url ?? "") + ":" + (params.entry.lineNumber ?? ""));
    }
  });
  const evaluate = async (expression: string) => {
    const result = await cdp.call("Runtime.evaluate", { expression, awaitPromise: true, returnByValue: true });
    if (result.exceptionDetails) errors.push("evaluate: " + (result.exceptionDetails.exception?.description ?? result.exceptionDetails.text));
    return result.result?.value;
  };
  try {
    await cdp.call("Runtime.enable");
    await cdp.call("Log.enable");
    await cdp.call("Page.enable");
    await cdp.call("Page.navigate", { url });
    await Bun.sleep(2500);
    if (use) await use(cdp, evaluate);
    await Bun.sleep(500);
    return errors.filter((error) => !NO_NETWORK_ICON.test(error));
  } finally {
    cdp.socket.close();
    await fetch("http://127.0.0.1:" + debugPort + "/json/close/" + target.id).catch(() => undefined);
  }
}

beforeAll(async () => {
  if (!runnable) return;
  directory = await mkdtemp(join(tmpdir(), "cloud-chromium-settings-errors-"));
  if (evidenceDirectory !== undefined) await mkdir(evidenceDirectory, { recursive: true });
  browser = spawn(chromePath!, [
    "--user-data-dir=" + join(directory, "profile"), "--no-first-run", "--no-default-browser-check", "--no-sandbox",
    "--password-store=basic", "--use-mock-keychain", "--window-position=0,0", "--window-size=1400,900",
    "--remote-debugging-port=0", "--remote-allow-origins=*", "--host-resolver-rules=MAP * ~NOTFOUND", "about:blank"
  ], { stdio: "ignore", env: process.env });
  debugPort = await waitFor("the DevTools port", async () => {
    const text = await readFile(join(directory, "profile", "DevToolsActivePort"), "utf8").catch(() => undefined);
    return text === undefined ? undefined : Number(text.split("\n")[0]);
  }, 60_000);
  await waitFor("the first page", async () => {
    const list = await (await fetch("http://127.0.0.1:" + debugPort + "/json/list")).json() as Target[];
    return list.find((target) => target.type === "page");
  }, 30_000);
  await Bun.sleep(1000);
});

afterAll(async () => {
  if (!runnable) return;
  browser?.kill("SIGTERM");
  if (evidenceDirectory !== undefined) await writeFile(join(evidenceDirectory, "results.json"), JSON.stringify(report, null, 2) + "\n");
  await rm(directory, { recursive: true, force: true });
});

/** Every settings route of this build: the ones upstream has and the ones we added or changed. */
const PAGES = [
  "", "cloudAccount", "labs", "appearance", "privacy", "privacy/clearBrowserData", "performance", "search",
  "onStartup", "languages", "downloads", "accessibility", "system", "reset", "autofill", "passwords", "payments",
  "addresses", "people", "syncSetup", "syncSetup/advanced", "manageProfile", "importData", "cookies", "security",
  "content", "content/all", "content/images", "content/javascript", "siteData", "defaultBrowser", "about",
  "clearBrowserData", "ai", "searchEngines", "help"
];

for (const page of PAGES) {
  test.skipIf(!runnable)("chrome://settings/" + page + " reports no error", async () => {
    const errors = await visit("chrome://settings/" + page);
    report.push({ page, errors });
    expect(errors).toEqual([]);
  }, 60_000);
}

test.skipIf(!runnable)("clicking through the left menu and the account page reports no error", async () => {
  const errors = await visit("chrome://settings/", async (_cdp, evaluate) => {
    const ids = await evaluate(`(() => { ${DEEP}
      return deepAll('a.menu-item').filter((a) => a.checkVisibility()).map((a) => a.id || a.getAttribute('href')); })()`) as string[];
    expect(ids.length).toBeGreaterThan(5);
    for (const id of ids) {
      await evaluate(`(() => { ${DEEP}
        const link = deepAll('a.menu-item').filter((a) => a.checkVisibility()).find((a) => (a.id || a.getAttribute('href')) === ${JSON.stringify(id)});
        link && link.click(); })()`);
      await Bun.sleep(700);
    }
    // Back and forward, and the search box (which walks every section).
    await evaluate("history.back()");
    await Bun.sleep(500);
    await evaluate("history.forward()");
    await Bun.sleep(500);
    await evaluate(`(() => { ${DEEP}
      const box = deepAll('cr-toolbar-search-field')[0]; if (!box) return;
      box.setValue('sync'); })()`);
    await Bun.sleep(1500);
  });
  report.push({ page: "menu-walk", errors });
  expect(errors).toEqual([]);
}, 120_000);
