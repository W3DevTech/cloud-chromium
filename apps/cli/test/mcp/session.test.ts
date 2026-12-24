import { afterEach, expect, test } from "bun:test";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { InMemoryTransport } from "@modelcontextprotocol/sdk/inMemory.js";
import { ElicitRequestSchema } from "@modelcontextprotocol/sdk/types.js";
import { ControlPlane } from "../../src/mcp/control-plane";
import { McpToolError } from "../../src/mcp/errors";
import { createMcpServer } from "../../src/mcp/run";
import { McpSession, type HandBackAnswer } from "../../src/mcp/session";
import { FakePlane } from "./fake-plane";

const commandUrl = new URL("http://127.0.0.1:1/commands");
const sessions: McpSession[] = [];

function makeSession(plane: FakePlane, extra: Partial<ConstructorParameters<typeof McpSession>[0]> = {}) {
  const session = new McpSession({
    controlPlane: new ControlPlane(commandUrl, plane.fetch),
    authorizedFetch: plane.fetch,
    actionTimeoutMs: 1_000,
    ...extra
  });
  sessions.push(session);
  return session;
}

async function expectToolError(promise: Promise<unknown>, code: string): Promise<McpToolError> {
  try {
    await promise;
  } catch (error) {
    expect(error).toBeInstanceOf(McpToolError);
    expect((error as McpToolError).code as string).toBe(code);
    return error as McpToolError;
  }
  throw new Error("expected a " + code + " error but the call succeeded");
}

afterEach(() => { sessions.length = 0; });

test("a task is created in the account's only Space and listed afterwards", async () => {
  const plane = new FakePlane();
  const session = makeSession(plane);
  expect(await session.createTask({})).toEqual({ taskId: "task-1", spaceId: "space-1", control: "agent" });
  expect(plane.commands[0]).toMatchObject({ method: "task.create", spaceId: "space-1", expectedEpoch: 5, expectedRuntimeGeneration: 3 });
  expect(await session.listTasks({})).toEqual([{ taskId: "task-1", spaceId: "space-1", state: "active", pages: [], thisSession: true, control: "agent" }]);
});

test("a Space is chosen explicitly when there are several, and created when there is none", async () => {
  const plane = new FakePlane();
  plane.spaces = [
    { spaceId: "a", runtimeGeneration: 1, runtimeState: "running", lease: { epoch: 1 } },
    { spaceId: "b", runtimeGeneration: 1, runtimeState: "running", lease: { epoch: 1 } }
  ];
  const error = await expectToolError(makeSession(plane).createTask({}), "INVALID_INPUT");
  expect(error.recovery).toContain("a, b");
  await expectToolError(makeSession(plane).createTask({ spaceId: "c" }), "SPACE_UNAVAILABLE");
  expect((await makeSession(plane).createTask({ spaceId: "b" })).spaceId).toBe("b");
});

test("an unreachable or rejecting control plane is a tool error with its cause", async () => {
  const plane = new FakePlane();
  const session = makeSession({ ...plane, fetch: async () => { throw new TypeError("fetch failed"); } } as unknown as FakePlane);
  await expectToolError(session.createTask({}), "ENDPOINT_UNREACHABLE");
  const rejecting = new FakePlane();
  rejecting.replies.set("task.create", { http: 401 });
  const rejected = makeSession(rejecting, { explicitSpace: { spaceId: "space-1", epoch: 5, runtimeGeneration: 3 } });
  const error = await expectToolError(rejected.createTask({}), "ENDPOINT_REJECTED");
  expect(error.message).toContain("401");
});

test("a command that never answers ends in TOOL_TIMEOUT and the session stays usable", async () => {
  const plane = new FakePlane();
  const session = makeSession(plane);
  await session.createTask({});
  plane.replies.set("pages.list", "hang");
  const started = Date.now();
  const error = await expectToolError(session.listPages({}), "TOOL_TIMEOUT");
  expect(Date.now() - started).toBeLessThan(2_500);
  expect(error.message).toContain("outcome is unknown");
  plane.replies.delete("pages.list");
  expect((await session.listPages({})).map((page) => page.pageId)).toEqual(["page-2"]);
});

