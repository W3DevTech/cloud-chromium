import assert from "node:assert/strict";
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";

assert(process.platform === "darwin" && process.env.GITHUB_ACTIONS === "true",
  "This input check requires a hosted Mac session");
const binary = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
assert(binary, "Select a test browser executable");
const scratch = await mkdtemp(join(tmpdir(), "cloud-chromium-input-"));
const sender = join(scratch, "mac-input");
const source = fileURLToPath(new URL("../fixtures/macos-native-input.swift", import.meta.url));
const ready = Promise.withResolvers<void>();
const observed = Promise.withResolvers<void>();
const route = "/" + crypto.randomUUID();
const server = Bun.serve({
  hostname: "127.0.0.1",
  port: 0,
  fetch(request) {
    const path = new URL(request.url).pathname;
    if (path === route && request.method === "GET") {
      return new Response(`<!DOCTYPE html><title>Hosted input fixture</title><style>input { position: fixed; inset: 0; width: 100%; height: 100%; }</style><input autofocus>
        <script>
        const input = document.querySelector("input");
        function announce() {
          if (document.hasFocus() && document.activeElement === input)
            fetch(location.pathname + "/ready", {method:"POST"});
        }
        input.addEventListener("focus", announce);
        window.addEventListener("focus", announce);
        window.addEventListener("load", announce);
        let clicked = false;
        input.addEventListener("click", event => { clicked = event.isTrusted; });
        input.addEventListener("keydown", event => {
          if (clicked && event.isTrusted && event.key === "Enter" && document.hasFocus())
            fetch(location.pathname + "/received", {method:"POST"});
        });
        </script>`, { headers: { "content-type": "text/html" } });
    }
    if (request.method === "POST" && request.headers.get("origin") === server.url.origin) {
      if (path === route + "/ready") ready.resolve();
      if (path === route + "/received") observed.resolve();
    }
    return new Response(null, { status: 204 });
  }
});
let browser: ReturnType<typeof Bun.spawn> | undefined;
try {
  const compile = Bun.spawn(["xcrun", "swiftc", source, "-o", sender], { stderr: "inherit" });
  assert.equal(await compile.exited, 0, "Quartz test helper failed to compile");
  browser = Bun.spawn([binary, "--user-data-dir=" + scratch + "/profile", "--no-first-run",
    "--no-default-browser-check", "--app=" + new URL(route, server.url).href],
    { stdout: "ignore", stderr: "ignore" });
  await Promise.race([ready.promise, browser.exited.then(() => { throw Error("Browser exited before focus"); }),
    Bun.sleep(45_000).then(() => { throw Error("Hosted browser did not focus the fixture"); })]);
  const targetPid = String(browser.pid);
  function input(...args: string[]) {
    const result = Bun.spawnSync([sender, targetPid, ...args], { stderr: "inherit" });
    assert.equal(result.exitCode, 0, "Quartz browser input failed: " + args[0]);
    return result.stdout.toString().trim();
  }
  const window = input("focus");
  assert(/^[1-9][0-9]*$/.test(window), "Mac browser has no focused window");
  input("click", "200", "180");
  input("enter");
  assert.equal(input("focus"), window, "Browser focus changed during input");
  await Promise.race([observed.promise, Bun.sleep(10_000).then(() => { throw Error("Page did not receive trusted click and Return"); })]);
  console.log("PASS foreground Mac browser retained focus and received a trusted click and Return from the separate Quartz input process");
} finally {
  if (browser) {
    browser.kill();
    await browser.exited;
  }
  server.stop(true);
  await rm(scratch, { recursive: true, force: true });
}
