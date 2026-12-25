// `mcp --local` over stdio against the fake browser, run both from source under Bun and as the one-file
// bundle under Node (what a user without Bun runs).
import { afterAll, afterEach, beforeAll, beforeEach, describe, expect, test } from "bun:test";
import { execFileSync, spawnSync } from "node:child_process";
import { existsSync, mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { StdioClientTransport } from "@modelcontextprotocol/sdk/client/stdio.js";
import { FakeLocalBrowser, type FakeProfile } from "./fake-local-browser";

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

    async function connect(extra: Record<string, string> = {}): Promise<Client> {
      const client = new Client({ name: "Test agent", version: "1" });
      await client.connect(new StdioClientTransport({
        command, args: [script, "mcp", "--local", "--browser", fake.browserId], env: { ...environment(), ...extra }, stderr: "pipe"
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

    async function until(done: () => boolean) {
      for (let attempt = 0; attempt < 250 && !done(); attempt += 1) await new Promise((next) => setTimeout(next, 20));
      expect(done()).toBe(true);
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
      await ok(await connect(), "task_create", { name: "Read the news" });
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

    const creates = () => fake.requests.filter((request) => request === "POST /product/spaces/create").length;
    const work: FakeProfile = { id: "p-4be01c77", name: "Work", isDefault: true };
    const shop: FakeProfile = { id: "p-90d2aa15", name: "Shop", isDefault: false };

    test("a local task needs a name, and nothing is opened without one", async () => {
      const client = await connect();
      const tools = (await client.listTools()).tools;
      const schema = (name: string) => tools.find((tool) => tool.name === name)!.inputSchema as any;
      expect(schema("task_create").required).toEqual(["name"]);
      expect(Object.keys(schema("task_create").properties).sort()).toEqual(["emptyProfile", "name", "profile"]);
      expect(schema("control_status").properties.waitSeconds.maximum).toBe(25);
      expect(schema("request_takeover").properties.reason.maxLength).toBe(200);
      expect((await call(client, "task_create")).error).toBe(true);
      await fails(client, "task_create", "INVALID_INPUT", { name: "x", profile: "Work", emptyProfile: true });
      expect(fake.sessions).toBe(0);
      expect(client.getInstructions()).toContain("opens in the background");
    });

    test("two names are two sessions with their own tokens, and Stop on one leaves the other", async () => {
      const client = await connect();
      const train = (await ok(client, "task_create", { name: "Book the 9am train" })).data;
      const trainPage = (await ok(client, "page_open", { url: "https://train.example/" })).data.page.pageId;
      const prices = (await ok(client, "task_create", { name: "Compare prices" })).data;
      await ok(client, "page_open", { url: "https://shop.example/" });
      expect([fake.sessions, fake.live.length, train.spaceId === prices.spaceId]).toEqual([2, 2, false]);
      // The fake refuses a token on another session's Space, so both working shows each uses its own.
      await ok(client, "page_snapshot", { taskId: train.taskId });
      await ok(client, "page_snapshot", { taskId: prices.taskId });
      const listed = await ok(client, "task_list");
      expect(listed.data.tasks.map((task: any) => task.name).sort()).toEqual(["Book the 9am train", "Compare prices"]);
      expect(listed.text).toContain('"Compare prices" empty profile');
      fake.end("stopped_by_user", fake.sessionOf("Compare prices"));
      await new Promise((done) => setTimeout(done, 100));
      await fails(client, "page_snapshot", "SESSION_ENDED", { taskId: prices.taskId });
      await ok(client, "page_snapshot", { taskId: train.taskId, pageId: trainPage });
      expect((await ok(client, "task_list")).data.tasks).toHaveLength(1);
      // task_stop releases that name's session only.
      await ok(client, "task_create", { name: "Third" });
      await ok(client, "task_stop", { taskId: train.taskId });
      expect(fake.live.map((session) => session.space!.name)).toEqual(["Third"]);
    });

    test("the same name uses the session this server holds", async () => {
      const client = await opened();
      const again = await ok(client, "task_create", { name: "  read   THE news " });
      expect([fake.sessions, creates(), again.data.continued, again.data.profileChosenBy]).toEqual([1, 1, true, "space"]);
      expect(again.data.name).toBe("Read the news");
      expect(again.text).toContain("continues in its open Space.");
      expect(again.text).toContain("https://news.ycombinator.com/");
      // The pages the server opened under this name are the new task's, without adopt.
      await ok(client, "page_snapshot");
    });

    test("a later agent continues in the Space, or waits for Hand back", async () => {
      const first = await connect();
      const made = await ok(first, "task_create", { name: "Read the news" });
      expect(made.text).toContain("started in a new Space. The user is not looking at it. It uses an empty profile without sign-ins. Next: page_open.");
      await ok(first, "page_open", { url: "https://news.ycombinator.com/" });
      await first.close();
      await until(() => fake.live.length === 0);

      const second = await connect();
      const continued = await ok(second, "task_create", { name: "Read the news" });
      expect([continued.data.spaceId, continued.data.continued, continued.data.control]).toEqual([made.data.spaceId, true, "agent"]);
      expect(continued.data.pages.map((page: any) => page.url)).toEqual(["https://news.ycombinator.com/"]);
      expect(continued.text).toContain("Next: page_snapshot.");
      await fails(second, "page_navigate", "SNAPSHOT_REQUIRED", { url: "https://example.com/" });
      await ok(second, "page_snapshot");
      await second.close();
      await until(() => fake.live.length === 0);

      fake.use("Read the news");
      const third = await connect();
      const waiting = await ok(third, "task_create", { name: "Read the news" });
      expect([waiting.data.control, waiting.data.continued, waiting.data.pages]).toEqual(["human", true, undefined]);
      expect(waiting.text).toContain("but the user has used it since. They have to open it and press Hand back first.");
      expect(waiting.text).toContain("waitSeconds 25");
      expect(waiting.text).not.toContain("news.ycombinator");
      for (const [name, args] of [["page_snapshot", {}], ["page_list", {}], ["page_open", { url: "https://example.com/" }]] as const) {
        await fails(third, name, "PERSON_IN_CONTROL", args);
      }
      // Waiting answers when control changes, not after the whole time.
      const started = Date.now();
      const status = call(third, "control_status", { waitSeconds: 25 });
      await until(() => fake.heldViews > 0);
      fake.handBack();
      expect((await status).data.control).toBe("agent");
      expect((await status).text).toContain("page_list");
      expect(Date.now() - started).toBeLessThan(10_000);
      expect(await fails(third, "page_snapshot", "NO_PAGE")).toContain("page_list");
      const listed = await ok(third, "page_list");
      expect(listed.data.pages[0].ownedByTask).toBe(false);
      await ok(third, "page_snapshot", { pageId: listed.data.pages[0].pageId, adopt: true });
    });

    test("waiting ends after its time, and does not wait while the agent has control", async () => {
      const client = await opened();
      const at = Date.now();
      await ok(client, "control_status", { waitSeconds: 25 });
      expect(Date.now() - at).toBeLessThan(5_000);
      expect(fake.heldViews).toBe(0);
      await ok(client, "request_takeover", { reason: "Please sign in to the train site" });
      expect(fake.reasons).toEqual(["Please sign in to the train site"]);
      expect((await ok(client, "control_status", { waitSeconds: 1 })).data.control).toBe("human");
      const stopped = call(client, "control_status", { waitSeconds: 25 });
      await until(() => fake.heldViews > 1);
      fake.end("stopped_by_user");
      expect((await stopped).text).toStartWith("[SESSION_ENDED]");
    });

    test("a name another agent holds is refused and leaves no session", async () => {
      await opened();
      const other = await connect();
      expect(await fails(other, "task_create", "NAME_IN_USE", { name: "read the news" })).toContain("Use another name");
      await until(() => fake.live.length === 1);
      await ok(other, "task_create", { name: "Something else" });
    });

    test("profile_list opens no session", async () => {
      const client = await connect();
      expect((await ok(client, "profile_list")).text)
        .toBe("The user has not let agents use a profile. Tasks start in an empty profile without sign-ins.");
      fake.profiles = [work, shop];
      const listed = await ok(client, "profile_list");
      expect(listed.text).toBe("Profiles you may use: Work (p-4be01c77, default), Shop (p-90d2aa15). Tasks there run with the user's sign-ins.");
      expect(listed.data.profiles).toEqual([work, shop]);
      expect(fake.sessions).toBe(0);
    });

    test("which profile a task gets, and what it is told", async () => {
      fake.profiles = [work, shop];
      const client = await connect();
      const byDefault = await ok(client, "task_create", { name: "a" });
      expect(byDefault.text).toContain('It uses the user\'s profile "Work", with their sign-ins, because they used it last. ' +
        'Also available: "Shop". For another one, stop this task and start one under another name.');
      expect(byDefault.data.profile).toEqual({ kind: "shared", id: work.id, name: "Work" });
      expect(byDefault.data.profileChosenBy).toBe("browser");
      expect(byDefault.data.availableProfiles).toEqual([{ id: work.id, name: "Work" }, { id: shop.id, name: "Shop" }]);
      const byName = await ok(client, "task_create", { name: "b", profile: "shop" });
      expect(byName.text).toContain('It uses the user\'s profile "Shop", with their sign-ins. Next: page_open.');
      expect(byName.data.profileChosenBy).toBe("agent");
      expect((await ok(client, "task_create", { name: "c", profile: shop.id })).data.profile.name).toBe("Shop");
      const empty = await ok(client, "task_create", { name: "d", emptyProfile: true });
      expect(empty.text).toContain("It uses an empty profile without sign-ins.");
      await ok(client, "task_create", { name: "e", emptyProfile: false });
      expect(fake.creates.slice(1)).toEqual([
        { name: "b", profile: "shop" }, { name: "c", profile: shop.id }, { name: "d", emptyProfile: true }, { name: "e" }
      ]);
      fake.profiles = [work];
      expect((await ok(client, "task_create", { name: "f" })).text).toContain('"Work", with their sign-ins. Next: page_open.');
    });

    test("profile errors, for a new name and for one this server holds", async () => {
      fake.profiles = [work, shop];
      const client = await connect();
      expect(await fails(client, "task_create", "PROFILE_NOT_AVAILABLE", { name: "a", profile: "Nobody" })).toContain("Settings > Labs");
      expect(fake.live.length).toBeLessThanOrEqual(1);
      await until(() => fake.live.length === 0);
      await ok(client, "task_create", { name: "a", profile: "Work" });
      const sent = creates();
      await ok(client, "task_create", { name: "a", profile: work.id });
      await fails(client, "task_create", "NAME_IN_OTHER_PROFILE", { name: "a", profile: "Shop" });
      await fails(client, "task_create", "NAME_IN_OTHER_PROFILE", { name: "a", emptyProfile: true });
      await fails(client, "task_create", "PROFILE_NOT_AVAILABLE", { name: "a", profile: "Nobody" });
      fake.profiles = [work, shop, { id: "p-1", name: "shop", isDefault: false }];
      await fails(client, "task_create", "PROFILE_AMBIGUOUS", { name: "a", profile: "Shop" });
      await fails(client, "task_create", "PROFILE_AMBIGUOUS", { name: "b", profile: "Shop" });
      fake.profiles = [shop];
      await fails(client, "task_create", "NAME_NOT_AVAILABLE", { name: "a" });
      // Only the request for "b" reached the browser.
      expect(creates()).toBe(sent + 1);
    });

    test("the browser's answers to a name are passed on", async () => {
      for (const [status, code] of [
        [400, "INVALID_NAME"], [409, "NAME_IN_OTHER_PROFILE"], [409, "NAME_NOT_AVAILABLE"], [409, "TOO_MANY_SPACES"]
      ] as const) {
        fake.createError = { status, code, message: "No: " + code };
        expect(await fails(await connect(), "task_create", code, { name: "x" })).toContain("No: " + code);
      }
      await until(() => fake.live.length === 0);
    });

    test("a browser of protocol version 1 is refused", async () => {
      const client = await connect();
      fake.protocolVersions = [1];
      expect(await fails(client, "task_create", "BROWSER_VERSION", { name: "x" })).toContain("Update CloudChromium");
      await fails(client, "profile_list", "BROWSER_VERSION");
      expect(fake.sessions).toBe(0);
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
      await ok(client, "task_create", { name: "Read the news" });
      expect(fake.sessions).toBe(2);
      // An id from the ended session never means the new task.
      await fails(client, "page_open", "TASK_ENDED", { taskId: first, url: "https://example.com/" });
      // The name continues in its Space, which has to be looked at before anything is done in it.
      await fails(client, "page_open", "SNAPSHOT_REQUIRED", { url: "https://example.com/" });
      await ok(client, "page_snapshot");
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
      ["stopped_by_user", "The user stopped the agent. Do not start again unless they ask you to."],
      ["space_closed", "The user closed the agent's Space."],
      ["disabled", "The user turned off local agents in Settings."],
      ["browser_quit", "The browser was closed. Do not start another browser"],
      ["sharing_changed", "no longer lets agents use this profile"]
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
        await ok(client, "task_create", { name: "Read the news" });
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
      expect(await fails(client, "task_create", "BROWSER_UNREACHABLE", { name: "Read the news" })).toContain("never starts a browser");
    });

    test("a slow site: page_open waits for it, and a first listing without it is not a closed page", async () => {
      const client = await connect();
      await ok(client, "task_create", { name: "Read the news" });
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
      await ok(client, "task_create", { name: "Read the news" });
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

    test("a new task in the same Space right after Hand back needs a look first", async () => {
      const client = await opened();
      fake.takeOver();
      fake.handBack();
      const again = await ok(client, "task_create", { name: "Read the news" });
      expect(again.data.continued).toBe(true);
      expect(again.data.pages).toHaveLength(1);
      // task.create touches no page, so it needs no look of its own.
      expect(fake.requests).not.toContain("page.snapshot");
      await fails(client, "page_navigate", "SNAPSHOT_REQUIRED", { url: "https://example.com/" });
      await ok(client, "page_snapshot");
      await ok(client, "page_navigate", { url: "https://example.com/" });
    });

    test("Hand back with no page to look at lets the agent go on", async () => {
      const client = await connect();
      await ok(client, "task_create", { name: "Read the news" });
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
        expect(await fails(await connect(), "task_create", "TOO_MANY", { name: "x" })).toContain(advice);
      });
    }

    test("request_takeover while the person has control already: Hand back gives the task back", async () => {
      const client = await opened();
      fake.takeOver();
      const asked = await ok(client, "request_takeover", { reason: "sign in" });
      expect(asked.text).not.toContain("could not be told");
      expect(asked.data).toMatchObject({ control: "human", serverPaused: true });
      expect((await ok(client, "control_status")).data.control).toBe("human");
      fake.handBack();
      expect((await ok(client, "control_status")).data).toMatchObject({ control: "agent", snapshotRequired: true });
      await ok(client, "page_snapshot");
    });

    test("two tasks of one name both ask for the person: Hand back gives both back", async () => {
      const client = await opened();
      const second = (await ok(client, "task_create", { name: "Read the news" })).data.taskId;
      const first = (await ok(client, "task_list")).data.tasks[0].taskId;
      await ok(client, "request_takeover", { taskId: first });
      expect((await ok(client, "request_takeover", { taskId: second })).data.serverPaused).toBe(true);
      expect((await ok(client, "control_status", { taskId: second })).data.serverState).toBe("interrupted");
      fake.handBack();
      for (const taskId of [first, second]) {
        expect((await ok(client, "control_status", { taskId })).data.control).toBe("agent");
      }
    });

    test("a takeover the browser never heard of does not hold the task for ever", async () => {
      const client = await opened();
      fake.interruptFailures = 1;
      expect((await ok(client, "request_takeover")).data.serverPaused).toBe(false);
      const status = await ok(client, "control_status");
      expect(status.data.control).toBe("agent");
      expect(status.text).not.toContain("handed control back");
      await ok(client, "page_snapshot");
    });

    test("too many sessions of this server's own says how to free one", async () => {
      const client = await connect();
      for (let number = 1; number <= 8; number += 1) await ok(client, "task_create", { name: "n" + number });
      expect(await fails(client, "task_create", "TOO_MANY", { name: "n9" })).toContain("task_stop");
    });

    test("a slow or failed page listing still gives the task, and says to look", async () => {
      const client = await opened();
      const first = (await ok(client, "task_list")).data.tasks[0].taskId;
      await ok(client, "task_stop", { taskId: first });
      fake.listFailures = ["DEADLINE_EXCEEDED"];
      const again = await ok(await connect(), "task_create", { name: "Read the news" });
      expect(again.data.pages).toBeUndefined();
      expect(again.text).toContain("could not be listed");
      expect(again.text).toEndWith("Next: page_snapshot.");
    });

    test("a listing that never answers in time does not lose the task", async () => {
      const client = await opened();
      await ok(client, "task_stop", { taskId: (await ok(client, "task_list")).data.tasks[0].taskId });
      // Longer than the whole call may take.
      fake.listDelayMs = 6_000;
      const later = await connect({ CLOUD_CHROME_MCP_ACTION_TIMEOUT_MS: "2000" });
      const again = await ok(later, "task_create", { name: "Read the news" });
      expect(again.data.pages).toBeUndefined();
      fake.listDelayMs = 0;
      // The look it asks for works, without a page named.
      await ok(later, "page_snapshot", { taskId: again.data.taskId });
    }, 30_000);

    test("a Space that continues at once does not say the person changed it", async () => {
      const client = await opened();
      await ok(client, "task_stop");
      await ok(client, "task_create", { name: "Read the news" });
      expect((await ok(client, "control_status")).text).not.toContain("person handed control back");
      const refused = await fails(client, "page_open", "SNAPSHOT_REQUIRED", { url: "https://example.com/" });
      expect(refused).toContain("was open already");
      expect(refused).not.toContain("person");
      await ok(client, "page_snapshot");
      // After a real takeover the usual words are back.
      fake.takeOver();
      fake.handBack();
      expect(await fails(client, "page_open", "SNAPSHOT_REQUIRED", { url: "https://example.com/" })).toContain("the person");
    });

    test("a sign-in in an empty profile is not denied to the next task", async () => {
      const client = await opened();
      await ok(client, "task_stop");
      const again = await ok(client, "task_create", { name: "Read the news" });
      expect(again.text).toContain("Sign-ins the user made in this Space are still there.");
      expect(again.text).not.toContain("without sign-ins");
    });

    test("names that differ in hidden characters are one Space", async () => {
      const client = await connect();
      await ok(client, "task_create", { name: "Trip" });
      expect((await ok(client, "task_create", { name: "T\u200brip\u0007" })).data.continued).toBe(true);
      expect(fake.live.length).toBe(1);
    });

    test("local tool descriptions say what stays open", async () => {
      const tools = (await (await connect()).listTools()).tools;
      const described = (name: string) => tools.find((tool) => tool.name === name)!.description!;
      expect(described("task_stop")).toContain("stay open");
      expect(described("page_list")).not.toContain("dialog");
    });

    test("the browser's own reasons for refusing a Space are passed on", async () => {
      fake.createError = { status: 409, code: "SPACES_OFF", message: "Spaces are turned off." };
      expect(await fails(await connect(), "task_create", "SPACES_OFF", { name: "x" })).toContain("Spaces are turned off.");
    });
  });
}
