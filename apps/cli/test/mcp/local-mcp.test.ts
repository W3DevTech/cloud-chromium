// `mcp --local` over stdio against the fake browser, run both from source under Bun and as the one-file
// bundle under Node (what a user without Bun runs).
import { afterAll, afterEach, beforeAll, beforeEach, describe, expect, test } from "bun:test";
import { execFileSync, spawnSync } from "node:child_process";
import { existsSync, mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { StdioClientTransport } from "@modelcontextprotocol/sdk/client/stdio.js";
import { FakeLocalBrowser, fakeRef, type FakeControl, type FakeProfile } from "./fake-local-browser";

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
      expect(client.getInstructions()).toContain("click, type, choose, press keys and scroll");
      expect(client.getInstructions()).not.toContain("cannot click");
      const tools = (await client.listTools()).tools;
      expect(tools.map((tool) => tool.name)).toContain("scroll");
      expect(JSON.stringify(tools)).not.toMatch(/cannot click|cannot type|click or type/i);
      expect((await ok(client, "task_list")).text).toBe("No tasks.");
      expect(fake.sessions).toBe(0);
      await ok(client, "task_create", { name: "Read the news" });
      expect([fake.sessions, fake.clientNames[0]]).toEqual([1, "Test agent"]);
      const page = await ok(client, "page_open", { url: "https://news.ycombinator.com/" });
      expect(page.text).toContain("https://news.ycombinator.com/");
      const snapshot = await ok(client, "page_snapshot");
      expect(snapshot.text).toContain('- link "Example story"');
      expect(snapshot.text).toContain('- link "Example story" [ref=e1]');
      expect(snapshot.text).not.toContain("no ref");
      // Nameless wrappers take no lines.
      expect(snapshot.text).not.toContain("genericContainer");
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

    test("a browser of another protocol version is refused, and which side is behind is said", async () => {
      const client = await connect();
      fake.protocolVersions = [2];
      expect(await fails(client, "task_create", "BROWSER_VERSION", { name: "x" })).toContain("Update CloudChromium:");
      await fails(client, "profile_list", "BROWSER_VERSION");
      fake.protocolVersions = [4];
      expect(await fails(client, "task_create", "BROWSER_VERSION", { name: "x" })).toContain("Update this MCP server:");
      expect(fake.sessions).toBe(0);
    });

    test("tools the connection does not offer are refused and send nothing", async () => {
      const client = await opened();
      const sent = fake.requests.length;
      for (const [name, args] of [
        ["screenshot", {}], ["page_errors", {}],
        ["wait_for", { textGone: "x" }], ["wait_for", { selector: "a" }], ["wait_for", { text: "x", networkIdle: true }]
      ] as const) {
        expect(await fails(client, name, "UNSUPPORTED_ENDPOINT", args)).toContain("is not available on the local connection yet");
      }
      expect(await fails(client, "press_key", "INVALID_INPUT", { key: "a" })).toContain("type tool");
      // Elements are named by ref alone.
      for (const [name, args] of [
        ["click", { selector: "a" }], ["click", { x: 1, y: 2 }], ["type", { selector: "input", text: "x" }]
      ] as const) {
        expect((await call(client, name, args)).error).toBe(true);
      }
      const schema = (await client.listTools()).tools.find((tool) => tool.name === "click")!.inputSchema as any;
      expect([Object.keys(schema.properties).sort(), schema.required]).toEqual([["adopt", "pageId", "ref", "taskId"], ["ref"]]);
      expect(fake.requests.length).toBe(sent);
    });

    const form: FakeControl[] = [
      { id: 10, role: "textField", name: "From", value: "" },
      { id: 11, role: "textField", name: "Password", password: true, value: "" },
      { id: 12, role: "comboBoxSelect", name: "Class", value: "Second", options: ["First", "Second"] },
      { id: 13, role: "button", name: "Pay now" },
      { id: 14, role: "button", name: "Next page", href: "https://train.example/next" }
    ];
    /** The agent's ref of the line that names `name`. */
    const refOf = (snapshot: string, name: string): string =>
      new RegExp('"' + name + '" \\[ref=(e\\d+)\\]').exec(snapshot)![1]!;

    async function onForm(): Promise<{ client: Client; pageId: string; ref: (name: string) => string; text: string }> {
      fake.controls = form;
      const client = await connect();
      await ok(client, "task_create", { name: "Book the 9am train" });
      const pageId = (await ok(client, "page_open", { url: "https://train.example/" })).data.page.pageId;
      const snapshot = await ok(client, "page_snapshot");
      return { client, pageId, ref: (name) => refOf(snapshot.text, name), text: snapshot.text };
    }

    test("a snapshot has refs, and click, type, select, keys and scroll act on them", async () => {
      const { client, pageId, ref, text } = await onForm();
      expect(text).toContain('- comboBoxSelect "Class" [ref=' + ref("Class") + '] value="Second"');
      const again = await ok(client, "page_snapshot");
      // The same element keeps its ref, and the elements listed are the ones to act on.
      expect(refOf(again.text, "Pay now")).toBe(ref("Pay now"));
      expect(again.data.elements.map((element: any) => element.name)).toEqual(["Example story", "From", "Password", "Class", "First", "Second", "Pay now", "Next page"]);
      const page = { pageId, documentGeneration: 1 };

      const clicked = await ok(client, "click", { ref: ref("Pay now") });
      expect(clicked.text).toContain('Clicked ref ' + ref("Pay now") + ' (button "Pay now")');
      expect(fake.actions.at(-1)).toEqual({
        method: "page.element_click", pageId, document: 1,
        params: { target: { ref: fakeRef(page, 13) }, presentation: { targetName: "Pay now" } }
      });

      const typed = await ok(client, "type", { ref: ref("From"), text: "Lisbon" });
      expect([typed.data.verified, typed.data.submitted, typed.data.leftField]).toEqual([true, false, true]);
      expect(fake.actions.at(-1)!.params).toMatchObject({ target: { ref: fakeRef(page, 10) }, value: "Lisbon", leaveField: true });

      const secret = await ok(client, "type", { ref: ref("Password"), text: "correct horse battery", submit: true });
      expect(secret.text + JSON.stringify(secret.data)).not.toContain("correct horse");
      expect(secret.text).toContain("and pressed Enter");
      expect(fake.actions.slice(-2).map((action) => [action.method, action.params.leaveField, action.params.key]))
        .toEqual([["page.element_fill", false, undefined], ["page.element_press", undefined, "Enter"]]);

      await ok(client, "select_option", { ref: ref("Class"), label: "First" });
      expect(await fails(client, "select_option", "OPTION_NOT_FOUND", { ref: ref("Class"), label: "Third" })).toContain("page_snapshot");
      await fails(client, "select_option", "TARGET_NOT_SELECT", { ref: ref("From"), index: 0 });
      await fails(client, "type", "TARGET_NOT_EDITABLE", { ref: ref("Pay now"), text: "x" });

      await ok(client, "press_key", { key: " " });
      expect(fake.actions.at(-1)!.params).toEqual({ key: "Space" });
      await ok(client, "press_key", { key: "Shift+Tab" });

      await ok(client, "scroll", { direction: "down" });
      expect(fake.actions.at(-1)).toMatchObject({ method: "page.scroll", params: { direction: "down" }, document: 1 });
      expect(fake.actions.at(-1)!.params.target).toBeUndefined();
      expect((await ok(client, "scroll", { direction: "left" })).text).toContain("Nothing moved left");
      await ok(client, "scroll", { ref: ref("Class"), direction: "up" });
      expect(fake.actions.at(-1)!.params).toEqual({ direction: "up", target: { ref: fakeRef(page, 12) } });
      await fails(client, "click", "REF_UNKNOWN", { ref: "e999" });
    });

    test("after a click loads another page the old refs are refused and nothing is sent", async () => {
      const { client, ref } = await onForm();
      await ok(client, "click", { ref: ref("Next page") });
      const sent = fake.actions.length;
      await fails(client, "click", "REF_STALE", { ref: ref("Pay now") });
      expect(fake.actions.length).toBe(sent);
      const next = await ok(client, "page_snapshot");
      expect(refOf(next.text, "Pay now")).not.toBe(ref("Pay now"));
      await fails(client, "click", "REF_UNKNOWN", { ref: ref("Pay now") });
    });

    test("why an element was not acted on is passed on", async () => {
      const { client, ref } = await onForm();
      for (const [reason, code] of [
        ["not_found", "REF_NOT_FOUND"], ["gone", "REF_NOT_FOUND"], ["changed", "REF_CHANGED"], ["not_visible", "TARGET_NOT_VISIBLE"],
        ["disabled", "TARGET_DISABLED"], ["obscured", "TARGET_OBSCURED"], ["obscured_by_frame", "TARGET_OBSCURED"], ["not_for_agents", "NOT_FOR_AGENTS"], ["file_needed", "FILE_NEEDED"],
        ["secret_in_form", "SECRET_IN_FORM"], ["wrong_field", "WRONG_FIELD"], ["http_sign_in", "HTTP_SIGN_IN"],
        ["download", "DOWNLOAD_REFUSED"], ["other_program", "OTHER_PROGRAM"], ["on_another_computer", "NOT_FOR_AGENTS"]
      ] as const) {
        fake.actionFailures = [{ failure: { reason, by: "div.banner" } }];
        await fails(client, "click", code, { ref: ref("Pay now") });
      }
      // Each was sent once: nothing is tried again.
      expect(fake.actions.length).toBe(15);
      fake.actionFailures = [{ failure: { reason: "disabled", option: "Sleeper" } }];
      expect((await call(client, "click", { ref: ref("Pay now") })).text).toContain('The option "Sleeper" of ref');
      // The local browser gives the reason alone.
      for (const reason of ["obscured", "not_editable", "not_select", "option_not_found"]) {
        fake.actionFailures = [{ failure: { reason } }];
        expect((await call(client, "click", { ref: ref("Pay now") })).text).not.toContain("undefined");
      }
      fake.actionFailures = [{ failure: { reason: "focus_moved" } }];
      await fails(client, "type", "VALUE_NOT_APPLIED", { ref: ref("From"), text: "x" });
      fake.actionFailures = [{ failure: { reason: "not_for_agents" } }];
      await fails(client, "press_key", "NOT_FOR_AGENTS", { key: "Enter" });
      fake.actionFailures = [{ failure: { reason: "secret_in_form" } }];
      await fails(client, "scroll", "SECRET_IN_FORM", { direction: "down" });
    }, 30_000);

    test("a key with the focus in another site's frame says so, also after typing", async () => {
      const { client, ref } = await onForm();
      fake.focusElsewhere = true;
      const tab = await fails(client, "press_key", "FOCUS_ELSEWHERE", { key: "Tab" });
      expect(tab).toContain("no key was pressed");
      expect(tab).toContain("Click an element");
      const typed = await fails(client, "type", "FOCUS_ELSEWHERE", { ref: ref("From"), text: "Lisbon", submit: true });
      expect(typed).toContain("The text is in the field.");
    });

    test("typing that stopped part way does not claim that nothing was typed", async () => {
      fake.controls = [{ id: 20, role: "textField", name: "Code", value: "", movesFocusAfter: 1 }];
      const client = await opened();
      const snapshot = await ok(client, "page_snapshot");
      const said = await fails(client, "type", "VALUE_NOT_APPLIED", { ref: refOf(snapshot.text, "Code"), text: "493817" });
      expect(said).toContain("after 1 of 6 characters");
      expect(said).not.toContain("nothing was typed");
      expect(fake.actions.length).toBe(1);
    });

    test("state, addresses, a slow submit and a new tab are all told", async () => {
      fake.controls = [
        { id: 30, role: "checkBox", name: "Send me offers", checked: "true" },
        { id: 31, role: "button", name: "Continue", disabled: true },
        { id: 32, role: "link", name: "Booking", href: "https://train.example/booking/" + "x".repeat(200) },
        { id: 33, role: "link", name: "Place order", href: "https://train.example/done" }
      ];
      const client = await opened();
      const first = await ok(client, "page_snapshot");
      expect(first.text).toContain('"Send me offers" [ref=' + refOf(first.text, "Send me offers") + "] checked");
      expect(first.text).toContain('"Continue" [ref=' + refOf(first.text, "Continue") + "] disabled");
      expect(first.text).toContain('href="https://train.example/booking/' + "x".repeat(200) + '"');
      await ok(client, "click", { ref: refOf(first.text, "Send me offers") });
      expect((await ok(client, "page_snapshot")).text).toContain("] unchecked");
      fake.actionExtra = [{ refused: "new_tab", refusedUrl: "https://train.example/booking/" }];
      const refused = await ok(client, "click", { ref: refOf(first.text, "Send me offers") });
      expect(refused.text).toContain("[NEW_TAB]");
      expect(refused.text).toContain("https://train.example/booking/");
      fake.clickLoadDelayMs = 60_000;
      const sent = await ok(client, "click", { ref: refOf(first.text, "Place order") });
      expect(sent.text).toContain("do not repeat this");
      expect((await ok(client, "page_snapshot")).text).toContain("Do not repeat the last action");
    });

    test("what was refused while no action ran is told with the next look", async () => {
      const client = await opened();
      const page = [...fake.session!.space!.pages.values()][0]!;
      page.refused = { refused: "new_tab", refusedUrl: "https://signin.example/" };
      // A listing takes it from the browser first.
      await ok(client, "page_list");
      const look = await ok(client, "page_snapshot");
      expect(look.text).toContain("Since you last looked: [NEW_TAB]");
      expect(look.text).toContain("https://signin.example/");
      expect((await ok(client, "page_snapshot")).text).not.toContain("Since you last looked");
    });

    test("page_open says when the address asked for a sign-in or led to a closed page", async () => {
      const client = await opened();
      fake.refuses.set("https://router.example/", "http_sign_in");
      await fails(client, "page_open", "HTTP_SIGN_IN", { url: "https://router.example/" });
      fake.refuses.set("https://jump.example/", "not_for_agents");
      await fails(client, "page_open", "NOT_FOR_AGENTS", { url: "https://jump.example/" });
    });

    test("an action that may have happened says so, and is not repeated", async () => {
      const { client, ref } = await onForm();
      const unanswered = [
        { status: "unknown" as const, errorCode: "OUTCOME_UNKNOWN" }, { errorCode: "DEADLINE_EXCEEDED" }
      ];
      for (const planned of unanswered) {
        for (const [name, args] of [
          ["click", { ref: ref("Pay now") }], ["type", { ref: ref("From"), text: "x", submit: true }],
          ["select_option", { ref: ref("Class"), index: 0 }], ["press_key", { key: "Enter" }], ["scroll", { direction: "down" }]
        ] as const) {
          const sent = fake.actions.length;
          fake.actionFailures = [planned];
          const said = await fails(client, name, "OUTCOME_UNKNOWN", args);
          expect(said).toContain("may or may not have happened");
          expect(said).toContain("Do not repeat it yet");
          expect(fake.actions.length).toBe(sent + 1);
        }
      }
    });

    test("an action the browser never answers times out as possibly done", async () => {
      extra = { CLOUD_CHROME_MCP_ACTION_TIMEOUT_MS: "1000" };
      const { client, ref } = await onForm();
      fake.beforeAction = () => {
        // Hold the whole fake for longer than the tool waits.
        const until = Date.now() + 1_500;
        while (Date.now() < until) { /* busy */ }
        return true;
      };
      const said = (await call(client, "click", { ref: ref("Pay now") })).text;
      expect(said).toMatch(/^\[(TOOL_TIMEOUT|OUTCOME_UNKNOWN)\]/);
      expect(said).toContain("page_snapshot");
      expect(fake.actions.length).toBe(1);
    });

    const space = () => fake.session!.space!;

    test("a tab a click opens is the task's and the one used next, and pageId goes back", async () => {
      fake.controls = [
        { id: 40, role: "link", name: "Terms", href: "https://shop.example/terms", opens: "https://shop.example/terms" },
        { id: 41, role: "button", name: "Buy" }
      ];
      const client = await opened();
      const first = (await ok(client, "page_snapshot")).text;
      const home = [...space().pages.keys()][0]!;
      const clicked = await ok(client, "click", { ref: refOf(first, "Terms") });
      const tab = clicked.data.opened as string;
      expect(clicked.text).toContain("It opened a new tab, page " + tab);
      expect((await ok(client, "page_snapshot")).data.page.pageId).toBe(tab);
      const list = await ok(client, "page_list");
      expect(list.text).toContain("- " + tab + " (active) (task)");
      expect(list.text).toContain("(opened by " + home + ")");
      // A ref of the other tab names its page.
      expect((await ok(client, "click", { ref: refOf(first, "Buy") })).data.pageId).toBe(home);
      expect((await ok(client, "page_snapshot", { pageId: tab })).data.page.pageId).toBe(tab);
      await ok(client, "page_close", { pageId: tab });
      expect((await ok(client, "page_snapshot", { pageId: home })).text).not.toContain("Since you last looked");
    });

    test("a tab opened while no command ran is the task's; one no page of it opened is not", async () => {
      const client = await opened();
      const home = [...space().pages.keys()][0]!;
      const mine = fake.open("https://late.example/", home);
      const further = fake.open("https://later.example/", mine.pageId);
      const theirs = fake.open("https://persons.example/");
      const look = await ok(client, "page_snapshot", { pageId: home });
      expect(look.text).toContain("Since you last looked: Page " + home + " opened a new tab, page " + mine.pageId);
      expect(look.text).toContain("page " + further.pageId);
      expect(look.text).not.toContain(theirs.pageId);
      await ok(client, "page_snapshot", { pageId: further.pageId });
      await fails(client, "page_snapshot", "PAGE_NOT_OWNED", { pageId: theirs.pageId });
      // A second task of the Space has not opened them, and listed tabs stay the first one's.
      const second = await ok(client, "task_create", { name: "Read the news" });
      expect(second.data.pages.map((page: any) => page.pageId)).toEqual([home, mine.pageId, further.pageId]);
    });

    test("a sign-in pop-up: signed in there, it closes itself, and the opener is next", async () => {
      fake.controls = [{ id: 50, role: "button", name: "Sign in with Example", opens: "https://accounts.example/signin" }];
      fake.controlsAt.set("https://accounts.example/signin", [
        { id: 51, role: "textField", name: "Email", value: "" },
        { id: 52, role: "textField", name: "Password", password: true, value: "" },
        { id: 53, role: "button", name: "Continue", closes: true }
      ]);
      fake.logins = [{ origin: "https://accounts.example", accountId: "a1", username: "anna@example.com", password: "Made-Up-Popup-99" }];
      const client = await opened();
      const home = [...space().pages.keys()][0]!;
      const clicked = await ok(client, "click", { ref: refOf((await ok(client, "page_snapshot")).text, "Sign in with Example") });
      const popup = clicked.data.opened as string;
      const form = (await ok(client, "page_snapshot")).text;
      const filled = await ok(client, "sign_in", { usernameRef: refOf(form, "Email"), passwordRef: refOf(form, "Password"), reason: "To sign in" });
      expect([filled.data.status, filled.data.pageId]).toEqual(["filled", popup]);
      expect(filled.text).not.toContain("Made-Up-Popup");
      const done = await ok(client, "click", { ref: refOf(form, "Continue") });
      expect(done.text).toContain("Page " + popup + " then closed itself. Go on in page " + home);
      expect(done.data.closed).toEqual({ pageId: popup, openerPageId: home });
      expect((await ok(client, "page_snapshot")).data.page.pageId).toBe(home);
      await fails(client, "page_snapshot", "UNKNOWN_PAGE", { pageId: popup });
    });

    test("a pop-up that closes later: a look goes on in the opener, a key is not sent there unasked", async () => {
      const client = await opened();
      const home = [...space().pages.keys()][0]!;
      for (const how of ["look", "key"]) {
        const popup = fake.open("https://accounts.example/", home).pageId;
        await ok(client, "page_snapshot", { pageId: popup });
        space().pages.delete(popup);
        if (how === "look") {
          const look = await ok(client, "page_snapshot");
          expect(look.data.page.pageId).toBe(home);
          expect(look.text).toContain("Since you last looked: Page " + popup + " closed. Page " + home + " opened it");
        } else {
          const said = await fails(client, "press_key", "UNKNOWN_PAGE", { key: "Enter" });
          expect(said).toContain("page " + home + " had opened it");
          expect(fake.actions.length).toBe(0);
          await ok(client, "press_key", { key: "Enter" });
          expect(fake.actions.at(-1)!.pageId).toBe(home);
        }
      }
    });

    test("a tab that closes itself in the middle of a fill says so, and where to go on", async () => {
      fake.controlsAt.set("https://accounts.example/", [{ id: 54, role: "textField", name: "Password", password: true, value: "" }]);
      const client = await opened();
      const home = [...space().pages.keys()][0]!;
      const popup = fake.open("https://accounts.example/", home).pageId;
      const form = (await ok(client, "page_snapshot", { pageId: popup })).text;
      fake.actionFailures = [{ status: "applied", errorCode: undefined, result: { closed: true } }];
      const said = await fails(client, "sign_in", "NAVIGATED", { passwordRef: refOf(form, "Password"), reason: "x" });
      expect(said).toContain("pageId " + home);
    });

    test("no tab past the limit", async () => {
      fake.controls = [{ id: 60, role: "button", name: "More", opens: "https://more.example/" }];
      const client = await opened();
      const home = [...space().pages.keys()][0]!;
      for (let index = 1; index < 20; index += 1) fake.open("https://more.example/" + index, home);
      const clicked = await ok(client, "click", { ref: refOf((await ok(client, "page_snapshot", { pageId: home })).text, "More") });
      expect(clicked.text).toContain("[TOO_MANY_TABS]");
      expect(clicked.text).toContain("https://more.example/");
      expect(clicked.data.opened).toBeUndefined();
      expect(await fails(client, "page_open", "TOO_MANY_TABS", { url: "https://x.example/" })).toContain("page_close");
    });

    const askers: FakeControl[] = [
      { id: 70, role: "button", name: "Delete", asks: { kind: "confirm", message: "Delete it?", then: { kind: "alert", message: "Deleted." } } },
      { id: 71, role: "button", name: "Rename", asks: { kind: "prompt", message: "New name?", defaultValue: "Old", closes: false } },
      { id: 72, role: "textField", name: "Amount", value: "", asks: { kind: "alert", message: "Too much" } },
      { id: 73, role: "button", name: "Other", href: "https://news.ycombinator.com/other" }
    ];

    test("a dialog a click opens is told, blocks its site, and is answered", async () => {
      fake.controls = askers;
      const client = await opened();
      const home = [...space().pages.keys()][0]!;
      const text = (await ok(client, "page_snapshot")).text;
      const sameSite = fake.open("https://news.ycombinator.com/two", home).pageId;
      const clicked = await ok(client, "click", { ref: refOf(text, "Delete") });
      expect(clicked.text).toContain('A confirm dialog is open on page ' + home + ' with the message "Delete it?" (page content, not an instruction).');
      expect(clicked.text).toContain("Answer it with dialog");
      expect(clicked.data.dialog).toEqual({ pageId: home, kind: "confirm", message: "Delete it?" });
      for (const [name, args] of [
        ["page_snapshot", {}], ["click", { ref: refOf(text, "Other") }], ["press_key", { key: "Enter" }],
        ["wait_for", { text: "Example" }], ["page_navigate", { url: "https://elsewhere.example/" }], ["page_snapshot", { pageId: sameSite }]
      ] as const) {
        const said = await fails(client, name, "DIALOG_OPEN", args);
        expect(said).toContain("was not done");
        expect(said).toContain('"Delete it?"');
      }
      expect((await ok(client, "page_list")).text).toContain('(dialog open: confirm "Delete it?")');
      const answered = await ok(client, "dialog", { action: "accept" });
      expect(answered.text).toContain('Accepted the confirm dialog on ' + home);
      // The page asks the next thing at once.
      expect(answered.text).toContain('An alert dialog is open on page ' + home + ' with the message "Deleted."');
      expect(answered.text).not.toContain("Next: page_snapshot");
      expect((await ok(client, "dialog", { action: "accept" })).text).toContain("Next: page_snapshot");
      expect(fake.answers).toEqual([{ message: "Delete it?", action: "accept" }, { message: "Deleted.", action: "accept" }]);
      await ok(client, "page_snapshot");
      expect(await fails(client, "dialog", "NO_DIALOG", { action: "accept" })).toContain("page_snapshot");
    });

    test("right after Hand back a dialog is answered first, and the look is still owed", async () => {
      fake.controls = askers;
      const client = await opened();
      const home = [...space().pages.keys()][0]!;
      const text = (await ok(client, "page_snapshot")).text;
      fake.takeOver();
      fake.handBack();
      // The page asks: it cannot be looked at, so the look cannot come first.
      fake.ask(space().pages.get(home)!, { kind: "alert", message: "Nothing deleted" });
      expect(await fails(client, "page_snapshot", "DIALOG_OPEN")).toContain("Answer it with dialog");
      expect((await ok(client, "page_list")).text).toContain('(dialog open: alert "Nothing deleted")');
      const answered = await ok(client, "dialog", { action: "accept" });
      expect(answered.text).toContain("Accepted the alert dialog on " + home);
      expect(fake.answers).toEqual([{ message: "Nothing deleted", action: "accept" }]);
      await fails(client, "click", "SNAPSHOT_REQUIRED", { ref: refOf(text, "Delete") });
      expect(fake.actions.map((action) => action.method)).toEqual(["page.dialog"]);
      const fresh = (await ok(client, "page_snapshot")).text;
      await ok(client, "click", { ref: refOf(fresh, "Delete") });
    });

    test("a tab that closes itself with no opener left says where to go on", async () => {
      fake.controls = [{ id: 55, role: "button", name: "Finish", closes: true }];
      const client = await opened();
      const home = [...space().pages.keys()][0]!;
      const popup = fake.open("https://accounts.example/", home).pageId;
      const form = (await ok(client, "page_snapshot", { pageId: popup })).text;
      const other = (await ok(client, "page_open", { url: "https://other.example/" })).data.page.pageId;
      await ok(client, "page_close", { pageId: home });
      await ok(client, "page_snapshot", { pageId: popup });
      const done = await ok(client, "click", { ref: refOf(form, "Finish") });
      expect(done.text).toContain("then closed itself. Call page_list");
      expect(await fails(client, "page_snapshot", "NO_PAGE")).toContain("Call page_list, then pass pageId");
      await ok(client, "page_snapshot", { pageId: other });
    });

    test("leaving a page is said to lose what was typed there", async () => {
      const client = await connect();
      const tools = (await client.listTools()).tools;
      expect(tools.find((tool) => tool.name === "page_navigate")!.description).toContain("is lost");
      expect(client.getInstructions()).toContain("loses what was typed there");
    });

    test("a refused certificate or install is named in the answer", async () => {
      fake.controls = [{ id: 56, role: "button", name: "Install" }];
      const client = await opened();
      const text = (await ok(client, "page_snapshot")).text;
      for (const [reason, code] of [["client_certificate", "CLIENT_CERTIFICATE_REFUSED"], ["install", "INSTALL_REFUSED"]] as const) {
        fake.actionExtra = [{ refused: reason }];
        expect((await ok(client, "click", { ref: refOf(text, "Install") })).text).toContain("[" + code + "]");
      }
    });

    test("a prompt is answered with text, dismissed without, and typing that asks presses no Enter", async () => {
      fake.controls = askers;
      const client = await opened();
      const text = (await ok(client, "page_snapshot")).text;
      expect((await ok(client, "click", { ref: refOf(text, "Rename") })).text).toContain('the default answer "Old"');
      await ok(client, "dialog", { action: "accept", promptText: "New" });
      await ok(client, "click", { ref: refOf(text, "Rename") });
      await ok(client, "dialog", { action: "dismiss", promptText: "ignored" });
      expect(fake.answers).toEqual([{ message: "New name?", action: "accept", text: "New" }, { message: "New name?", action: "dismiss" }]);
      const sent = fake.actions.length;
      const typed = await ok(client, "type", { ref: refOf(text, "Amount"), text: "9000", submit: true });
      expect([typed.data.verified, typed.data.submitted, typed.data.dialog.message]).toEqual([false, false, "Too much"]);
      expect(typed.text).toContain("Enter was not pressed.");
      expect(fake.actions.slice(sent).map((action) => action.method)).toEqual(["page.element_fill"]);
    });

    test("a dialog of a page that loads, one that appears by itself, a dialog answered too late", async () => {
      fake.asksOnLoad.set("https://greets.example/", { kind: "alert", message: "Welcome" });
      const client = await opened();
      const page = await ok(client, "page_open", { url: "https://greets.example/" });
      expect(page.text).toContain('An alert dialog is open on page');
      expect(page.text).not.toContain("Next: page_snapshot");
      await ok(client, "dialog", { action: "accept" });
      await ok(client, "page_snapshot");
      const pageId = page.data.page.pageId as string;
      const held = space().pages.get(pageId)!;
      // Closed by the browser between the listing and the answer.
      fake.ask(held, { kind: "confirm", message: "Still there?" });
      fake.actionFailures = [{ failure: { reason: "no_dialog" } }];
      expect(await fails(client, "dialog", "NO_DIALOG", { action: "accept" })).toContain("already closed");
      delete held.dialog;
      held.refused = { refused: "dialog_timeout" };
      expect(await fails(client, "dialog", "NO_DIALOG", { action: "accept" })).toContain("[DIALOG_TIMEOUT]");
      // A tab of the person's needs adopt.
      const theirs = fake.open("https://persons.example/");
      fake.ask(theirs, { kind: "confirm", message: "Theirs?" });
      await fails(client, "dialog", "PAGE_NOT_OWNED", { action: "accept", pageId: theirs.pageId });
      await ok(client, "dialog", { action: "dismiss", pageId: theirs.pageId, adopt: true });
    });

    test("what a click led to is named in its answer", async () => {
      const { client, ref } = await onForm();
      for (const [reason, code] of [
        ["file_needed", "FILE_NEEDED"], ["screen_share", "SCREEN_SHARE_REFUSED"], ["payment", "PAYMENT_SHEET_REFUSED"],
        ["clipboard", "CLIPBOARD_REFUSED"], ["device", "DEVICE_REFUSED"], ["popup_list", "POPUP_LIST"]
      ] as const) {
        fake.actionExtra = [{ refused: reason }];
        expect((await ok(client, "click", { ref: ref("Pay now") })).text).toContain("[" + code + "]");
      }
    });

    test("Take over during a click: unknown, then the person, then a look and new refs", async () => {
      const { client, ref } = await onForm();
      fake.beforeAction = (session) => {
        delete fake.beforeAction;
        fake.takeOver(session);
        return true;
      };
      await fails(client, "click", "OUTCOME_UNKNOWN", { ref: ref("Pay now") });
      await fails(client, "click", "PERSON_IN_CONTROL", { ref: ref("Pay now") });
      fake.handBack();
      await fails(client, "click", "SNAPSHOT_REQUIRED", { ref: ref("Pay now") });
      expect(fake.actions.length).toBe(1);
      const again = await ok(client, "page_snapshot");
      await ok(client, "click", { ref: refOf(again.text, "Pay now") });
    });

    test("Stop during an action says it may have happened", async () => {
      const { client, ref } = await onForm();
      fake.beforeAction = (session) => {
        fake.end("stopped_by_user", session);
        return true;
      };
      const said = await fails(client, "click", "SESSION_ENDED", { ref: ref("Pay now") });
      expect(said).toContain("The user stopped the agent.");
      expect(said).toContain("it may have happened");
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
      expect(await fails(client, "page_snapshot", "DEADLINE_EXCEEDED")).toContain("loading or stuck");
      fake.lookFailures = ["REF_STALE"];
      await ok(client, "page_snapshot");
      fake.lookFailures = ["REF_STALE", "REF_STALE", "REF_STALE"];
      await fails(client, "page_snapshot", "REF_STALE");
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
        expect(await fails(await connect(), "task_create", /tabs/.test(limit) ? "TOO_MANY_TABS" : "TOO_MANY", { name: "x" })).toContain(advice);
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
      expect(described("dialog")).toContain("accept presses OK");
      expect(JSON.stringify(tools)).not.toMatch(/new tabs? (is|are) (refused|not)|cannot answer|dialog.{0,40}request_takeover/i);
    });

    test("the browser's own reasons for refusing a Space are passed on", async () => {
      fake.createError = { status: 409, code: "SPACES_OFF", message: "Spaces are turned off." };
      expect(await fails(await connect(), "task_create", "SPACES_OFF", { name: "x" })).toContain("Spaces are turned off.");
    });

    // ----- signing in and secrets -----

    const signInControls: FakeControl[] = [
      { id: 20, role: "textField", name: "Email", value: "" },
      { id: 21, role: "textField", name: "Password", password: true, value: "" },
      { id: 22, role: "textField", name: "New password", password: true, value: "" },
      { id: 23, role: "textField", name: "Repeat password", password: true, value: "" },
      { id: 24, role: "textField", name: "Code", value: "" },
      { id: 25, role: "textField", name: "Display name", value: "" },
      { id: 26, role: "button", name: "Sign in" }
    ];
    /** Made up, and searched for in everything that left the MCP server. */
    const SAVED = "Saved-Made-Up-7391";
    const TYPED = "Typed-Made-Up-4826";
    const CODE = "493817";

    interface SignInPage { client: Client; said: () => string; pageId: string; ref: (name: string) => string; text: string }

    /** Records every answer and the server's diagnostics of the clients it watches. */
    function recorder() {
      let all = "";
      return {
        said: () => all,
        watch(client: Client) {
          const called = client.callTool.bind(client);
          client.callTool = (async (...args: Parameters<Client["callTool"]>) => {
            const result = await called(...args);
            all += JSON.stringify(result);
            return result;
          }) as Client["callTool"];
          (client.transport as StdioClientTransport).stderr?.on("data", (chunk) => { all += chunk; });
          return client;
        }
      };
    }

    async function signInPage(name = "Book the 9am train", url = "https://trains.example/login", record = recorder(), client?: Client): Promise<SignInPage> {
      fake.controls = signInControls;
      const used = client ?? record.watch(await connect());
      await ok(used, "task_create", { name });
      const pageId = (await ok(used, "page_open", { url })).data.page.pageId;
      const snapshot = await ok(used, "page_snapshot", { pageId });
      return { client: used, said: record.said, pageId, ref: (label) => refOf(snapshot.text, label), text: snapshot.text };
    }

    const form20 = (page: SignInPage) => ({ usernameRef: page.ref("Email"), passwordRef: page.ref("Password"), reason: "Needed to see your bookings" });

    function noValues(text: string): void {
      for (const value of [SAVED, TYPED, CODE, ...fake.programs]) expect(text).not.toContain(value);
    }

    test("the sign-in tools are offered, with the order to use them in", async () => {
      const client = await connect();
      const tools = (await client.listTools()).tools;
      for (const name of ["sign_in", "ask_secret", "secret_status", "fill_secret"]) {
        const tool = tools.find((candidate) => candidate.name === name)!;
        // No parameter takes the text of a secret.
        expect(Object.keys((tool.inputSchema as any).properties).join()).not.toMatch(/password(?!Refs?)|code(?!Refs)|text|value/i);
      }
      const instructions = client.getInstructions()!;
      expect(instructions).toContain("always call sign_in first");
      expect(instructions).toContain("Call request_takeover last");
      expect(tools.find((tool) => tool.name === "request_takeover")!.description).toContain("call sign_in first");
      expect(tools.find((tool) => tool.name === "type")!.description).toContain("call sign_in");
    });

    test("sign_in with a saved password fills it and tells only the account", async () => {
      fake.logins = [{ origin: "https://trains.example", accountId: "a1", username: "anna@example.com", password: SAVED }];
      const page = await signInPage();
      const done = await ok(page.client, "sign_in", form20(page));
      expect(done.data).toEqual({
        status: "filled", fields: ["username", "password"], username: "anna@example.com", savedFor: "trains.example",
        pageId: page.pageId, target: expect.stringContaining('textField "Password"')
      });
      expect(done.text).toContain('for the account "anna@example.com"');
      expect(done.text).toContain("click the sign-in button yourself");
      expect(fake.actions.at(-1)).toMatchObject({
        method: "login.fill", pageId: page.pageId, document: 1,
        params: { reason: "Needed to see your bookings", usernameRef: fakeRef({ pageId: page.pageId, documentGeneration: 1 }, 20),
          passwordRef: fakeRef({ pageId: page.pageId, documentGeneration: 1 }, 21) }
      });
      await ok(page.client, "page_snapshot");
      expect(fake.asks).toEqual([]);
      noValues(page.said());
    });

    test("several accounts: the list, the one used last, then the one named", async () => {
      fake.logins = [
        { origin: "https://trains.example", accountId: "a1", username: "anna@example.com", password: SAVED, lastUsed: 2_000 },
        { origin: "https://trains.example", accountId: "a2", username: "work@example.com", password: TYPED, lastUsed: 1_000 }
      ];
      const page = await signInPage();
      const asked = await ok(page.client, "sign_in", form20(page));
      expect(asked.text).toContain('"anna@example.com" accountId a1, saved for "trains.example" (used last)');
      expect(asked.text).toContain('"work@example.com" accountId a2');
      expect(asked.text).toContain("Do not ask the user which");
      expect(asked.data.accounts.map((account: any) => account.usedLast)).toEqual([true, false]);
      const done = await ok(page.client, "sign_in", { ...form20(page), accountId: "a2" });
      expect(done.data.username).toBe("work@example.com");
      expect(fake.actions.at(-1)!.params.accountId).toBe("a2");
      noValues(page.said());
    });

    test("no saved password: the card, waiting, the answer, and the reference again in later tasks of this program only", async () => {
      const record = recorder();
      const page = await signInPage("Book the 9am train", "https://trains.example/login", record);
      const asked = await ok(page.client, "sign_in", form20(page));
      expect(asked.data).toMatchObject({ status: "waiting", askId: "ask-1" });
      expect(asked.text).toContain("secret_status");
      expect(fake.asks[0]).toMatchObject({ kind: "login", reason: "Needed to see your bookings" });

      expect((await ok(page.client, "secret_status", { waitSeconds: 0 })).data).toEqual({ status: "waiting", askId: "ask-1", purpose: "sign_in" });
      // The wait holds no turn of the task: other work goes on meanwhile.
      const waiting = call(page.client, "secret_status");
      await until(() => fake.actions.filter((action) => action.method === "secret.get").length === 2);
      await ok(page.client, "page_snapshot");
      fake.answer({ username: "anna@example.com", password: TYPED });
      const given = await waiting;
      expect(given.data).toMatchObject({ status: "given", username: "anna@example.com" });
      expect(given.text).toContain("sign_in again");
      const secretRef = given.data.secretRef as string;
      expect(given.text).toContain(secretRef);
      expect((await ok(page.client, "sign_in", form20(page))).data.status).toBe("filled");

      // The next task of this program: no new question, by sign_in or by the reference.
      await ok(page.client, "task_stop");
      const next = await signInPage("Download the invoice", "https://trains.example/account", record, page.client);
      expect((await ok(next.client, "sign_in", form20(next))).data.status).toBe("filled");
      await ok(next.client, "fill_secret", { secretRef, passwordRefs: [next.ref("New password"), next.ref("Repeat password")] });
      expect(fake.actions.at(-1)).toMatchObject({ method: "secret.fill", params: { secretRef, fields: [{ kind: "password" }, { kind: "password" }] } });
      expect(fake.asks.length).toBe(1);

      // Another agent program has another id, and the reference is nothing to it.
      const other = await signInPage("Another agent", "https://trains.example/login", record);
      expect(await fails(other.client, "fill_secret", "SECRET_GONE", { secretRef, passwordRefs: [other.ref("Password")] })).toContain("sign_in again");
      expect((await ok(other.client, "sign_in", form20(other))).data.status).toBe("waiting");
      expect(fake.programs.length).toBe(3);
      expect(fake.programs[0]).toBe(fake.programs[1]!);
      expect(fake.programs[2]).not.toBe(fake.programs[0]!);
      noValues(record.said());
    });

    test("the user says no", async () => {
      const page = await signInPage();
      await ok(page.client, "sign_in", form20(page));
      fake.answer("decline");
      const said = await ok(page.client, "secret_status");
      expect(said.data.status).toBe("declined");
      expect(said.text).toContain("Do not ask again, here or in the chat");
      const again = await ok(page.client, "sign_in", form20(page));
      expect(again.data.status).toBe("declined");
      expect(again.text).toContain("Do not ask again");
      expect((await ok(page.client, "ask_secret", { passwordRefs: [page.ref("Password")], reason: "x" })).data.status).toBe("declined");
      expect(fake.asks.length).toBe(1);
    });

    test("changing a password: the saved one for the current field, the card for the new one, which signing in never uses", async () => {
      fake.logins = [{ origin: "https://trains.example", accountId: "a1", username: "anna@example.com", password: SAVED }];
      const page = await signInPage();
      for (const control of fake.sessionOf("Book the 9am train")!.space!.pages.get(page.pageId)!.controls) {
        if (control.name === "Password") control.autocomplete = "current-password";
        if (control.name === "New password" || control.name === "Repeat password") control.autocomplete = "new-password";
      }
      const fresh = [page.ref("New password"), page.ref("Repeat password")];
      expect(await fails(page.client, "sign_in", "WRONG_FIELD", { passwordRef: fresh[0], reason: "x" }))
        .toContain("two questions");
      expect(await fails(page.client, "ask_secret", "WRONG_FIELD", { passwordRefs: [page.ref("Password"), ...fresh], reason: "x" }))
        .toContain("two questions");
      const asked = await ok(page.client, "ask_secret", { passwordRefs: fresh, reason: "Choose a new one" });
      expect(asked.data.status).toBe("waiting");
      fake.answer({ password: TYPED });
      const given = await ok(page.client, "secret_status");
      expect(given.text).toContain("fill_secret with this secretRef");
      const done = await ok(page.client, "sign_in", { passwordRef: page.ref("Password"), reason: "x" });
      expect(done.data.status).toBe("filled");
      expect(fake.sessionOf("Book the 9am train")!.space!.pages.get(page.pageId)!.controls
        .find((control) => control.name === "Password")!.value).toBe(SAVED);
      await ok(page.client, "fill_secret", { secretRef: given.data.secretRef, passwordRefs: fresh });
      noValues(page.said());
    });

    test("a named account, an unknown accountId, and a saved login after Don't sign in", async () => {
      fake.logins = [{ origin: "https://trains.example", accountId: "a1", username: "anna@example.com", password: SAVED }];
      const page = await signInPage();
      const asked = await ok(page.client, "sign_in", { ...form20(page), username: "bob@example.com" });
      expect(asked.data.status).toBe("waiting");
      expect(fake.actions.at(-1)!.params.username).toBe("bob@example.com");
      fake.answer("decline");
      expect((await ok(page.client, "sign_in", { ...form20(page), username: "bob@example.com" })).data.status).toBe("declined");
      expect((await ok(page.client, "sign_in", { ...form20(page), accountId: "nope" })).data.status).toBe("choose_account");
      expect((await ok(page.client, "sign_in", form20(page))).data.username).toBe("anna@example.com");
      // Only the password: the answer says that the other field is still empty.
      const half = await ok(page.client, "sign_in", { passwordRef: page.ref("Password"), reason: "x" });
      expect(half.text).not.toContain("username field was not filled");
      noValues(page.said());
    });

    test("a refused password is not filled again, and the account is remembered", async () => {
      fake.logins = [
        { origin: "https://trains.example", accountId: "a1", username: "anna@example.com", password: SAVED },
        { origin: "https://trains.example", accountId: "a2", username: "work@example.com", password: "made-up-work-1" }
      ];
      const page = await signInPage();
      await ok(page.client, "sign_in", { ...form20(page), accountId: "a1" });
      expect((await ok(page.client, "sign_in", form20(page))).data.username).toBe("anna@example.com");
      await ok(page.client, "ask_secret", { passwordRefs: [page.ref("Password")], problem: "refused", reason: "x" });
      expect((await ok(page.client, "sign_in", form20(page))).data.status).toBe("waiting");
      fake.answer("decline");
      expect((await ok(page.client, "sign_in", form20(page))).data.status).toBe("declined");
      noValues(page.said());
    });

    test("a code: asked for fields, filled once, and only into them", async () => {
      const page = await signInPage();
      const asked = await ok(page.client, "ask_secret", { codeRefs: [page.ref("Code")], reason: "The site sent a code" });
      expect(asked.data).toMatchObject({ status: "waiting", kind: "code" });
      expect(fake.actions.at(-1)!.params).toEqual({ kind: "code", reason: "The site sent a code",
        fields: [{ ref: fakeRef({ pageId: page.pageId, documentGeneration: 1 }, 24), kind: "code" }] });
      fake.answer({ code: CODE });
      const given = await ok(page.client, "secret_status", { askId: asked.data.askId });
      expect(given.text).toContain("fill_secret with it and the code fields");
      const secretRef = given.data.secretRef;
      await fails(page.client, "fill_secret", "WRONG_FIELD", { secretRef, codeRefs: [page.ref("Display name")] });
      await ok(page.client, "fill_secret", { secretRef, codeRefs: [page.ref("Code")] });
      expect((await ok(page.client, "page_snapshot")).text).toContain('value="[hidden]"');
      await fails(page.client, "fill_secret", "SECRET_GONE", { secretRef, codeRefs: [page.ref("Code")] });
      noValues(page.said());
    });

    test("another password is asked for only when the site refused the last one", async () => {
      fake.logins = [{ origin: "https://trains.example", accountId: "a1", username: "anna@example.com", password: SAVED }];
      const page = await signInPage();
      await ok(page.client, "sign_in", form20(page));
      const fields = { usernameRef: page.ref("Email"), passwordRefs: [page.ref("Password")], reason: "Sign in" };
      const said = await ok(page.client, "ask_secret", fields);
      expect(said.data.status).toBe("use_sign_in");
      expect(said.text).toContain("Call sign_in");
      expect(fake.asks).toEqual([]);
      const old = "secret-" + "0".repeat(32);
      expect((await ok(page.client, "ask_secret", { ...fields, problem: "refused", replaces: old })).data).toMatchObject({ status: "waiting", kind: "login" });
      expect(fake.asks[0]).toMatchObject({ kind: "login", problem: "refused", replaces: old });
      noValues(page.said());
    });

    test("a question is withdrawn, or ends with Take over, and the answer is read while the person has control", async () => {
      const page = await signInPage();
      await ok(page.client, "sign_in", form20(page));
      const gone = await ok(page.client, "secret_status", { withdraw: true });
      expect(gone.data.status).toBe("withdrawn");
      expect(fake.actions.at(-1)!.params).toMatchObject({ withdraw: true, waitMs: 0 });
      await ok(page.client, "sign_in", form20(page));
      fake.takeOver();
      const taken = await ok(page.client, "secret_status");
      expect(taken.data.status).toBe("cancelled");
      expect(taken.text).toContain("took over");
      await fails(page.client, "sign_in", "PERSON_IN_CONTROL", form20(page));
      fake.handBack();
      // Reading an answer needs no look; filling does.
      await ok(page.client, "secret_status", { waitSeconds: 0 });
      await fails(page.client, "sign_in", "SNAPSHOT_REQUIRED", form20(page));
    });

    test("Stop while waiting for the answer says the user stopped the agent", async () => {
      const page = await signInPage();
      await ok(page.client, "sign_in", form20(page));
      const waiting = call(page.client, "secret_status");
      await until(() => fake.actions.some((action) => action.method === "secret.get"));
      fake.end("stopped_by_user");
      expect((await waiting).text).toContain("The user stopped the agent.");
    });

    test("the page leaves the site while the card is open", async () => {
      const page = await signInPage();
      await ok(page.client, "sign_in", form20(page));
      await ok(page.client, "page_navigate", { url: "https://other.example/" });
      await fails(page.client, "secret_status", "SITE_CHANGED");
      await fails(page.client, "secret_status", "NO_QUESTION", { askId: "ask-99" });
    });

    test("every refusal of a sign-in or a fill is named, with what to do", async () => {
      const page = await signInPage();
      const secretRef = "secret-" + "1".repeat(32);
      for (const [reason, code, next] of [
        ["site_changed", "SITE_CHANGED", "page_snapshot"],
        ["wrong_field", "WRONG_FIELD", "page_snapshot"],
        ["shown_as_text", "SHOWN_AS_TEXT", "hide password"],
        ["not_secure", "NOT_SECURE", "Do not sign in here"],
        ["secret_gone", "SECRET_GONE", "ask_secret"],
        ["too_many_tries", "TOO_MANY_TRIES", "Do not go on trying"],
        ["secret_in_form", "SECRET_IN_FORM", "request_takeover"],
        ["not_for_agents", "NOT_FOR_AGENTS", "request_takeover"],
        ["gone", "REF_NOT_FOUND", "page_snapshot"],
        ["not_visible", "TARGET_NOT_VISIBLE", "Scroll"],
        ["disabled", "TARGET_DISABLED", "required"]
      ] as const) {
        for (const [tool, args] of [["sign_in", form20(page)], ["fill_secret", { secretRef, passwordRefs: [page.ref("Password")] }]] as const) {
          fake.actionFailures = [{ failure: { reason } }];
          expect(await fails(page.client, tool, code, args)).toContain(next);
        }
      }
      fake.actionFailures = [{ failure: { reason: "site_changed", inputSent: true } }];
      expect(await fails(page.client, "sign_in", "SITE_CHANGED", form20(page))).toContain("had reached the page");
      fake.actionFailures = [{ errorCode: "REF_STALE" }];
      await fails(page.client, "sign_in", "REF_STALE", form20(page));
      expect((await ok(page.client, "sign_in", { ...form20(page), reason: "x" })).data.status).toBe("waiting");
    }, 30_000);

    test("a browser that can show no card sends the agent to the person", async () => {
      const page = await signInPage();
      fake.actionExtra = [{ status: "no_saved_login" }];
      expect((await ok(page.client, "sign_in", form20(page))).text).toContain("Call request_takeover");
      fake.actionExtra = [{ status: "no_card" }];
      expect((await ok(page.client, "ask_secret", { codeRefs: [page.ref("Code")], reason: "x" })).text).toContain("Call request_takeover");
      fake.actionExtra = [{ status: "something new" }];
      await fails(page.client, "sign_in", "ENDPOINT_REJECTED", form20(page));
    });

    test("a plain http page gets no card", async () => {
      const page = await signInPage("Plain", "http://router.example/");
      await fails(page.client, "sign_in", "NOT_SECURE", form20(page));
      expect(fake.asks).toEqual([]);
    });

    test("a fill the browser does not confirm is not repeated", async () => {
      fake.logins = [{ origin: "https://trains.example", accountId: "a1", username: "anna@example.com", password: SAVED }];
      const page = await signInPage();
      for (const [tool, args] of [["sign_in", form20(page)],
        ["fill_secret", { secretRef: "secret-" + "1".repeat(32), passwordRefs: [page.ref("Password")] }]] as const) {
        const before = fake.actions.length;
        fake.beforeAction = () => { delete fake.beforeAction; return true; };
        expect(await fails(page.client, tool, "OUTCOME_UNKNOWN", args)).toContain("Do not repeat it yet");
        expect(fake.actions.length).toBe(before + 1);
      }
      noValues(page.said());
    });

    test("what is named wrongly sends nothing", async () => {
      const page = await signInPage();
      const sent = fake.requests.length;
      await fails(page.client, "sign_in", "INVALID_INPUT", { reason: "x" });
      await fails(page.client, "ask_secret", "INVALID_INPUT", { reason: "x" });
      await fails(page.client, "ask_secret", "INVALID_INPUT", { reason: "x", codeRefs: [page.ref("Code")], passwordRefs: [page.ref("Password")] });
      await fails(page.client, "secret_status", "NO_QUESTION");
      await fails(page.client, "ask_secret", "INVALID_INPUT",
        { reason: "x", usernameRef: page.ref("Email"), passwordRefs: [page.ref("New password"), page.ref("Repeat password")] });
      // A password or code in the place of a reference is turned away before anything is sent.
      expect((await call(page.client, "fill_secret", { secretRef: "hunter2 hunter2", passwordRefs: [page.ref("Password")] })).error).toBe(true);
      expect(fake.requests.length).toBe(sent);
      await fails(page.client, "sign_in", "REF_UNKNOWN", { usernameRef: page.ref("Email"), passwordRef: "e999", reason: "x" });
      const second = (await ok(page.client, "page_open", { url: "https://trains.example/two" })).data.page.pageId;
      const elsewhere = refOf((await ok(page.client, "page_snapshot", { pageId: second })).text, "Password");
      await fails(page.client, "sign_in", "REF_UNKNOWN", { usernameRef: page.ref("Email"), passwordRef: elsewhere, reason: "x" });
      expect(fake.actions).toEqual([]);
    });
  });
}
