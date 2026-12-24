// `mcp --local` over stdio against the fake browser, run both from source under Bun and as the one-file
// bundle under Node (what a user without Bun runs).
import { afterAll, afterEach, beforeAll, beforeEach, describe, expect, test } from "bun:test";
import { execFileSync, spawnSync } from "node:child_process";
import { existsSync, mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { StdioClientTransport } from "@modelcontextprotocol/sdk/client/stdio.js";
import { FakeLocalBrowser } from "./fake-local-browser";

const root = resolve(import.meta.dir, "../../../..");
const build = mkdtempSync(join(tmpdir(), "ccl-build-"));
const bundle = join(build, "cloudchromium-mcp.mjs");
const node = process.env.CLOUD_CHROME_TEST_NODE ?? (existsSync("/usr/bin/node") ? "/usr/bin/node" : "node");

beforeAll(() => {
  execFileSync(process.execPath, ["build", join(root, "apps/cli/src/entry.ts"), "--target=node", "--format=esm", "--outfile=" + bundle], { cwd: root, stdio: "pipe" });
});
afterAll(() => rmSync(build, { recursive: true, force: true }));

const runtimes = [
  { name: "bun", command: [process.execPath, join(root, "apps/cli/src/entry.ts")] },
  { name: "node", command: [node, bundle] }
];

for (const runtimeUnderTest of runtimes) {
  describe("mcp --local under " + runtimeUnderTest.name, () => {
    const [command, script] = runtimeUnderTest.command as [string, string];
    let runtime: string;
    let fake: FakeLocalBrowser;
    const clients: Client[] = [];
    const others: FakeLocalBrowser[] = [];

    beforeEach(async () => {
      runtime = mkdtempSync(join(tmpdir(), "ccl-"));
      fake = await new FakeLocalBrowser(runtime).start();
    });
    afterEach(async () => {
      for (const client of clients.splice(0)) await client.close();
      for (const browser of [fake, ...others.splice(0)]) await browser.crash();
      rmSync(runtime, { recursive: true, force: true });
      extra = {};
    });

    let extra: Record<string, string> = {};
    const environment = () => ({ PATH: process.env.PATH!, HOME: runtime, XDG_RUNTIME_DIR: runtime, ...extra });

    async function connect(): Promise<Client> {
      const client = new Client({ name: "Test agent", version: "1" });
      await client.connect(new StdioClientTransport({
        command, args: [script, "mcp", "--local", "--browser", fake.browserId], env: environment(), stderr: "pipe"
      }));
      clients.push(client);
      return client;
    }

    async function call(client: Client, name: string, args: Record<string, unknown> = {}) {
      const result = await client.callTool({ name, arguments: args });
      return {
        error: result.isError === true,
        text: (result.content as Array<{ text: string }>)[0]!.text,
        data: result.structuredContent as any
      };
    }

    async function ok(client: Client, name: string, args: Record<string, unknown> = {}) {
      const result = await call(client, name, args);
      expect(result.text).not.toStartWith("[");
      expect(result.error).toBe(false);
      return result;
    }

    async function fails(client: Client, name: string, code: string, args: Record<string, unknown> = {}) {
      const result = await call(client, name, args);
      expect(result.text).toStartWith("[" + code + "]");
      return result.text;
    }

    async function opened(): Promise<Client> {
      const client = await connect();
      await ok(client, "task_create", { name: "Read the news" });
      await ok(client, "page_open", { url: "https://news.ycombinator.com/" });
      return client;
    }

    // Spawned synchronously, so no fake in this process can answer: only for runs that find nothing to ask.
    test("browser not running, or the connection turned off: says so and exits", async () => {
      await fake.crash();
      const result = spawnSync(command, [script, "mcp", "--local", "--browser", fake.browserId], { env: environment(), encoding: "utf8", input: "" });
      expect(result.status).toBe(1);
      expect(result.stderr).toContain("No running CloudChromium accepts local agents.");
      expect(result.stderr).toContain("never starts a browser");
      expect(result.stderr).toContain("same user account as the browser");
      expect(result.stdout).toBe("");
    });

    test("two browsers running: stops and lists them until one is named", async () => {
      others.push(await new FakeLocalBrowser(runtime, "second").start());
      const transport = new StdioClientTransport({ command, args: [script, "mcp", "--local"], env: environment(), stderr: "pipe" });
      let stderr = "";
      transport.stderr!.on("data", (chunk) => { stderr += chunk; });
      await expect(new Client({ name: "a", version: "1" }).connect(transport)).rejects.toThrow();
      await transport.close();
      expect(stderr).toContain("More than one CloudChromium is running");
      for (const browser of [fake, others[0]!]) expect(stderr).toContain(browser.browserId);
      await ok(await connect(), "task_create");
      expect([fake.sessions, others[0]!.sessions]).toEqual([1, 0]);
    });

    test("opens a Space, loads, reads and waits", async () => {
      const client = await connect();
      expect(client.getInstructions()).toContain("cannot click");
      expect((await client.listTools()).tools.map((tool) => tool.name)).toContain("click");
      expect((await ok(client, "task_list")).text).toBe("No tasks.");
      expect(fake.sessions).toBe(0);
      await ok(client, "task_create", { name: "Read the news" });
      expect([fake.sessions, fake.clientNames[0]]).toEqual([1, "Test agent"]);
      const page = await ok(client, "page_open", { url: "https://news.ycombinator.com/" });
      expect(page.text).toContain("https://news.ycombinator.com/");
      const snapshot = await ok(client, "page_snapshot");
      expect(snapshot.text).toContain('- link "Example story"');
      expect(snapshot.text).toContain("Reading only: elements cannot be clicked.");
      expect(snapshot.text).not.toContain("no ref");
      // Nameless wrappers take no lines.
      expect(snapshot.text).not.toContain("genericContainer");
      expect(snapshot.text).not.toContain("[ref=");
      expect(fake.requests).not.toContain("page.element_snapshot");
      await ok(client, "wait_for", { text: "Example" });
      await fails(client, "wait_for", "WAIT_TIMEOUT", { text: "not there", timeoutMs: 200 });
      await ok(client, "page_navigate", { url: "about:blank" });
      expect((await ok(client, "page_list")).text).toContain("about:blank");
      await fails(client, "page_navigate", "INVALID_INPUT", { url: "file:///etc/passwd" });
      expect((await ok(client, "control_status")).text).toContain("The agent is in control");
      expect((await ok(client, "task_list")).text).toContain("[active]");
      await ok(client, "page_close", { pageId: page.data.page.pageId });
      expect(fake.requests).not.toContain("browser.events.read");
    });

    test("tools the connection does not offer are refused and send nothing", async () => {
      const client = await opened();
      const sent = fake.requests.length;
      for (const [name, args] of [
        ["click", { ref: "e1" }], ["type", { ref: "e1", text: "x" }], ["select_option", { ref: "e1", label: "x" }], ["press_key", { key: "Enter" }]
      ] as const) {
        expect(await fails(client, name, "UNSUPPORTED_ENDPOINT", args)).toContain("cannot click or type yet");
      }
      for (const [name, args] of [
        ["screenshot", {}], ["page_errors", {}], ["dialog", { action: "accept" }],
        ["wait_for", { textGone: "x" }], ["wait_for", { selector: "a" }], ["wait_for", { text: "x", networkIdle: true }]
      ] as const) {
        expect(await fails(client, name, "UNSUPPORTED_ENDPOINT", args)).toContain("is not available on the local connection yet");
      }
      expect(fake.requests.length).toBe(sent);
    });

    test("finishing the task ends the session; the next task gets a new one", async () => {
      const client = await opened();
      const first = (await ok(client, "task_list")).data.tasks[0].taskId;
      await ok(client, "task_stop");
      await fails(client, "page_snapshot", "TASK_ENDED");
      await ok(client, "task_create");
      expect(fake.sessions).toBe(2);
      // An id from the ended session never means the new task.
      await fails(client, "page_open", "TASK_ENDED", { taskId: first, url: "https://example.com/" });
      await ok(client, "page_open", { url: "https://example.com/" });
    });

    test("the person takes over and hands back", async () => {
      const client = await opened();
      fake.takeOver();
      expect(await fails(client, "page_snapshot", "PERSON_IN_CONTROL")).toContain("Hand back");
      await fails(client, "page_open", "PERSON_IN_CONTROL", { url: "https://example.com/" });
      await fails(client, "resume_control", "PERSON_IN_CONTROL");
      expect((await ok(client, "control_status")).text).toContain("The person is in control");
      fake.handBack();
      await fails(client, "page_navigate", "SNAPSHOT_REQUIRED", { url: "https://example.com/" });
      await ok(client, "page_snapshot");
      await ok(client, "page_navigate", { url: "https://example.com/" });
      expect(fake.requests).not.toContain("task.resume");
    });

    test("a takeover fails a wait that is running", async () => {
      const client = await opened();
      const waiting = call(client, "wait_for", { text: "not there", timeoutMs: 10_000 });
      while (!fake.requests.includes("page.wait_for")) await new Promise((done) => setTimeout(done, 20));
      fake.takeOver();
      expect((await waiting).text).toStartWith("[PERSON_IN_CONTROL]");
    });

    test("the agent asks for a takeover and cannot take control back itself", async () => {
      const client = await opened();
      expect((await ok(client, "request_takeover", { reason: "sign in" })).text).toContain("Hand back");
      await fails(client, "page_snapshot", "PERSON_IN_CONTROL");
      await fails(client, "resume_control", "PERSON_IN_CONTROL");
      expect(fake.session!.phase).toBe("person");
      fake.handBack();
      expect((await ok(client, "resume_control")).text).toContain("in control");
      await ok(client, "page_snapshot");
      expect(fake.requests).not.toContain("task.resume");
    });

    for (const [reason, said] of [
      ["stopped_by_user", "The user stopped the agent. Ask them before you start again."],
      ["space_closed", "The user closed the agent's Space."],
      ["disabled", "The user turned off local agents in Settings."],
      ["browser_quit", "The browser was closed. Do not start another browser"],
      ["sharing_changed", "which profile agents use"]
    ] as const) {
      test("session ended: " + reason + "; only task_create opens another", async () => {
        const client = await opened();
        fake.end(reason);
        await new Promise((done) => setTimeout(done, 100));
        for (const name of ["page_snapshot", "page_list", "control_status", "task_stop"]) {
          expect(await fails(client, name, "SESSION_ENDED")).toContain(said);
        }
        expect((await ok(client, "task_list")).text).toBe("No tasks.");
        expect(fake.sessions).toBe(1);
        await ok(client, "task_create");
        expect(fake.sessions).toBe(2);
      });
    }

    test("Stop during a wait says that the user stopped the agent", async () => {
      const client = await opened();
      const waiting = call(client, "wait_for", { text: "not there", timeoutMs: 10_000 });
      while (!fake.requests.includes("page.wait_for")) await new Promise((done) => setTimeout(done, 20));
      fake.end("stopped_by_user");
      expect((await waiting).text).toContain("The user stopped the agent.");
    });

    test("the browser disappears in the middle of a call", async () => {
      const client = await opened();
      const waiting = call(client, "wait_for", { text: "not there", timeoutMs: 10_000 });
      while (!fake.requests.includes("page.wait_for")) await new Promise((done) => setTimeout(done, 20));
      await fake.crash();
      const result = await waiting;
      expect(result.text).toStartWith("[SESSION_ENDED]");
      expect(result.text).toContain("The browser was closed.");
      expect(await fails(client, "page_open", "SESSION_ENDED", { url: "https://example.com/" })).toContain("The browser was closed.");
      expect(await fails(client, "task_create", "BROWSER_UNREACHABLE")).toContain("never starts a browser");
    });

    test("a slow site: page_open waits for it, and a first listing without it is not a closed page", async () => {
      const client = await connect();
      await ok(client, "task_create");
      fake.loadDelayMs = 600;
      fake.hideListings = 2;
      const page = await ok(client, "page_open", { url: "https://slow.example.com/" });
      expect(page.text).toContain("at https://slow.example.com/");
      expect(page.data.page.loading).toBeUndefined();
      await ok(client, "page_snapshot");
    });

    test("a page that has not committed is not reported as opened", async () => {
      extra = { CLOUD_CHROME_MCP_ACTION_TIMEOUT_MS: "1000" };
      const client = await connect();
      await ok(client, "task_create");
      fake.loadDelayMs = 60_000;
      expect(await fails(client, "page_open", "TOOL_TIMEOUT", { url: "https://slow.example.com/" })).toContain("still loading");
      // The page is still the task's.
      await ok(client, "page_snapshot");
      fake.loadDelayMs = 0;
      fake.noPage = true;
      expect(await fails(client, "page_open", "OUTCOME_UNKNOWN", { url: "https://example.com/file.zip" })).toContain("did not open as a page");
    });

    test("a page that does not answer, or moved while it was read", async () => {
      const client = await opened();
      fake.lookFailures = ["DEADLINE_EXCEEDED"];
      expect(await fails(client, "page_snapshot", "DEADLINE_EXCEEDED")).toContain("showing a dialog");
      fake.lookFailures = ["REF_STALE"];
      await ok(client, "page_snapshot");
      fake.lookFailures = ["REF_STALE", "REF_STALE", "REF_STALE"];
      const stale = await fails(client, "page_snapshot", "REF_STALE");
      expect(stale).not.toContain("refs");
    });

    test("asking for the person again right after Hand back", async () => {
      const client = await opened();
      await ok(client, "request_takeover", { reason: "sign in" });
      fake.handBack();
      expect((await ok(client, "request_takeover", { reason: "once more" })).text).toContain("Hand back");
      expect(fake.session!.phase).toBe("person");
      expect((await ok(client, "control_status")).text).not.toContain("handed_back");
    });

    test("a new task right after Hand back needs a look first", async () => {
      const client = await opened();
      fake.takeOver();
      fake.handBack();
      await ok(client, "task_create", { name: "Another" });
      expect(fake.requests).toContain("page.snapshot");
    });

    test("Hand back with no page to look at lets the agent go on", async () => {
      const client = await connect();
      await ok(client, "task_create");
      await ok(client, "request_takeover", { reason: "sign in" });
      fake.handBack();
      await ok(client, "resume_control");
      await ok(client, "page_open", { url: "https://example.com/" });
    });

    test("a cut outline says how to get the rest", async () => {
      fake.texts = Array.from({ length: 40 }, (_, index) => "Story " + index);
      const client = await opened();
      expect((await ok(client, "page_snapshot", { maxLines: 20 })).text).toContain("larger maxLines (up to 1000)");
      expect((await ok(client, "page_snapshot")).text).toContain("Story 39");
    });

    for (const [limit, advice] of [
      ["Too many tabs are open.", "page_close"],
      ["Too many tasks.", "task_stop"],
      ["Too many agents are connected.", "stop another agent"]
    ] as const) {
      test("limit reached: " + limit, async () => {
        fake.createError = { status: 429, code: "TOO_MANY", message: limit };
        expect(await fails(await connect(), "task_create", "TOO_MANY")).toContain(advice);
      });
    }

    test("local tool descriptions say what stays open", async () => {
      const tools = (await (await connect()).listTools()).tools;
      const described = (name: string) => tools.find((tool) => tool.name === name)!.description!;
      expect(described("task_stop")).toContain("stay open");
      expect(described("page_list")).not.toContain("dialog");
    });

    test("the browser's own reasons for refusing a Space are passed on", async () => {
      fake.createError = { status: 409, code: "SPACES_OFF", message: "Spaces are turned off." };
      expect(await fails(await connect(), "task_create", "SPACES_OFF")).toContain("Spaces are turned off.");
    });
  });
}