test("a queued action does not wait forever behind a stuck one", async () => {
  const plane = new FakePlane();
  const session = makeSession(plane);
  await session.createTask({});
  plane.replies.set("pages.list", "hang");
  const first = session.listPages({}).catch((error: McpToolError) => error.code);
  const second = session.listPages({}).catch((error: McpToolError) => error.code);
  expect(await Promise.all([first, second])).toEqual(["TOOL_TIMEOUT", "TOOL_TIMEOUT"]);
});

test("a takeover stops the task at the control plane and refuses every page action before it is sent", async () => {
  const plane = new FakePlane();
  const session = makeSession(plane);
  await session.createTask({});
  const taken = await session.requestTakeover({ reason: "Sign in to the bank" });
  expect(taken).toMatchObject({ control: "human", serverPaused: true, inFlightAction: "none" });
  expect(plane.methods()).toContain("task.interrupt");

  const sentBefore = plane.commands.length;
  for (const attempt of [
    () => session.listPages({}), () => session.openPage({ url: "http://127.0.0.1/" }),
    () => session.snapshot({}), () => session.click({ selector: "#go" }),
    () => session.type({ selector: "#q", text: "x" }), () => session.pressKey({ key: "Enter" }),
    () => session.waitFor({ text: "x" }), () => session.screenshot({}), () => session.pageErrors({})
  ]) {
    const error = await expectToolError(attempt(), "TAKEOVER_ACTIVE");
    expect(error.message).toContain("Sign in to the bank");
  }
  // Nothing at all reached the browser while the person was in control.
  expect(plane.commands.length).toBe(sentBefore);
  expect(await session.controlStatus({})).toMatchObject({ control: "human", serverState: "interrupted", note: "Sign in to the bank" });
});

test("a takeover that arrives while an action is running is reported, and queued actions are refused", async () => {
  const plane = new FakePlane();
  const session = makeSession(plane, { actionTimeoutMs: 5_000 });
  await session.createTask({});
  plane.delayMs = 300;
  const running = session.listPages({}).catch((error: McpToolError) => error.code);
  await Bun.sleep(100);
  const queued = session.listPages({}).catch((error: McpToolError) => error.code);
  const taken = await session.requestTakeover({});
  expect(["finished", "none"]).toContain(taken.inFlightAction);
  expect(await queued).toBe("TAKEOVER_ACTIVE");
  await running;
});

test("only the person can end a takeover: a declined prompt keeps the agent paused", async () => {
  const plane = new FakePlane();
  let answer: HandBackAnswer = "declined";
  const session = makeSession(plane, { askHandBack: async () => answer });
  await session.createTask({});
  await session.requestTakeover({});
  await expectToolError(session.resumeControl({}), "HANDBACK_REQUIRES_PERSON");
  expect(plane.taskState).toBe("interrupted");
  await expectToolError(session.listPages({}), "TAKEOVER_ACTIVE");

  answer = "accepted";
  expect(await session.resumeControl({})).toMatchObject({ control: "agent" });
  expect(plane.taskState).toBe("active");
  expect((await session.listPages({})).length).toBe(1);
});

test("a client that cannot ask the person cannot hand control back, unless the operator allows it", async () => {
  const plane = new FakePlane();
  const strict = makeSession(plane, { askHandBack: async () => "unsupported" });
  await strict.createTask({});
  await strict.requestTakeover({});
  const error = await expectToolError(strict.resumeControl({}), "HANDBACK_REQUIRES_PERSON");
  expect(error.recovery).toContain("--allow-agent-resume");

  const lenient = makeSession(new FakePlane(), { askHandBack: async () => "unsupported", allowAgentResume: true });
  await lenient.createTask({});
  await lenient.requestTakeover({});
  expect((await lenient.resumeControl({})).confirmedBy).toContain("--allow-agent-resume");
});

