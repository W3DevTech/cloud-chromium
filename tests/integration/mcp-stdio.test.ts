// The MCP server as a child process: an MCP client talks to `entry.ts mcp` over stdio and drives a
// task on a loopback control plane. The form tests need a real CloudChromium and skip without
// CLOUD_CHROME_TEST_CHROME_BINARY (`bun run test:mcp` sets it from the local build).
import { afterAll, beforeAll, describe, expect, test } from "bun:test";
import {
  browserBinary, cliEntry, connectMcp, startMcpHarness, type McpConnection, type McpHarness
} from "../fixtures/mcp-harness";
import { startMcpTestSite, type McpTestSite } from "../fixtures/mcp-site";

const textOf = (result: { content: unknown }) => (result.content as Array<{ text?: string }>).map((part) => part.text ?? "").join("\n");

async function runCli(env: Record<string, string>, args: string[] = []) {
  const child = Bun.spawn([process.execPath, cliEntry, "mcp", ...args], {
    stdin: "ignore", stdout: "pipe", stderr: "pipe", env: { PATH: process.env.PATH ?? "", ...env }
  });
  const timer = setTimeout(() => child.kill(), 10_000);
  try {
    const [code, stdout, stderr] = await Promise.all([child.exited, new Response(child.stdout).text(), new Response(child.stderr).text()]);
    return { code, stdout, stderr };
  } finally {
    clearTimeout(timer);
  }
}

describe("setup errors", () => {
  test("a missing endpoint or credential ends the process with a clear message and exit code 2", async () => {
    const noUrl = await runCli({});
    expect(noUrl.code).toBe(2);
    expect(noUrl.stderr).toContain("CLOUD_CHROME_COMMAND_URL must be an absolute HTTP(S) command URL");
    expect(noUrl.stdout).toBe("");

    const noToken = await runCli({ CLOUD_CHROME_COMMAND_URL: "http://127.0.0.1:9/commands" });
    expect(noToken.code).toBe(2);
    expect(noToken.stderr).toContain("CLOUD_CHROME_AUTH_TOKEN is required");

    const remoteHttp = await runCli({ CLOUD_CHROME_COMMAND_URL: "http://example.com/commands", CLOUD_CHROME_AUTH_TOKEN: "x" });
    expect(remoteHttp.code).toBe(2);
    expect(remoteHttp.stderr).toContain("HTTPS or HTTP on a loopback IP");

    const partialSpace = await runCli({ CLOUD_CHROME_COMMAND_URL: "http://127.0.0.1:9/commands", CLOUD_CHROME_AUTH_TOKEN: "x", CLOUD_CHROME_SPACE_ID: "s" });
    expect(partialSpace.code).toBe(2);
    expect(partialSpace.stderr).toContain("epoch");
  });
});

