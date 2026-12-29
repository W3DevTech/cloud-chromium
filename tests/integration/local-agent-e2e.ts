// End to end: an agent works in a new Space of a running CloudChromium, through the one-file MCP server under Node:
// it reads, clicks, types, chooses, presses keys and scrolls, follows new tabs and a pop-up that closes itself, and
// answers dialogs on local pages.
//
//   bun tests/integration/local-agent-e2e.ts
//     Starts its own browser: a throwaway profile and XDG_RUNTIME_DIR on a private Xvfb, with local agents on.
//     That profile directory has a second profile, "Work", with "Agents can use this profile" on, to check
//     continuing a name with a second MCP process and choosing a profile, and a third, "Read before", switched on
//     only for the reading of an earlier version, which must not be offered.
//     Needs Xvfb. The browser is CLOUD_CHROME_TEST_CHROME_BINARY, or the Linux release build.
//
//   bun tests/integration/local-agent-e2e.ts --browser <id>
//     Points at a browser that is already running with local agents on (the id is in its socket name,
//     agent-<id>.sock; XDG_RUNTIME_DIR says where to look). It opens a Space in that browser and leaves it
//     there. It asks for empty profiles only, starts no browser, stops nothing and takes no picture.
//
// CLOUD_CHROME_TEST_NODE names the Node binary (default /usr/bin/node). Only processes started here are stopped.
import assert from "node:assert/strict";
import { execFileSync, spawn, spawnSync, type ChildProcess } from "node:child_process";
import { existsSync } from "node:fs";
import { mkdir, mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { StdioClientTransport } from "@modelcontextprotocol/sdk/client/stdio.js";
import { browserIdFor } from "../../apps/cli/src/mcp/local-connection";

const root = resolve(import.meta.dir, "../..");
const node = process.env.CLOUD_CHROME_TEST_NODE ?? (existsSync("/usr/bin/node") ? "/usr/bin/node" : "node");
const argv = process.argv.slice(2);
assert(argv.length === 0 || (argv.length === 2 && argv[0] === "--browser"), "usage: local-agent-e2e.ts [--browser <id>]");
const attached = argv[1];
const binary = resolve(process.env.CLOUD_CHROME_TEST_CHROME_BINARY ?? join(root, "deps/chromium/out/Release/CloudChromium"));

const HEADING = "Local agent fixture";
const LATE = "This line came late";
const page = `<!doctype html><title>Fixture</title><h1>${HEADING}</h1><ul>${
  Array.from({ length: 30 }, (_, index) => `<li><a href="/story/${index + 1}">Story number ${index + 1}</a></li>`).join("")
}</ul><script>setTimeout(() => document.body.append(Object.assign(document.createElement("p"), { textContent: "${LATE}" })), 1000)</script>`;

const scratch = await mkdtemp(join(tmpdir(), "ccl-e2e-"));
const started: ChildProcess[] = [];

function passed(step: string): void {
  console.log("  ok  " + step);
}

async function stop(child: ChildProcess): Promise<void> {
  if (child.exitCode !== null || child.signalCode !== null) return;
  const exited = new Promise<void>((done) => child.once("exit", () => done()));
  child.kill("SIGTERM");
  const timer = setTimeout(() => child.kill("SIGKILL"), 10_000);
  await exited;
  clearTimeout(timer);
}

async function until(what: string, ready: () => boolean, ms = 60_000): Promise<void> {
  for (const end = Date.now() + ms; !ready();) {
    assert(Date.now() < end, "Timed out waiting for " + what);
    await new Promise((done) => setTimeout(done, 100));
  }
}

/** A private X server and a browser with a throwaway profile. */
async function startBrowser(): Promise<{ id: string; browser: ChildProcess; profile: string; env: Record<string, string> }> {
  assert(existsSync(binary), "No browser at " + binary + "; build it or set CLOUD_CHROME_TEST_CHROME_BINARY");
  const profile = join(scratch, "profile");
  const runtime = join(scratch, "runtime");
  const home = join(scratch, "home");
  await mkdir(profile);
  await mkdir(runtime, { mode: 0o700 });
  await mkdir(home);
  await mkdir(join(profile, "Profile 1"));
  await mkdir(join(profile, "Profile 2"));
  await writeFile(join(profile, "Local State"), JSON.stringify({
    cloud_chrome: { local_agent_enabled: true },
    profile: {
      info_cache: {
        "Profile 1": { name: "Work", cloud_chrome_local_agents_can_act: true },
        "Profile 2": { name: "Read before", cloud_chrome_local_agents_allowed: true }
      }
    }
  }));

  const xvfb = spawn("Xvfb", ["-displayfd", "1", "-screen", "0", "1400x900x24", "-nolisten", "tcp"], { stdio: ["ignore", "pipe", "ignore"] });
  started.push(xvfb);
  let display = "";
  xvfb.stdout!.on("data", (chunk) => { display += chunk; });
  await until("Xvfb", () => display.includes("\n"));

  // Nothing of the desktop session is passed on, and only loopback names resolve.
  const env = {
    PATH: process.env.PATH!, HOME: home, XDG_RUNTIME_DIR: runtime, XDG_CONFIG_HOME: join(home, ".config"),
    DISPLAY: ":" + display.trim()
  };
  const browser = spawn(binary, [
    "--user-data-dir=" + profile, "--no-first-run", "--no-default-browser-check", "--no-sandbox", "--password-store=basic",
    "--ozone-platform=x11", "--disable-cloudchromium-analytics", "--window-position=0,0", "--window-size=1400,900",
    "--host-resolver-rules=MAP * ~NOTFOUND,EXCLUDE 127.0.0.1", "about:blank"
  ], { env, stdio: ["ignore", "ignore", "ignore"] });
  started.push(browser);
  const id = browserIdFor(profile);
  await until("the browser's socket", () => {
    assert(browser.exitCode === null, "The browser exited with code " + browser.exitCode);
    return existsSync(join(runtime, "cloudchromium", "agent-" + id + ".sock"));
  });
  return { id, browser, profile, env };
}

// Acting is tried here only: what it sends stays in the page.
const form = `<!doctype html><title>Form</title><h1>Train form</h1>
<form onsubmit="event.preventDefault(); out.textContent = 'Sent ' + [from.value, cls.value, secret.value.length].join(' ')">
<label>From <input id="from"></label><label>Secret <input id="secret" type="password"></label>
<label>Class <select id="cls"><option>Second</option><option>First</option></select></label><button>Send</button></form>
<p id="out">Nothing sent</p><p><a href="/">Leave the form</a></p><div style="height: 3000px"></div>`;

// Signing in: the fields only. Nothing is ever typed into them here.
const login = `<!doctype html><title>Sign in</title><h1>Sign in</h1>
<form onsubmit="event.preventDefault()"><label>Email <input type="email" autocomplete="username"></label>
<label>Password <input type="password" autocomplete="current-password"></label>
<label>Code <input autocomplete="one-time-code"></label><button>Sign in</button></form>`;

// New tabs, a pop-up that reports back to its opener and closes, and the three dialogs.
const tabs = `<!doctype html><title>Tabs</title><h1>Tabs</h1>
<p><a href="/?tab" target="_blank">Open in a new tab</a></p>
<button onclick="window.open('/popup', 'signin', 'width=400,height=500')">Open the pop-up</button>
<button onclick="out.textContent = 'Confirmed ' + confirm('Delete it?')">Delete</button>
<button onclick="out.textContent = 'Named ' + prompt('New name?', 'Old')">Rename</button>
<button onclick="alert('Saved'); out.textContent = 'Alert closed'">Save</button>
<p id="out">Nothing yet</p>
<script>addEventListener("message", (event) => { out.textContent = "Pop-up said " + event.data; });</script>`;
const popup = `<!doctype html><title>Pop-up</title><h1>Pop-up</h1>
<button onclick="opener.postMessage('done', '*'); window.close()">Finish here</button>`;

const web = Bun.serve({
  hostname: "127.0.0.1", port: 0,
  fetch: async (request) => {
    // A site that takes a second to answer.
    if (new URL(request.url).pathname === "/slow") await new Promise((done) => setTimeout(done, 1_000));
    const { pathname } = new URL(request.url);
    return new Response(pathname === "/form" ? form : pathname === "/login" ? login : pathname === "/tabs" ? tabs
      : pathname === "/popup" ? popup : page, { headers: { "content-type": "text/html" } });
  }
});
let client: Client | undefined;

try {
  const bundle = join(scratch, "cloudchromium-mcp.mjs");
  execFileSync(process.execPath, ["build", join(root, "apps/cli/src/entry.ts"), "--target=node", "--format=esm", "--outfile=" + bundle], { cwd: root, stdio: "pipe" });
  const own = attached === undefined ? await startBrowser() : undefined;
  const id = own?.id ?? attached!;
  const env = own?.env ?? {
    PATH: process.env.PATH!, HOME: process.env.HOME!,
    ...(process.env.XDG_RUNTIME_DIR === undefined ? {} : { XDG_RUNTIME_DIR: process.env.XDG_RUNTIME_DIR })
  };

  // --browser always: discovery also looks in /run/user/<uid>, where another browser of this account may listen.
  const connect = async () => {
    const made = new Client({ name: "local-agent-e2e", version: "1" });
    await made.connect(new StdioClientTransport({ command: node, args: [bundle, "mcp", "--local", "--browser", id], env, stderr: "inherit" }));
    return made;
  };
  client = await connect();

  const call = async (name: string, args: Record<string, unknown> = {}) => {
    const result = await client!.callTool({ name, arguments: args });
    return { error: result.isError === true, text: (result.content as Array<{ text: string }>)[0]!.text };
  };
  const ok = async (name: string, args: Record<string, unknown> = {}) => {
    const result = await call(name, args);
    assert(!result.error, name + ": " + result.text);
    return result.text;
  };
  const refused = async (name: string, args: Record<string, unknown>, code: string) => {
    const result = await call(name, args);
    assert(result.error && result.text.startsWith("[" + code + "]"), name + " should fail with " + code + ": " + result.text);
    return result.text;
  };

  const url = "http://127.0.0.1:" + web.port + "/";
  // A name of this run, so that an attached browser has no Space of it yet.
  const name = "Read the fixture " + process.pid;
  const first = await ok("task_create", { name, emptyProfile: true });
  assert(first.includes("started in a new Space") && first.includes("empty profile"), first);
  passed("task_create opened a Space");
  // Straight after task_create, while the Space's first tab is still opening its own page.
  const slow = await ok("page_open", { url: url + "slow" });
  assert(slow.includes("at " + url + "slow"), "The slow page did not open:\n" + slow);
  passed("page_open waits for a slow site");
  await ok("page_open", { url });
  passed("page_open loaded the page");
  const snapshot = await ok("page_snapshot");
  assert(snapshot.includes(HEADING), "No heading in the snapshot:\n" + snapshot);
  assert(snapshot.includes("Story number 1\"") && snapshot.includes("Story number 30\""), "Links are missing:\n" + snapshot);
  passed("page_snapshot has the heading and the links");
  await ok("wait_for", { text: "came late", timeoutMs: 15_000 });
  passed("wait_for found the late line");
  await ok("page_open", { url: url + "form" });
  const before = await ok("page_snapshot");
  /** The ref of the line with this role and name. */
  const refOf = (text: string, role: string, label: string): string => {
    const found = new RegExp("- " + role + " \"" + label + "\" \\[ref=(e\\d+)\\]", "i").exec(text);
    assert(found !== null, "No " + role + " " + label + " with a ref in:\n" + text);
    return found[1]!;
  };
  const from = refOf(before, "\\w*field\\w*", "From");
  const secret = refOf(before, "\\w*field\\w*", "Secret");
  const cls = refOf(before, "\\w+", "Class");
  const send = refOf(before, "button", "Send");
  passed("page_snapshot names the fields and the button");
  await ok("type", { ref: from, text: "Lisbon" });
  await ok("select_option", { ref: cls, label: "First" });
  const typed = await ok("type", { ref: secret, text: "not a real secret" });
  assert(!typed.includes("not a real secret"), typed);
  await ok("click", { ref: send });
  await ok("wait_for", { text: "Sent Lisbon First 17" });
  assert(!(await ok("page_snapshot")).includes("not a real secret"), "The password is in the snapshot");
  passed("type, select_option and click filled and sent the form");
  await ok("type", { ref: from, text: "Porto", submit: true });
  await ok("wait_for", { text: "Sent Porto First 17" });
  await ok("press_key", { key: "Tab" });
  await ok("scroll", { direction: "down" });
  passed("Enter sends the form; a key and a scroll are accepted");
  await ok("click", { ref: refOf(await ok("page_snapshot"), "link", "Leave the form") });
  await ok("wait_for", { text: HEADING });
  await refused("click", { ref: send }, "REF_STALE");
  passed("a ref of the page before is refused");
  await refused("page_navigate", { url: "file:///etc/passwd" }, "INVALID_INPUT");
  passed("a file address is refused");

  const tabPage = /Opened (\S+):/.exec(await ok("page_open", { url: url + "tabs" }))![1]!;
  const onTabs = await ok("page_snapshot");
  const button = (label: string) => refOf(onTabs, "button", label);
  const newTab = (said: string): string => {
    const found = /It opened a new tab, page (\S+?),/.exec(said);
    assert(found !== null, "No new tab was named:\n" + said);
    return found[1]!;
  };
  const linked = newTab(await ok("click", { ref: refOf(onTabs, "link", "Open in a new tab") }));
  await ok("wait_for", { text: HEADING });
  assert((await ok("page_list")).includes(linked), "The new tab is not listed");
  await ok("page_close", { pageId: linked });
  passed("a link that wants a new tab opens one the task uses");
  const popped = newTab(await ok("click", { ref: button("Open the pop-up") }));
  const inside = await ok("page_snapshot", { pageId: popped });
  const finished = await ok("click", { ref: refOf(inside, "button", "Finish here") });
  assert(finished.includes("Page " + popped + " then closed itself. Go on in page " + tabPage), finished);
  await ok("wait_for", { text: "Pop-up said done" });
  passed("a pop-up reports back, closes itself and hands over to its opener");
  const asked = await ok("click", { ref: button("Delete") });
  assert(asked.includes("A confirm dialog is open") && asked.includes("Delete it?"), asked);
  await refused("page_snapshot", {}, "DIALOG_OPEN");
  await ok("dialog", { action: "accept" });
  await ok("wait_for", { text: "Confirmed true" });
  assert((await ok("click", { ref: button("Rename") })).includes("default answer \"Old\""));
  await ok("dialog", { action: "accept", promptText: "New" });
  await ok("wait_for", { text: "Named New" });
  assert((await ok("click", { ref: button("Save") })).includes("An alert dialog is open"));
  await ok("dialog", { action: "accept" });
  await ok("wait_for", { text: "Alert closed" });
  await refused("dialog", { action: "accept" }, "NO_DIALOG");
  passed("confirm, prompt and alert are told and answered");

  if (own !== undefined) {
    const picture = join(tmpdir(), "local-agent-e2e-" + process.pid + ".png");
    const grab = existsSync("/usr/bin/scrot") ? ["scrot", ["--overwrite", picture]] as const : ["import", ["-window", "root", picture]] as const;
    const taken = spawnSync(grab[0], [...grab[1]], { env: own.env, encoding: "utf8" });
    console.log(taken.status === 0 ? "  Picture of the person's window, which must show nothing of the agent (look at it): " + picture : "  No picture: " + (taken.error?.message ?? taken.stderr));
  }

  // Only in the browser started here: the card would otherwise appear in the person's window.
  if (own !== undefined) {
    await ok("page_open", { url: url + "login" });
    const signIn = await ok("page_snapshot");
    const email = refOf(signIn, "\\w*field\\w*", "Email");
    const password = refOf(signIn, "\\w*field\\w*", "Password");
    const asked = await ok("sign_in", { usernameRef: email, passwordRef: password, reason: "End to end check" });
    assert(asked.includes("secure card"), asked);
    assert((await ok("secret_status", { waitSeconds: 1 })).includes("has not answered"));
    assert((await ok("secret_status", { withdraw: true })).includes("withdrawn"));
    passed("sign_in with nothing saved asks on the card; the question waits and is withdrawn");
    const coded = await ok("ask_secret", { codeRefs: [refOf(signIn, "\\w*field\\w*", "Code")], reason: "End to end check" });
    assert(coded.includes("secure card"), coded);
    assert((await ok("secret_status", { withdraw: true })).includes("withdrawn"));
    await refused("fill_secret", { secretRef: "secret-" + "0".repeat(32), passwordRefs: [password] }, "SECRET_GONE");
    passed("ask_secret asks for a code; an unknown reference fills nothing");
  }

  await ok("task_stop");
  passed("task_stop finished the task");
  // A second agent program goes on in the same Space under the same name.
  await client.close();
  client = await connect();
  const continued = await ok("task_create", { name });
  assert(continued.includes("continues in its open Space"), continued);
  await ok("page_snapshot");
  passed("a second MCP process continued in the Space of the name");
  await ok("task_stop");
  // The browser is still there, and a new task gets a Space of its own.
  if (own !== undefined) assert(own.browser.exitCode === null, "The browser exited at task_stop");
  await ok("task_create", { name: "Second look " + process.pid, emptyProfile: true });
  await ok("page_open", { url });
  passed("a new task works after the first one ended");

  if (own !== undefined) {
    const listed = await ok("profile_list");
    assert(/Profiles you may use: Work \(p-[0-9a-f]{8}, default\)/.test(listed), listed);
    assert(!listed.includes("Read before"), "A profile switched on only for reading is offered:\n" + listed);
    passed("profile_list names the profile that is on, not the one only reading was allowed for");
    const work = await ok("task_create", { name: "In Work", profile: "Work" });
    assert(work.includes("the user's profile \"Work\""), work);
    await ok("page_open", { url });
    await ok("page_snapshot");
    passed("a task runs in a profile chosen by name");
    const signedOut = await ok("task_create", { name: "Signed out", emptyProfile: true });
    assert(signedOut.includes("empty profile"), signedOut);
    await refused("task_create", { name: "In Work", emptyProfile: true }, "NAME_IN_OTHER_PROFILE");
    passed("emptyProfile gives a task without sign-ins");
  }

  if (own === undefined) {
    await ok("task_stop");
    console.log("Passed against browser " + id + ". Not checked: what happens when the browser closes.");
  } else {
    await stop(own.browser);
    const text = await refused("page_open", { url }, "SESSION_ENDED");
    assert(text.includes("The browser was closed."), text);
    await refused("task_create", { name }, "BROWSER_UNREACHABLE");
    const left = spawnSync("pgrep", ["-f", "--", "--user-data-dir=" + own.profile], { encoding: "utf8" }).stdout.trim();
    assert.equal(left, "", "Browser processes are left or were started: " + left);
    passed("a closed browser is reported and none is started");
    console.log("Passed.");
  }
} finally {
  await client?.close().catch(() => undefined);
  web.stop(true);
  for (const child of started.reverse()) await stop(child);
  await rm(scratch, { recursive: true, force: true, maxRetries: 10, retryDelay: 200 });
}