test("a takeover or hand-back done in the browser is noticed", async () => {
  const plane = new FakePlane();
  const session = makeSession(plane);
  await session.createTask({});
  // The person presses Take over in the browser: the control plane interrupts the Task.
  plane.taskState = "interrupted";
  await expectToolError(session.listPages({}), "TAKEOVER_ACTIVE");
  expect((await session.controlStatus({})).control).toBe("human");
  // The person presses Hand back: the control plane resumes it.
  plane.taskState = "active";
  expect(await session.controlStatus({})).toMatchObject({ control: "agent" });
  expect((await session.listPages({})).length).toBe(1);
});

test("a person's takeover that could not be sent to the control plane still pauses the agent", async () => {
  const plane = new FakePlane();
  const session = makeSession(plane);
  await session.createTask({});
  plane.replies.set("task.interrupt", { status: "failed", errorCode: "LEASE_STALE" });
  const taken = await session.requestTakeover({});
  expect(taken).toMatchObject({ control: "human", serverPaused: false });
  await expectToolError(session.listPages({}), "TAKEOVER_ACTIVE");
});

test("refs from before a hand-back or from no snapshot are refused with the next step", async () => {
  const plane = new FakePlane();
  const session = makeSession(plane);
  await session.createTask({});
  await session.openPage({ url: "http://127.0.0.1/x" });
  const error = await expectToolError(session.click({ ref: "e1" }), "REF_UNKNOWN");
  expect(error.recovery).toContain("page_snapshot");
});

test("stale, lease and runtime failures are named with a recovery", async () => {
  const plane = new FakePlane();
  const session = makeSession(plane);
  await session.createTask({});
  plane.replies.set("task.get", { status: "failed", errorCode: "RUNTIME_REPLACED" });
  const error = await expectToolError(session.listPages({}), "RUNTIME_REPLACED");
  expect(error.recovery).toContain("task_create");
});

test("a finished task cannot be used again", async () => {
  const plane = new FakePlane();
  const session = makeSession(plane);
  await session.createTask({});
  expect(await session.stopTask({ outcome: "finish" })).toMatchObject({ state: "finished", closedPageIds: ["page-2"] });
  await expectToolError(session.listPages({}), "TASK_ENDED");
});

// ----- the MCP surface -----

async function connect(plane: FakePlane, options: { elicitation?: "accept" | "decline" } = {}) {
  const { server, session } = createMcpServer({
    commandUrl,
    authorizedFetch: plane.fetch,
    arguments: { allowAgentResume: false, actionTimeoutMs: 1_000 }
  });
  const [serverSide, clientSide] = InMemoryTransport.createLinkedPair();
  const client = new Client({ name: "t", version: "1" }, { capabilities: options.elicitation === undefined ? {} : { elicitation: {} } });
  if (options.elicitation !== undefined) {
    client.setRequestHandler(ElicitRequestSchema, async () =>
      options.elicitation === "accept" ? { action: "accept", content: { handedBack: true } } : { action: "decline" });
  }
  await Promise.all([server.connect(serverSide), client.connect(clientSide)]);
  return { client, session, close: () => client.close() };
}

test("every tool has a name, a description and a JSON schema an agent can use", async () => {
  const connection = await connect(new FakePlane());
  try {
    const { tools } = await connection.client.listTools();
    const names = tools.map((tool) => tool.name);
    expect(new Set(names).size).toBe(names.length);
    for (const wanted of ["task_create", "task_list", "task_stop", "page_open", "page_list", "page_close", "page_snapshot",
      "click", "type", "press_key", "select_option", "wait_for", "screenshot", "page_errors", "dialog", "request_takeover", "resume_control", "control_status"]) {
      expect(names).toContain(wanted);
    }
    for (const tool of tools) {
      expect(tool.description!.length).toBeGreaterThan(40);
      expect(tool.inputSchema.type).toBe("object");
      const properties = (tool.inputSchema.properties ?? {}) as Record<string, { description?: string }>;
      for (const [name, schema] of Object.entries(properties)) {
        if (name === "taskId" || name === "pageId" || name === "ref" || name === "selector" || name === "url" || name === "spaceId") {
          expect(schema.description, tool.name + "." + name).toBeTruthy();
        }
      }
    }
    expect(tools.find((tool) => tool.name === "click")!.inputSchema.properties).toHaveProperty("ref");
    expect(tools.find((tool) => tool.name === "page_snapshot")!.annotations?.readOnlyHint).toBe(true);
  } finally {
    await connection.close();
  }
});

