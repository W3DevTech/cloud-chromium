import assert from "node:assert/strict";
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { connectCdp, waitFor } from "../fixtures/native-cdp";
import { macosBrowserInput } from "../fixtures/macos-input";

const directory = await mkdtemp(join(tmpdir(), "source-prompt-"));
const server = Bun.serve({ hostname: "127.0.0.1", port: 0, fetch() {
  return new Response(`<title>Beforeunload fixture</title><input id="draft"><button>Activate source</button>
    <script>window.onbeforeunload = event => { event.preventDefault(); event.returnValue = ""; }</script>`,
  { headers: { "content-type": "text/html" } });
}});
const profile = join(directory, "profile");
const browser = Bun.spawn([process.env.CLOUD_CHROME_TEST_CHROME_BINARY!, "--user-data-dir=" + profile,
  "--no-first-run", "--no-default-browser-check", "--force-renderer-accessibility", "--remote-allow-origins=*", "--remote-debugging-port=0",
  server.url.href], { stdout: "ignore", stderr: "ignore" });
try {
  const port = await waitFor(async () =>
    (await Bun.file(join(profile, "DevToolsActivePort")).text().catch(() => "")).split("\n")[0], "browser port");
  const origin = "http://127.0.0.1:" + port;
  const pages = async () => await (await fetch(origin + "/json/list")).json() as
    Array<{ id: string; url: string; webSocketDebuggerUrl: string }>;
  const target = await waitFor(async () => (await pages()).find(page => page.url === server.url.href), "local page");
  assert(target);
  const cdp = await connectCdp(target.webSocketDebuggerUrl);
  const spare = await (await fetch(origin + "/json/new?about:blank", { method: "PUT" })).json() as {id: string};
  await cdp.call("Page.enable");
  await cdp.call("Runtime.enable");
  await cdp.call("Page.bringToFront");
  const input = macosBrowserInput(directory, browser.pid);
  const button = await waitFor(async () => input.buttonCenter("Activate source"), "source button");
  assert(button);
  input.click(button.x, button.y);
  const activation = await cdp.call("Runtime.evaluate", { expression:
    "(document.querySelector('#draft').value = 'local draft', navigator.userActivation.hasBeenActive)" });
  assert.equal(activation.result.value, true);
  let prompts = 0;
  let dismissed = false;
  cdp.onEvent((method, params) => {
    if (method === "Page.javascriptDialogOpening" && params.type === "beforeunload") { prompts++; console.log("beforeunload opened", { hasBrowserHandler: params.hasBrowserHandler }); }
    if (method === "Page.javascriptDialogClosed") { console.log("dialog response", params.result); dismissed = params.result === false; }
  });
  input.closeTab();
  await waitFor(async () => prompts === 1, "first beforeunload prompt");
  const stay = await waitFor(async () => input.buttonCenter("Cancel", "Stay", "Stay on page"), "visible native Stay or Cancel button");
  assert(stay);
  input.click(stay.x, stay.y);
  await waitFor(async () => dismissed, "Cancel dismissed the native dialog");
  assert((await pages()).some(page => page.id === target.id && page.url === server.url.href));
  const draft = await cdp.call("Runtime.evaluate", { expression: "document.querySelector('#draft').value" });
  assert.equal(draft.result.value, "local draft");
  console.log("PASS physical Cancel preserved the original tab and its unsaved draft");
  input.closeTab();
  await waitFor(async () => prompts === 2, "second beforeunload prompt");
  assert((await pages()).some(page => page.id === target.id && page.url === server.url.href));
  const leave = await waitFor(async () => input.buttonCenter("Leave", "Leave site", "Leave page"), "visible native Leave button");
  assert(leave);
  input.click(leave.x, leave.y);
  await waitFor(async () => !(await pages()).some(page => page.id === target.id), "Leave confirmed actual source destruction");
  assert((await pages()).some(page => page.id === spare.id));
  console.log("PASS physical Leave closed only the confirmed source");
} finally {
  browser.kill();
  await browser.exited;
  server.stop(true);
  await rm(directory, { recursive: true, force: true });
}
