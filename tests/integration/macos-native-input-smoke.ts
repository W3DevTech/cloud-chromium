import assert from "node:assert/strict";
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { macosBrowserInput } from "../fixtures/macos-input";

assert(process.platform === "darwin" && process.env.GITHUB_ACTIONS === "true",
  "This input check requires a hosted Mac session");
const binary = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
assert(binary, "Select a test browser executable");
const scratch = await mkdtemp(join(tmpdir(), "cloud-chromium-input-"));
const ready = Promise.withResolvers<void>();
const dropped = Promise.withResolvers<void>();
const observed = Promise.withResolvers<void>();
const backgrounded = Promise.withResolvers<void>();
const newDocument = Promise.withResolvers<void>();
let trackingNewTab = false;
let trackingClose = false;
const keyboardActivated = Promise.withResolvers<void>();
const secondTabRestored = Promise.withResolvers<void>();
const secondTabHidden = Promise.withResolvers<void>();
const newTabReached = Promise.withResolvers<void>();
const route = "/" + crypto.randomUUID();
const server = Bun.serve({
  hostname: "127.0.0.1",
  port: 0,
  fetch(request) {
    const path = new URL(request.url).pathname;
    if (path === route + "/new-tab" && request.method === "GET" && request.headers.get("sec-fetch-dest") === "document") {
      newDocument.resolve();
      return new Response(`<title>Hosted second tab</title>
        <button id="keyboard">Hosted keyboard check</button><script>
        document.querySelector('#keyboard').addEventListener('click', event => {
          if (event.isTrusted && event.detail === 0)
            fetch(${JSON.stringify(route + "/keyboard-activated")}, {method:"POST"});
        });
        document.addEventListener("visibilitychange", () => {
          fetch(document.hidden ? ${JSON.stringify(route + "/second-hidden")} : ${JSON.stringify(route + "/second-visible")}, {method:"POST"});
        });
        const tabs = new BroadcastChannel(${JSON.stringify(route)});
        tabs.onmessage = ({ data }) => {
          if (data === "original-tab-still-open") fetch(${JSON.stringify(route + "/both-tabs")}, {method:"POST"});
        };
        tabs.postMessage("check-original-tab");
      </script>`, { headers: { "content-type": "text/html" } });
    }
    if (path === route && request.method === "GET") {
      return new Response(`<!DOCTYPE html><title>Hosted input fixture</title><style>input { position: fixed; inset: 0; width: 100%; height: 100%; }</style><input autofocus>
        <script>
        document.addEventListener("visibilitychange", () => {
          if (document.hidden) fetch(location.pathname + "/hidden", {method:"POST"});
        });
        const tabs = new BroadcastChannel(location.pathname);
        tabs.onmessage = ({ data }) => {
          if (data === "check-original-tab" && document.hidden)
            tabs.postMessage("original-tab-still-open");
        };
        const input = document.querySelector("input");
        function announce() {
          if (document.hasFocus() && document.activeElement === input)
            fetch(location.pathname + "/ready", {method:"POST"});
        }
        input.addEventListener("focus", announce);
        window.addEventListener("focus", announce);
        window.addEventListener("load", announce);
        let clicked = false;
        let origin;
        input.addEventListener("click", event => { origin = [event.clientX, event.clientY]; });
        input.addEventListener("click", event => { clicked = event.isTrusted; });
        input.addEventListener("keydown", event => {
          if (clicked && input.value === "s2-human-a" && event.isTrusted && event.key === "Enter" && document.hasFocus()) {
            const source = document.createElement("div");
            source.draggable = true;
            Object.assign(source.style, { position: "fixed", left: (origin[0] - 25) + "px",
              top: (origin[1] - 25) + "px", width: "50px", height: "50px" });
            const destination = document.createElement("div");
            Object.assign(destination.style, { position: "fixed", inset: "0" });
            source.addEventListener("dragstart", e => {
              if (e.isTrusted) e.dataTransfer.setData("text/plain", location.pathname);
            });
            destination.addEventListener("dragover", e => e.preventDefault());
            destination.addEventListener("drop", e => {
              e.preventDefault();
              if (e.isTrusted && e.dataTransfer.getData("text/plain") === location.pathname)
                fetch(location.pathname + "/dropped", {method:"POST"});
            });
            document.body.append(destination, source);
            fetch(location.pathname + "/received", {method:"POST"});
          }
        });
        </script>`, { headers: { "content-type": "text/html" } });
    }
    if (request.method === "POST" && request.headers.get("origin") === server.url.origin) {
      if (path === route + "/keyboard-activated") keyboardActivated.resolve();
      if (trackingClose && path === route + "/second-visible") secondTabRestored.resolve();
      if (trackingNewTab && path === route + "/second-hidden") secondTabHidden.resolve();
      if (path === route + "/hidden") backgrounded.resolve();
      if (path === route + "/both-tabs") newTabReached.resolve();
      if (path === route + "/dropped") dropped.resolve();
      if (path === route + "/ready") ready.resolve();
      if (path === route + "/received") observed.resolve();
    }
    return new Response(null, { status: 204 });
  }
});
let browser: ReturnType<typeof Bun.spawn> | undefined;
try {
  browser = Bun.spawn([binary, "--user-data-dir=" + scratch + "/profile", "--no-first-run",
    "--no-default-browser-check", new URL(route, server.url).href],
    { stdout: "ignore", stderr: "ignore" });
  console.log("Launched the disposable Mac browser and requested the input fixture");
  await Promise.race([ready.promise, browser.exited.then(() => { throw Error("Browser exited before focus"); }),
    Bun.sleep(45_000).then(() => { throw Error("Hosted browser did not focus the fixture"); })]);
  console.log("The fixture has focus. Compiling the Quartz input helper");
  const input = macosBrowserInput(scratch, browser.pid);
  console.log("Quartz input helper compiled");
  const window = input.focusedWindow();
  input.click(200, 180);
  input.type("s2-human-a");
  input.enter();
  assert.equal(input.focusedWindow(), window, "Browser focus changed during input");
  await Promise.race([observed.promise, Bun.sleep(10_000).then(() => { throw Error("Page did not receive trusted click and Return"); })]);
  input.drag(200, 180, 400, 180);
  await Promise.race([dropped.promise, Bun.sleep(10_000).then(() => { throw Error("No trusted native drop received"); })]);
  assert.equal(input.focusedWindow(), window, "Browser focus changed during drag");
  console.log("PASS a Quartz drag delivered a trusted drop with its source payload");
  input.newTab();
  await Promise.race([backgrounded.promise, Bun.sleep(10_000).then(() => { throw Error("New-tab shortcut did not background original tab"); })]);
  input.address();
  input.type(new URL(route + "/new-tab", server.url).href);
  input.enter();
  await Promise.race([newDocument.promise, Bun.sleep(10_000).then(() => { throw Error("Omnibox did not navigate to the fixture URL"); })]);
  await Promise.race([newTabReached.promise, Bun.sleep(10_000).then(() => { throw Error("Native shortcut and omnibox did not open the fixture"); })]);
  assert.equal(input.focusedWindow(), window, "New tab was opened in a different window");
  async function waitForTab(title: string) {
    const deadline = Date.now() + 10_000;
    do {
      const center = input.tabCenter(title);
      if (center) return center;
      await Bun.sleep(200);
    } while (Date.now() < deadline);
    throw Error("Accessibility did not expose the native tab for " + title);
  }
  const first = await waitForTab("Hosted input fixture");
  const second = await waitForTab("Hosted second tab");
  const horizontal = Math.abs(first.x - second.x) > Math.abs(first.y - second.y);
  const axis = horizontal ? "x" : "y";
  const direction = Math.sign(first[axis] - second[axis]);
  assert(direction !== 0, "Tab chips started at the same position");
  input.drag(second.x, second.y, first.x + (horizontal ? 8 * direction : 0),
    first.y + (horizontal ? 0 : 8 * direction));
  const deadline = Date.now() + 10_000;
  let reordered = false;
  while (!reordered && Date.now() < deadline) {
    const moved = input.tabCenter("Hosted second tab");
    const previous = input.tabCenter("Hosted input fixture");
    reordered = !!moved && !!previous && Math.sign(moved[axis] - previous[axis]) === direction;
    if (!reordered) await Bun.sleep(100);
  }
  assert(reordered, "Native tab strip did not reverse the two fixture tabs");
  assert.equal(input.focusedWindow(), window, "Tab reorder detached a new window");
  console.log("PASS a physical Quartz drag reordered two native tab chips in the same window");
  const button = input.buttonCenter("New Tab", "New tab");
  assert(button, "Mac accessibility could not locate Chromium's New Tab button");
  trackingNewTab = true;
  input.click(button.x, button.y);
  await Promise.race([secondTabHidden.promise, Bun.sleep(10_000).then(() => { throw Error("Named New Tab button did not switch tabs"); })]);
  assert.equal(input.focusedWindow(), window, "Named button opened a different window");
  console.log("PASS a Quartz click on the native New Tab button's accessibility bounds switched tabs");
  trackingClose = true;
  input.closeTab();
  await Promise.race([secondTabRestored.promise, Bun.sleep(10_000).then(() => { throw Error("Closing the new tab did not restore the selected fixture"); })]);
  assert.equal(input.focusedWindow(), window, "Tab closure changed the active window");
  console.log("PASS Command+W closed the new tab and restored its opener in the same window");
  assert.equal(input.focusButton("Hosted keyboard check"), "Hosted keyboard check");
  input.enter();
  await Promise.race([keyboardActivated.promise, Bun.sleep(10_000).then(() => { throw Error("Return did not activate the AX-focused button"); })]);
  assert.equal(input.focusedWindow(), window, "Keyboard activation changed the active window");
  console.log("PASS Return activated the accessibility-focused fixture button");
  console.log("PASS foreground Mac browser retained focus and received trusted pointer and text input, then opened an ordinary tab using the native shortcut and omnibox");
} finally {
  server.stop(true);
  if (browser && browser.exitCode === null) {
    browser.kill("SIGTERM");
    await Promise.race([browser.exited, Bun.sleep(5_000)]);
    if (browser.exitCode === null) browser.kill("SIGKILL");
    await browser.exited;
  }
  await rm(scratch, { recursive: true, force: true });
}