test("tool failures come back as MCP tool errors with a code, never as protocol errors or crashes", async () => {
  const plane = new FakePlane();
  const connection = await connect(plane);
  try {
    const noTask = await connection.client.callTool({ name: "page_snapshot", arguments: {} }) as any;
    expect(noTask.isError).toBe(true);
    expect(noTask.structuredContent.error.code).toBe("NO_TASK");
    expect(noTask.content[0].text).toContain("[NO_TASK]");

    await connection.client.callTool({ name: "task_create", arguments: {} });
    const both = await connection.client.callTool({ name: "click", arguments: { ref: "e1", selector: "#a" } }) as any;
    expect(both.isError).toBe(true);
    expect(both.structuredContent.error.code).toBe("INVALID_INPUT");

    const badUrl = await connection.client.callTool({ name: "page_open", arguments: { url: "file:///etc/passwd" } }) as any;
    expect(badUrl.isError).toBe(true);

    const badRef = await connection.client.callTool({ name: "click", arguments: { ref: "not-a-ref" } }) as any;
    expect(badRef.isError).toBe(true);

    plane.replies.set("pages.list", "hang");
    const hung = await connection.client.callTool({ name: "page_list", arguments: {} }) as any;
    expect(hung.isError).toBe(true);
    expect(hung.structuredContent.error.code).toBe("TOOL_TIMEOUT");
    // The server is still alive.
    expect((await connection.client.listTools()).tools.length).toBeGreaterThan(10);
  } finally {
    await connection.close();
  }
});

test("request_takeover reports who is in control and resume_control asks the person", async () => {
  const plane = new FakePlane();
  const connection = await connect(plane, { elicitation: "decline" });
  try {
    await connection.client.callTool({ name: "task_create", arguments: {} });
    const taken = await connection.client.callTool({ name: "request_takeover", arguments: { reason: "CAPTCHA" } }) as any;
    expect(taken.isError).toBeFalsy();
    expect(taken.structuredContent).toMatchObject({ control: "human", serverPaused: true });
    const status = await connection.client.callTool({ name: "control_status", arguments: {} }) as any;
    expect(status.content[0].text).toContain("The person is in control");
    const blocked = await connection.client.callTool({ name: "page_list", arguments: {} }) as any;
    expect(blocked.structuredContent.error.code).toBe("TAKEOVER_ACTIVE");
    const declined = await connection.client.callTool({ name: "resume_control", arguments: {} }) as any;
    expect(declined.structuredContent.error.code).toBe("HANDBACK_REQUIRES_PERSON");
  } finally {
    await connection.close();
  }

  const accepting = await connect(new FakePlane(), { elicitation: "accept" });
  try {
    await accepting.client.callTool({ name: "task_create", arguments: {} });
    await accepting.client.callTool({ name: "request_takeover", arguments: {} });
    const resumed = await accepting.client.callTool({ name: "resume_control", arguments: {} }) as any;
    expect(resumed.isError).toBeFalsy();
    expect(resumed.structuredContent.control).toBe("agent");
  } finally {
    await accepting.close();
  }
});

const productPlane = (plane: FakePlane) =>
  makeSession(plane, { controlPlane: new ControlPlane(new URL("http://127.0.0.1:1/product/commands"), plane.fetch) });