describe("without a browser", () => {
  let harness: McpHarness;
  let mcp: McpConnection | undefined;

  beforeAll(async () => { harness = await startMcpHarness(); });
  afterAll(async () => { await mcp?.close(); await harness.stop(); });

  test("tools are listed, a task can be created, listed and stopped, and the child never writes logs to stdout", async () => {
    mcp = await connectMcp(harness);
    const tools = (await mcp.client.listTools()).tools.map((tool) => tool.name);
    expect(tools).toEqual(expect.arrayContaining(["task_create", "page_snapshot", "click", "request_takeover"]));

    const created = await mcp.call("task_create");
    expect(created.isError).toBeFalsy();
    const taskId = created.data.taskId as string;
    expect((await mcp.call("task_list")).data.tasks).toMatchObject([{ taskId, state: "active", thisSession: true }]);
    const pages = await mcp.call("page_list");
    expect(pages.data.pages.length).toBeGreaterThan(0);

    const stopped = await mcp.call("task_stop", { outcome: "finish" });
    expect(stopped.data.state).toBe("finished");
    const after = await mcp.call("page_list");
    expect(after.isError).toBe(true);
    expect(after.data.error.code).toBe("TASK_ENDED");
    expect(mcp.stderr()).toContain("ready");
  }, 30_000);

  test("a takeover pauses the agent at the control plane and only the person's confirmation resumes it", async () => {
    const connection = await connectMcp(harness, { elicitation: "decline" });
    try {
      await connection.call("task_create");
      const taken = await connection.call("request_takeover", { reason: "Please sign in" });
      expect(taken.data).toMatchObject({ control: "human", serverPaused: true });
      // The control plane itself refuses the task's commands now, not just this process.
      const tasks = await harness.person.listTasks();
      expect((tasks.result as { tasks: Array<{ state: string }> }).tasks.some((task) => task.state === "interrupted")).toBe(true);

      const blocked = await connection.call("page_list");
      expect(blocked.isError).toBe(true);
      expect(blocked.data.error.code).toBe("TAKEOVER_ACTIVE");
      expect(blocked.text).toContain("Please sign in");
      expect((await connection.call("control_status")).data).toMatchObject({ control: "human", serverState: "interrupted" });

      const declined = await connection.call("resume_control");
      expect(declined.data.error.code).toBe("HANDBACK_REQUIRES_PERSON");
      expect((await connection.call("page_list")).data.error.code).toBe("TAKEOVER_ACTIVE");
      await connection.call("task_stop", { outcome: "cancel" });
    } finally {
      await connection.close();
    }

    const accepting = await connectMcp(harness, { elicitation: "accept" });
    try {
      await accepting.call("task_create");
      await accepting.call("request_takeover");
      expect((await accepting.call("resume_control")).data.control).toBe("agent");
      expect((await accepting.call("page_list")).isError).toBeFalsy();
      await accepting.call("task_stop", { outcome: "cancel" });
    } finally {
      await accepting.close();
    }
  }, 30_000);

  test("a client that cannot ask the person cannot hand control back, unless started with --allow-agent-resume", async () => {
    const strict = await connectMcp(harness);
    try {
      await strict.call("task_create");
      await strict.call("request_takeover");
      const refused = await strict.call("resume_control");
      expect(refused.data.error.code).toBe("HANDBACK_REQUIRES_PERSON");
      await strict.call("task_stop", { outcome: "cancel" });
    } finally {
      await strict.close();
    }
    const lenient = await connectMcp(harness, { args: ["--allow-agent-resume"] });
    try {
      await lenient.call("task_create");
      await lenient.call("request_takeover");
      expect((await lenient.call("resume_control")).data.control).toBe("agent");
      await lenient.call("task_stop", { outcome: "cancel" });
    } finally {
      await lenient.close();
    }
  }, 30_000);

  test("a control plane that never answers ends in TOOL_TIMEOUT instead of hanging, and the server stays up", async () => {
    const silent = Bun.serve({
      hostname: "127.0.0.1", port: 0,
      fetch: () => new Promise<Response>(() => undefined)
    });
    const connection = await connectMcp(harness, {
      env: {
        CLOUD_CHROME_COMMAND_URL: "http://127.0.0.1:" + silent.port + "/commands",
        CLOUD_CHROME_SPACE_ID: "s", CLOUD_CHROME_EPOCH: "1", CLOUD_CHROME_RUNTIME_GENERATION: "1",
        CLOUD_CHROME_MCP_ACTION_TIMEOUT_MS: "1200"
      }
    });
    try {
      const started = Date.now();
      const result = await connection.call("task_create");
      expect(result.isError).toBe(true);
      expect(result.data.error.code).toBe("TOOL_TIMEOUT");
      expect(Date.now() - started).toBeLessThan(6_000);
      expect((await connection.call("task_list")).data.error.code).toBe("TOOL_TIMEOUT");
      expect((await connection.client.listTools()).tools.length).toBeGreaterThan(10);
    } finally {
      await connection.close();
      await silent.stop(true);
    }
  }, 30_000);

  test("an unreachable control plane and a wrong token are tool errors with their cause", async () => {
    const down = await connectMcp(harness, {
      env: { CLOUD_CHROME_COMMAND_URL: "http://127.0.0.1:9/commands", CLOUD_CHROME_SPACE_ID: "s", CLOUD_CHROME_EPOCH: "1", CLOUD_CHROME_RUNTIME_GENERATION: "1" }
    });
    try {
      const result = await down.call("task_create");
      expect(result.data.error.code).toBe("ENDPOINT_UNREACHABLE");
    } finally {
      await down.close();
    }
    const wrong = await connectMcp(harness, { env: { CLOUD_CHROME_AUTH_TOKEN: "not-the-token" } });
    try {
      const result = await wrong.call("task_create");
      expect(result.isError).toBe(true);
      expect(result.data.error.code).toBe("ENDPOINT_REJECTED");
      expect(result.text).toContain("401");
    } finally {
      await wrong.close();
    }
  }, 30_000);
});