test("an older product gateway without element commands gives a plain outline and a precise error for ref actions", async () => {
  const plane = new FakePlane();
  for (const method of ["page.evaluate", "page.element_snapshot", "page.element_click", "page.element_press"]) {
    plane.replies.set(method, { http: 400, body: { errorCode: "INVALID_ARGUMENT", message: "Unsupported product command" } });
  }
  plane.replies.set("page.snapshot", {
    result: { page: plane.page(), snapshot: { nodes: [{ role: "heading", name: "Welcome", depth: 0 }, { role: "button", name: "Go", depth: 0 }] } }
  });
  const session = productPlane(plane);
  await session.createTask({});
  await session.openPage({ url: "http://127.0.0.1/x" });
  const snap = await session.snapshot({});
  expect(snap.text).toContain("Welcome");
  expect(snap.text).toContain("elements have no refs here");
  await expectToolError(session.click({ selector: "#go" }), "UNSUPPORTED_ENDPOINT");
  await expectToolError(session.pressKey({ key: "Enter" }), "UNSUPPORTED_ENDPOINT");
  const error = await expectToolError(session.pageErrors({}), "UNSUPPORTED_ENDPOINT");
  expect(error.message).toContain("page.evaluate");
});

test("on the product endpoint refs and actions are typed commands, never page.evaluate, and failures keep their codes", async () => {
  const plane = new FakePlane();
  plane.replies.set("page.element_snapshot", { result: {
    page: plane.page(), nonce: "n", elementsTruncated: false,
    snapshot: { nodes: [{ role: "textbox", name: "Name", depth: 0 }] },
    elements: [{ id: "n.e1", role: "textbox", name: "Name", tag: "input" }]
  } });
  const session = productPlane(plane);
  await session.createTask({});
  await session.openPage({ url: "http://127.0.0.1/x" });
  const ref = (await session.snapshot({})).elements[0]!.ref;
  expect((await session.type({ ref, text: "secret words", submit: true })).submitted).toBe(true);
  const fill = plane.commands.find((command) => command.method === "page.element_fill")!;
  expect(fill.params).toEqual({ target: { ref: "n.e1" }, value: "secret words", leaveField: false, presentation: { targetName: "Name" } });
  expect(plane.methods()).toContain("page.element_press");
  expect(plane.methods()).not.toContain("page.evaluate");
  for (const [reason, code] of [["changed", "REF_CHANGED"], ["disabled", "TARGET_DISABLED"], ["obscured", "TARGET_OBSCURED"]] as const) {
    plane.replies.set("page.element_click", { status: "failed", errorCode: "INVALID_ARGUMENT", failure: { reason, by: "div" } });
    await expectToolError(session.click({ ref }), code);
  }
  plane.replies.set("page.element_fill", { result: { verified: false, found: true, length: 2, actual: "ab" } });
  await expectToolError(session.type({ ref, text: "abc" }), "VALUE_NOT_APPLIED");
});

// ----- dialogs, page ownership and navigation, against the fake plane -----

/** A browser-events reply that reports `events` once and nothing afterwards. */
function eventsReply(events: unknown[]) {
  return (command: { params?: unknown }) => {
    const after = (command.params as { afterCursor: number }).afterCursor;
    return after < 1
      ? { result: { status: "ok", requestedCursor: after, events, latestCursor: 1 } }
      : { result: { status: "ok", requestedCursor: after, events: [], latestCursor: 1 } };
  };
}
const dialogOpened = (kind: string, extra: Record<string, unknown> = {}) => ({
  type: "dialog.opened", payload: { dialogId: "d1", pageId: "page-2", documentGeneration: 0, kind, message: "Sure?", ...extra }
});