describe.skipIf(browserBinary === undefined)("with a real browser", () => {
  let harness: McpHarness;
  let site: McpTestSite;

  beforeAll(async () => {
    site = startMcpTestSite();
    harness = await startMcpHarness({ browser: browserBinary! });
  }, 60_000);
  afterAll(async () => { await harness.stop(); await site.stop(); });

  function refOf(snapshot: { data: Record<string, any> }, role: string, name: string): string {
    const found = (snapshot.data.elements as Array<{ ref: string; role: string; name: string }>)
      .find((element) => element.role === role && element.name === name);
    if (found === undefined) throw new Error("No " + role + " named " + name + " in " + JSON.stringify(snapshot.data.elements));
    return found.ref;
  }

  test("an agent completes a registration form on a local page through a task", async () => {
    const mcp = await connectMcp(harness, { elicitation: "accept" });
    try {
      await mcp.call("task_create");
      const opened = await mcp.call("page_open", { url: site.origin + "/form" });
      expect(opened.data.page.title).toBe("Registration");
      const snapshot = await mcp.call("page_snapshot");
      for (const label of ["First name", "Last name", "Email address", "Role", "Notes"]) expect(snapshot.text).toContain('"' + label + '"');
      expect(snapshot.text).toContain('options=[*"Choose...", "Developer=dev", "Designer=design", "Product manager=pm"]');

      const calls: Array<[string, Record<string, unknown>]> = [
        ["type", { ref: refOf(snapshot, "textbox", "First name"), text: "Ada" }],
        ["type", { ref: refOf(snapshot, "textbox", "Last name"), text: "Lovelace" }],
        ["type", { ref: refOf(snapshot, "textbox", "Email address"), text: "ada@example.test" }],
        ["select_option", { ref: refOf(snapshot, "combobox", "Role"), label: "Designer" }],
        ["click", { ref: refOf(snapshot, "radio", "Afternoon") }],
        ["type", { ref: refOf(snapshot, "textbox", "Notes"), text: "Vegetarian lunch please" }],
        ["click", { ref: refOf(snapshot, "checkbox", "I agree to the terms") }],
        ["click", { ref: refOf(snapshot, "button", "Register") }]
      ];
      for (const [tool, args] of calls) {
        const result = await mcp.call(tool, args);
        expect(result.isError, tool + " " + JSON.stringify(args) + ": " + result.text).toBeFalsy();
      }
      expect((await mcp.call("wait_for", { text: "Registered Ada Lovelace" })).isError).toBeFalsy();
      expect(site.submissions.at(-1)).toEqual({
        first: "Ada", last: "Lovelace", email: "ada@example.test", role: "design", slot: "pm",
        notes: "Vegetarian lunch please", terms: "on"
      });

      const after = await mcp.call("page_snapshot");
      expect(after.text).toContain("Registered Ada Lovelace");
      expect(after.text).toContain('value="Ada"');
      for (const entry of ["first=Ada", "last=Lovelace", "email=ada@example.test", "role=design", "slot=pm", "notes=Vegetarian lunch please", "terms=true"]) {
        expect(after.text).toContain("changed " + entry);
      }
      const shot = await mcp.client.callTool({ name: "screenshot", arguments: {} }) as { content: Array<{ type: string; data?: string; mimeType?: string }> };
      const image = shot.content.find((part) => part.type === "image")!;
      expect(image.mimeType).toBe("image/png");
      expect(Buffer.from(image.data!, "base64").subarray(0, 4).toString("hex")).toBe("89504e47");
      const stopped = await mcp.call("task_stop");
      expect(stopped.data.closedPageIds.length).toBe(1);
    } finally {
      await mcp.close();
    }
  }, 90_000);

  test("the person takes over partway through the form, finishes a step, and hands back", async () => {
    site.submissions.length = 0;
    const mcp = await connectMcp(harness, { elicitation: "accept" });
    try {
      await mcp.call("task_create");
      const opened = await mcp.call("page_open", { url: site.origin + "/form" });
      const pageId = opened.data.page.pageId as string;
      const snapshot = await mcp.call("page_snapshot");
      const first = refOf(snapshot, "textbox", "First name");
      const email = refOf(snapshot, "textbox", "Email address");
      await mcp.call("type", { ref: first, text: "Grace" });

      const taken = await mcp.call("request_takeover", { reason: "Please enter the email address yourself" });
      expect(taken.data).toMatchObject({ control: "human", serverPaused: true });
      const refused = await mcp.call("type", { ref: email, text: "agent@example.test" });
      expect(refused.data.error.code).toBe("TAKEOVER_ACTIVE");
      expect((await mcp.call("page_snapshot")).data.error.code).toBe("TAKEOVER_ACTIVE");
      expect((await mcp.call("click", { selector: "#submit" })).data.error.code).toBe("TAKEOVER_ACTIVE");

      // The person uses the browser directly: no task, the Space's own page commands.
      const pages = (await harness.person.listPages()).result as { pages: Array<{ pageId: string; documentGeneration: number }> };
      const generation = pages.pages.find((page) => page.pageId === pageId)!.documentGeneration;
      const person = harness.person.page(pageId, generation);
      expect((await person.fill("css:#email", "grace@example.test")).status).toBe("applied");
      expect((await person.click("css:#terms")).status).toBe("applied");
      // Nothing the agent tried while paused reached the page.
      expect(site.submissions.length).toBe(0);

      expect((await mcp.call("resume_control")).data.control).toBe("agent");
      // The hand-back voids old refs: the page may have changed under them.
      const stale = await mcp.call("type", { ref: first, text: "x" });
      expect(stale.data.error.code).toBe("REF_UNKNOWN");
      const again = await mcp.call("page_snapshot");
      expect(again.text).toContain('value="grace@example.test"');
      expect(again.text).toContain('value="Grace"');
      expect((await mcp.call("click", { ref: refOf(again, "button", "Register") })).isError).toBeFalsy();
      await mcp.call("wait_for", { text: "Registered Grace" });
      expect(site.submissions.at(-1)).toMatchObject({ first: "Grace", email: "grace@example.test", terms: "on" });
    } finally {
      await mcp.close();
    }
  }, 90_000);

  test("precise errors for gone, hidden, disabled, covered and ambiguous targets, and for waits that time out", async () => {
    const mcp = await connectMcp(harness);
    try {
      await mcp.call("task_create");
      await mcp.call("page_open", { url: site.origin + "/blocked" });
      const snapshot = await mcp.call("page_snapshot");
      expect(snapshot.text).toContain('button "Cannot press" [ref=');
      expect(snapshot.text).toContain("disabled");

      const disabled = await mcp.call("click", { ref: refOf(snapshot, "button", "Cannot press") });
      expect(disabled.data.error.code).toBe("TARGET_DISABLED");
      const covered = await mcp.call("click", { ref: refOf(snapshot, "button", "Covered button") });
      expect(covered.data.error.code).toBe("TARGET_OBSCURED");
      expect(covered.data.error.message).toContain("div#cover");
      const missing = await mcp.call("click", { selector: "#does-not-exist" });
      expect(missing.data.error.code).toBe("TARGET_NOT_FOUND");
      const many = await mcp.call("click", { selector: "button" });
      expect(many.data.error.code).toBe("TARGET_AMBIGUOUS");
      const invalid = await mcp.call("click", { selector: "button[" });
      expect(invalid.data.error.code).toBe("SELECTOR_INVALID");
      const notEditable = await mcp.call("type", { selector: "#covered-btn", text: "x" });
      expect(notEditable.data.error.code).toBe("TARGET_NOT_EDITABLE");
      const notSelect = await mcp.call("select_option", { selector: "#plain", label: "x" });
      expect(notSelect.data.error.code).toBe("TARGET_NOT_SELECT");

      await mcp.call("page_open", { url: site.origin + "/form" });
      const form = await mcp.call("page_snapshot");
      const noOption = await mcp.call("select_option", { ref: refOf(form, "combobox", "Role"), label: "Astronaut" });
      expect(noOption.data.error.code).toBe("OPTION_NOT_FOUND");
      expect(noOption.data.error.message).toContain("Developer");
      const timeout = await mcp.call("wait_for", { text: "this never appears", timeoutMs: 600 });
      expect(timeout.data.error.code).toBe("WAIT_TIMEOUT");
      const elementTimeout = await mcp.call("wait_for", { selector: "#never", timeoutMs: 600 });
      expect(elementTimeout.data.error.code).toBe("WAIT_TIMEOUT");
      expect((await mcp.call("wait_for", {})).data.error.code).toBe("INVALID_INPUT");
      expect((await mcp.call("press_key", { key: "Control+Alt+Delete" })).data.error.code).toBe("INVALID_INPUT");
      expect((await mcp.call("page_snapshot", { pageId: "page-99" })).data.error.code).toBe("UNKNOWN_PAGE");
      await mcp.call("task_stop", { outcome: "cancel" });
    } finally {
      await mcp.close();
    }
  }, 90_000);

  test("wait_for text, network idle and element, keys, navigation and console and network errors", async () => {
    const mcp = await connectMcp(harness);
    try {
      await mcp.call("task_create");
      await mcp.call("page_open", { url: site.origin + "/dynamic" });
      let snapshot = await mcp.call("page_snapshot");
      await mcp.call("click", { ref: refOf(snapshot, "button", "Load") });
      expect((await mcp.call("wait_for", { text: "Loaded!", timeoutMs: 5000 })).isError).toBeFalsy();
      await mcp.call("click", { ref: refOf(snapshot, "button", "Fetch") });
      const idle = await mcp.call("wait_for", { networkIdle: true, text: "Fetched", timeoutMs: 8000 });
      expect(idle.isError, idle.text).toBeFalsy();
      expect((await mcp.call("wait_for", { textGone: "waiting", selector: "#slot" })).isError).toBeFalsy();

      // Following a link changes the document: the old snapshot's refs are void.
      await mcp.call("click", { ref: refOf(snapshot, "link", "Go to the form") });
      await mcp.call("wait_for", { selector: "#reg" });
      const stale = await mcp.call("click", { ref: refOf(snapshot, "button", "Load") });
      expect(stale.data.error.code).toBe("REF_STALE");
      snapshot = await mcp.call("page_snapshot");
      expect(snapshot.text).toContain('textbox "First name"');

      await mcp.call("page_navigate", { url: site.origin + "/keys" });
      snapshot = await mcp.call("page_snapshot");
      await mcp.call("type", { ref: refOf(snapshot, "textbox", "Search"), text: "cloud", leaveField: false });
      expect((await mcp.call("press_key", { key: "Enter" })).isError).toBeFalsy();
      expect((await mcp.call("wait_for", { text: "searched cloud" })).isError).toBeFalsy();
      await mcp.call("type", { ref: refOf(snapshot, "textbox", "First stop"), text: "a", leaveField: false });
      await mcp.call("press_key", { key: "Tab" });
      await mcp.call("press_key", { key: "b" });
      const typed = await mcp.call("page_snapshot");
      expect(typed.text).toMatch(/textbox "Second stop" \[ref=e\d+\] value="b"/);

      await mcp.call("page_open", { url: site.origin + "/errors" });
      await mcp.call("page_snapshot");
      // Errors are collected from the first page_errors call on: ask once before the step to watch.
      const armed = await mcp.call("page_errors");
      expect(armed.data.startedNow).toBe(true);
      expect(armed.text).toContain("started with this call");
      await mcp.call("click", { selector: "#trigger" });
      await mcp.call("wait_for", { text: "triggered" });
      await Bun.sleep(200);
      const errors = await mcp.call("page_errors", { clear: true });
      const lines = errors.text;
      expect(lines).toContain("console.error: boom happened");
      expect(lines).toContain("console.warn: careful now");
      expect(lines).toContain("exception: Uncaught Error: uncaught later");
      expect(lines).toContain("/missing.json");
      expect(lines).toContain("Request failed");
      expect(lines).toContain("/missing.png");
      expect((await mcp.call("page_errors")).text).not.toContain("boom happened");
      await mcp.call("task_stop");
    } finally {
      await mcp.close();
    }
  }, 120_000);
});