test("a dialog the browser reports is refused with DIALOG_OPEN before any page command, and the dialog tool answers it", async () => {
  const plane = new FakePlane();
  const session = makeSession(plane);
  await session.createTask({});
  await session.openPage({ url: "http://127.0.0.1/x" });
  plane.replies.set("browser.events.read", eventsReply([dialogOpened("prompt", { defaultValue: "x" })]));
  const sentBefore = plane.methods().filter((method) => method === "page.snapshot").length;
  const error = await expectToolError(session.snapshot({}), "DIALOG_OPEN");
  expect(error.message).toContain("Sure?");
  expect(error.recovery).toContain("dialog");
  expect(plane.methods().filter((method) => method === "page.snapshot").length).toBe(sentBefore);

  const answered = await session.dialog({ action: "accept", promptText: "Ada" });
  expect(answered).toMatchObject({ pageId: "page-2", kind: "prompt", action: "accept", promptText: "Ada" });
  const accept = plane.commands.filter((command) => command.method === "page.dialog.accept").at(-1)!;
  expect(accept).toMatchObject({ pageId: "page-2", expectedDocumentGeneration: 0, params: { dialogId: "d1", promptText: "Ada" } });
  await expectToolError(session.dialog({ action: "dismiss" }), "NO_DIALOG");
});

test("dismiss goes to page.dialog.dismiss, and a dialog on a page the task does not own is not answered without adopt", async () => {
  const plane = new FakePlane();
  plane.replies.set("pages.list", { result: { pages: [plane.page(), plane.page({ pageId: "page-9" })] } });
  const session = makeSession(plane);
  await session.createTask({});
  await session.openPage({ url: "http://127.0.0.1/x" });
  plane.replies.set("browser.events.read", eventsReply([
    dialogOpened("confirm"), { ...dialogOpened("alert"), payload: { ...dialogOpened("alert").payload, dialogId: "d9", pageId: "page-9" } }
  ]));
  const error = await expectToolError(session.dialog({ action: "dismiss", pageId: "page-9" }), "PAGE_NOT_OWNED");
  expect(error.recovery).toContain("adopt");
  expect((await session.dialog({ action: "dismiss" })).kind).toBe("confirm");
  expect(plane.commands.filter((command) => command.method === "page.dialog.dismiss").at(-1)).toMatchObject({ pageId: "page-2", params: { dialogId: "d1" } });
  expect((await session.dialog({ action: "accept", pageId: "page-9", adopt: true })).pageId).toBe("page-9");
});

test("a dialog that opens while an action is running stops it with DIALOG_OPEN long before the deadline", async () => {
  const plane = new FakePlane();
  const session = makeSession(plane, { actionTimeoutMs: 20_000 });
  await session.createTask({});
  await session.openPage({ url: "http://127.0.0.1/x" });
  let reads = 0;
  plane.replies.set("browser.events.read", (command) => {
    reads += 1;
    return reads < 3 ? eventsReply([])(command) : eventsReply([dialogOpened("confirm")])({ params: { afterCursor: 0 } });
  });
  plane.replies.set("page.wait_for", "hang");
  const started = Date.now();
  const error = await expectToolError(session.waitFor({ selector: "#never", timeoutMs: 10_000 }), "DIALOG_OPEN");
  expect(Date.now() - started).toBeLessThan(5_000);
  expect(error.message).toContain("interrupted");
});

test("without browser events, a stalled page is reported with the likely cause named; with events and no dialog it is not", async () => {
  const plane = new FakePlane();
  const session = makeSession(plane);
  await session.createTask({});
  await session.openPage({ url: "http://127.0.0.1/x" });
  plane.replies.set("browser.events.read", { status: "failed", errorCode: "RUNTIME_REPLACED" });
  plane.replies.set("page.mouse_click", { status: "failed", errorCode: "DEADLINE_EXCEEDED" });
  const stalled = await expectToolError(session.click({ x: 1, y: 1 }), "DEADLINE_EXCEEDED");
  expect(stalled.recovery).toContain("dialog");
  expect(stalled.recovery).not.toContain("timeoutMs");
  plane.replies.set("page.mouse_click", "hang");
  const hung = await expectToolError(session.click({ x: 1, y: 1 }), "TOOL_TIMEOUT");
  expect(hung.recovery).toContain("JavaScript alert, confirm or prompt dialog");

  const reporting = new FakePlane();
  const healthy = makeSession(reporting);
  await healthy.createTask({});
  await healthy.openPage({ url: "http://127.0.0.1/x" });
  reporting.replies.set("page.mouse_click", "hang");
  const plain = await expectToolError(healthy.click({ x: 1, y: 1 }), "TOOL_TIMEOUT");
  expect(plain.recovery).not.toContain("JavaScript alert");
});

test("a session acts only on pages it opened or adopted", async () => {
  const plane = new FakePlane();
  plane.replies.set("pages.list", { result: { pages: [plane.page(), plane.page({ pageId: "page-9", title: "Theirs" })] } });
  const session = makeSession(plane);
  await session.createTask({});
  await session.openPage({ url: "http://127.0.0.1/x" });
  expect((await session.listPages({})).map((page) => [page.pageId, page.ownedByTask])).toEqual([["page-2", true], ["page-9", false]]);
  for (const attempt of [
    () => session.snapshot({ pageId: "page-9" }), () => session.click({ pageId: "page-9", selector: "#a" }),
    () => session.click({ pageId: "page-9", x: 1, y: 1 }), () => session.type({ pageId: "page-9", selector: "#a", text: "x" }),
    () => session.pressKey({ pageId: "page-9", key: "Tab" }), () => session.navigate({ pageId: "page-9", url: "http://127.0.0.1/y" }),
    () => session.closePage({ pageId: "page-9" }), () => session.screenshot({ pageId: "page-9" })
  ]) {
    await expectToolError(attempt(), "PAGE_NOT_OWNED");
  }
  expect(plane.methods()).not.toContain("page.close");
  await expectToolError(session.snapshot({ pageId: "page-77" }), "UNKNOWN_PAGE");
  // Adoption is explicit and sticks.
  await session.click({ pageId: "page-9", x: 1, y: 1, adopt: true });
  expect((await session.listPages({})).find((page) => page.pageId === "page-9")!.ownedByTask).toBe(true);
  await session.click({ pageId: "page-9", x: 2, y: 2 });
});

test("a popup opened by one of the task's pages belongs to the task", async () => {
  const plane = new FakePlane();
  plane.replies.set("pages.list", { result: { pages: [plane.page(), plane.page({ pageId: "page-5" })] } });
  const session = makeSession(plane);
  await session.createTask({});
  await session.openPage({ url: "http://127.0.0.1/x" });
  plane.replies.set("browser.events.read", eventsReply([
    { type: "popup.opened", payload: { pageId: "page-2", documentGeneration: 0, openerPageId: "page-2", popupPageId: "page-5", url: "http://127.0.0.1/p" } },
    { type: "popup.opened", payload: { pageId: "page-8", documentGeneration: 0, openerPageId: "page-8", popupPageId: "page-6", url: "http://127.0.0.1/q" } }
  ]));
  expect((await session.listPages({})).map((page) => [page.pageId, page.ownedByTask])).toEqual([["page-2", true], ["page-5", true]]);
});

test("a navigation during the diagnosis of a failed action is REF_STALE, not a generic INVALID_ARGUMENT", async () => {
  const plane = new FakePlane();
  const session = makeSession(plane);
  await session.createTask({});
  await session.openPage({ url: "http://127.0.0.1/x" });
  // The page script fails (the old document is being torn down); asking it why finds a newer document.
  let evaluations = 0;
  plane.replies.set("page.evaluate", () => {
    evaluations += 1;
    return evaluations === 1 ? { status: "failed", errorCode: "INVALID_ARGUMENT" } : { status: "failed", errorCode: "REF_STALE" };
  });
  const error = await expectToolError(session.click({ selector: "#go" }), "REF_STALE");
  expect(error.message).toContain("navigated");
  expect(error.recovery).toContain("page_snapshot");
});
