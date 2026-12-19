// The MCP server and the control view: what the control plane says about who is in control becomes precise tool
// errors (PERSON_IN_CONTROL, TAKEOVER_PENDING, SNAPSHOT_REQUIRED), and a hand back never wedges the session. The
// fake plane drives the real state machine of packages/contracts, so the phases are the control plane's own.
import { expect, test } from "bun:test";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { InMemoryTransport } from "@modelcontextprotocol/sdk/inMemory.js";
import { reduceControlView } from "../../../../packages/contracts/src";
import { ControlPlane } from "../../src/mcp/control-plane";
import { McpToolError, normalizeError, receiptError, refusalError } from "../../src/mcp/errors";
import { ReceiptFailureException } from "../../../../packages/sdk/src";
import { createMcpServer } from "../../src/mcp/run";
import { McpSession } from "../../src/mcp/session";
import { FakePlane } from "./fake-plane";

const productUrl = new URL("http://127.0.0.1:1/product/commands");
const operatorUrl = new URL("http://127.0.0.1:1/commands");

function makeSession(plane: FakePlane, url = productUrl, extra: Partial<ConstructorParameters<typeof McpSession>[0]> = {}) {
  return new McpSession({
    controlPlane: new ControlPlane(url, plane.fetch), authorizedFetch: plane.fetch, actionTimeoutMs: 2_000, ...extra
  });
}

async function toolError(promise: Promise<unknown>, code: string): Promise<McpToolError> {
  try {
    await promise;
  } catch (error) {
    expect(error).toBeInstanceOf(McpToolError);
    expect((error as McpToolError).code as string).toBe(code);
    return error as McpToolError;
  }
  throw new Error("expected " + code + " but the call succeeded");
}

async function started(plane = new FakePlane()) {
  plane.enableControl();
  const session = makeSession(plane);
  await session.createTask({ name: "Book the 9am train" });
  return { plane, session };
}

test("a refusal becomes the precise error, whatever the coarse error code of the receipt says", () => {
  const base = { message: "m", retryable: true, nextStep: "protocol words" };
  const person = refusalError({ ...base, reason: "person_in_control" }, "click");
  expect(person.code).toBe("PERSON_IN_CONTROL");
  expect(person.recovery).toContain("Hand back");
  const pending = refusalError({ ...base, reason: "takeover_pending" }, "click");
  expect(pending.code).toBe("TAKEOVER_PENDING");
  const snapshot = refusalError({ ...base, reason: "snapshot_required", currentEpoch: 12 }, "click");
  expect(snapshot.code).toBe("SNAPSHOT_REQUIRED");
  expect(snapshot.currentEpoch).toBe(12);
  expect(snapshot.message).toContain("epoch 12");
  expect(snapshot.render()).toContain("\nNext step: Call page_snapshot");
  // The recovery is in this server's tools, not the protocol's.
  expect(snapshot.render()).not.toContain("protocol words");
  // The same through a receipt and through an SDK exception.
  const receipt = { requestId: "r", status: "failed" as const, errorCode: "LEASE_STALE" as const, runtimeGeneration: 1, refusal: { ...base, reason: "snapshot_required" as const, currentEpoch: 3 } };
  expect(receiptError(receipt, "Clicking").code).toBe("SNAPSHOT_REQUIRED");
  expect(normalizeError(new ReceiptFailureException(receipt, "Could not"), "x").code).toBe("SNAPSHOT_REQUIRED");
  // Without a refusal the old, coarse message is unchanged.
  expect(receiptError({ ...receipt, refusal: undefined }, "Clicking").code).toBe("LEASE_STALE");
});

test("task_create sends the name, which the browser shows, and reports it", async () => {
  const plane = new FakePlane();
  plane.enableControl();
  const session = makeSession(plane);
  const created = await session.createTask({ name: "Book the 9am train" });
  expect(created).toEqual({ taskId: "task-1", spaceId: "space-1", control: "agent", name: "Book the 9am train" });
  expect(plane.commands[0]).toMatchObject({ method: "task.create", params: { name: "Book the 9am train" } });
  // Without a name the params stay empty, as before.
  const plain = new FakePlane();
  await makeSession(plain, operatorUrl).createTask({});
  expect(plain.commands[0]!.params).toEqual({});
});

test("a person in control is PERSON_IN_CONTROL with a next step, and nothing reaches the browser", async () => {
  const { plane, session } = await started();
  plane.personTakesOver();
  const sent = plane.commands.length;
  const error = await toolError(session.listPages({}), "PERSON_IN_CONTROL");
  expect(error.render()).toContain("Next step:");
  expect(error.recovery).toContain("page_snapshot");
  expect(error.refusal?.reason).toBe("person_in_control");
  // Only the preflight reached the control plane, and it was refused there.
  expect(plane.commands.slice(sent).map((command) => command.method)).toEqual(["task.get"]);
  // It stays PERSON_IN_CONTROL, without retry loops hammering anything else.
  await toolError(session.click({ x: 3, y: 4 }), "PERSON_IN_CONTROL");
  await toolError(session.snapshot({}), "PERSON_IN_CONTROL");
  expect(plane.commands.slice(sent).every((command) => command.method === "task.get")).toBe(true);
});

test("a takeover under way is TAKEOVER_PENDING", async () => {
  const { plane, session } = await started();
  plane.view = reduceControlView(plane.view!, { type: "takeover_requested" }, Date.now());
  const error = await toolError(session.listPages({}), "TAKEOVER_PENDING");
  expect(error.recovery).toContain("control_status");
  expect(error.refusal?.reason).toBe("takeover_pending");
});

test("after a hand back the first page tool is SNAPSHOT_REQUIRED with the epoch, until page_snapshot is called", async () => {
  const { plane, session } = await started();
  await session.openPage({ url: "http://127.0.0.1/x" });
  plane.personTakesOver();
  await toolError(session.listPages({}), "PERSON_IN_CONTROL");
  plane.personHandsBack();
  const epoch = plane.view!.leaseEpoch;
  expect(epoch).toBe(7);

  const first = await toolError(session.click({ x: 10, y: 10 }), "SNAPSHOT_REQUIRED");
  expect(first.currentEpoch).toBe(epoch);
  expect(first.message).toContain("epoch " + epoch);
  expect(first.render()).toContain("Next step: Call page_snapshot");
  const sent = plane.commands.length;
  // The session knows now: further page tools are refused locally, nothing is sent.
  for (const attempt of [
    () => session.click({ x: 1, y: 2 }), () => session.type({ selector: "#a", text: "x" }), () => session.pressKey({ key: "Enter" }),
    () => session.navigate({ url: "http://127.0.0.1/y" }), () => session.listPages({}), () => session.screenshot({}),
    () => session.openPage({ url: "http://127.0.0.1/z" })
  ]) {
    const error = await toolError(attempt(), "SNAPSHOT_REQUIRED");
    expect(error.currentEpoch).toBe(epoch);
  }
  expect(plane.commands.length).toBe(sent);
  // Task tools are not page tools.
  expect(await session.controlStatus({})).toMatchObject({ control: "agent", snapshotRequired: true, phase: "handed_back", leaseEpoch: epoch });

  // page_snapshot looks first (what the control plane waits for), then reads the page.
  await session.snapshot({});
  const methods = plane.commands.slice(sent).map((command) => command.method);
  expect(methods).toContain("page.snapshot");
  expect(plane.view!.phase).toBe("agent");
  expect(plane.commands.slice(sent).every((command) => command.expectedEpoch === epoch)).toBe(true);
  expect(await session.controlStatus({})).toMatchObject({ snapshotRequired: false, phase: "agent" });
  expect((await session.listPages({})).length).toBe(1);
  expect(await session.click({ x: 10, y: 10 })).toMatchObject({ target: "coordinates 10,10" });
});

test("page_snapshot as the very first call after a hand back works at once", async () => {
  const { plane, session } = await started();
  await session.openPage({ url: "http://127.0.0.1/x" });
  plane.personTakesOver();
  plane.personHandsBack();
  const snap = await session.snapshot({});
  expect(snap.page.pageId).toBe("page-2");
  expect(plane.view!.phase).toBe("agent");
  expect(await session.click({ x: 1, y: 1 })).toMatchObject({ pageId: "page-2" });
});

test("the server's own SNAPSHOT_REQUIRED refusal is mapped, with the epoch it names", async () => {
  const { plane, session } = await started();
  await session.openPage({ url: "http://127.0.0.1/x" });
  const snap = await session.snapshot({});
  expect(snap.page.pageId).toBe("page-2");
  // The hand back happens while the session believes the agent is in control and the epoch is the old one,
  // and the control plane's answer to the click itself carries the refusal.
  plane.personTakesOver();
  plane.personHandsBack();
  plane.replies.set("task.get", { status: "applied", result: { task: { id: "task-1", spaceId: "space-1", createdBy: "u", state: "active", pages: {} } } });
  const error = await toolError(session.click({ x: 5, y: 5 }), "SNAPSHOT_REQUIRED");
  expect(error.currentEpoch).toBe(7);
  expect(error.refusal?.reason).toBe("snapshot_required");
});

test("the person can take over again after the agent looked: the cycle repeats without wedging", async () => {
  const { plane, session } = await started();
  await session.openPage({ url: "http://127.0.0.1/x" });
  for (let round = 0; round < 3; round += 1) {
    plane.personTakesOver();
    await toolError(session.snapshot({}), "PERSON_IN_CONTROL");
    plane.personHandsBack();
    await toolError(session.click({ x: 1, y: 1 }), "SNAPSHOT_REQUIRED");
    await session.snapshot({});
    await session.click({ x: 1, y: 1 });
  }
  expect(plane.view!.leaseEpoch).toBe(5 + 6);
});

test("a hand back while the person had taken over twice in a row (takeover during the snapshot) is still recoverable", async () => {
  const { plane, session } = await started();
  await session.openPage({ url: "http://127.0.0.1/x" });
  plane.personTakesOver();
  plane.personHandsBack();
  await toolError(session.click({ x: 1, y: 1 }), "SNAPSHOT_REQUIRED");
  // The person takes over again before the agent looked.
  plane.personTakesOver();
  await toolError(session.snapshot({}), "PERSON_IN_CONTROL");
  plane.personHandsBack();
  await session.snapshot({});
  await session.click({ x: 1, y: 1 });
});

test("control_status and request_takeover report the lease phase, and control_status works while the person is in control", async () => {
  const { plane, session } = await started();
  expect(await session.controlStatus({})).toMatchObject({ control: "agent", phase: "agent", leaseEpoch: 5, snapshotRequired: false, taskName: "Book the 9am train" });
  const taken = await session.requestTakeover({ reason: "Sign in" });
  expect(taken).toMatchObject({ control: "human", serverPaused: true, phase: "agent", leaseEpoch: 5 });
  // The person presses Take over in the browser.
  plane.personTakesOver();
  expect(await session.controlStatus({})).toMatchObject({ control: "human", phase: "person", serverState: "interrupted", leaseEpoch: 6 });
  // resume_control cannot be answered while the person still has the lease.
  await toolError(session.resumeControl({}), "PERSON_IN_CONTROL");
});

test("a person's Hand back in the browser is the confirmation resume_control needs", async () => {
  const { plane, session } = await started();
  await session.openPage({ url: "http://127.0.0.1/x" });
  await session.requestTakeover({});
  plane.personTakesOver();
  plane.personHandsBack();
  expect(await session.controlStatus({})).toMatchObject({ phase: "handed_back", snapshotRequired: true });
  const resumed = await session.resumeControl({});
  expect(resumed.confirmedBy).toContain("Hand back");
  expect(resumed).toMatchObject({ control: "agent", snapshotRequired: true });
  // The task was resumed with the new epoch, and the next page tool still has to look first.
  expect(plane.commands.filter((command) => command.method === "task.resume").at(-1)!.expectedEpoch).toBe(7);
  await toolError(session.listPages({}), "SNAPSHOT_REQUIRED");
  await session.snapshot({});
  expect((await session.listPages({})).length).toBe(1);
});

test("a task without a page of its own is not wedged by a hand back: the look clears it and page_open works", async () => {
  const { plane, session } = await started();
  plane.personTakesOver();
  plane.personHandsBack();
  await toolError(session.openPage({ url: "http://127.0.0.1/x" }), "SNAPSHOT_REQUIRED");
  // The task has no page yet, so page_snapshot cannot read one, but it has looked, which is what unblocks the rest.
  await toolError(session.snapshot({}), "NO_PAGE");
  expect(plane.view!.phase).toBe("agent");
  expect((await session.openPage({ url: "http://127.0.0.1/x" })).pageId).toBe("page-2");
});

test("task_stop and a new task work after a hand back without a snapshot of the old task", async () => {
  const { plane, session } = await started();
  await session.openPage({ url: "http://127.0.0.1/x" });
  plane.personTakesOver();
  plane.personHandsBack();
  // A new task in a pinned Space whose epoch is from before: it takes the new epoch and looks, not acts.
  const pinned = makeSession(plane, productUrl, { explicitSpace: { spaceId: "space-1", epoch: 5, runtimeGeneration: 3 } });
  const created = await pinned.createTask({ name: "Second" });
  expect(created.taskId).toBe("task-1");
  expect(plane.commands.some((command) => command.method === "page.snapshot")).toBe(true);
  // Stopping the first task does not need a snapshot.
  expect((await session.stopTask({ outcome: "finish" })).state).toBe("finished");
});

test("without a control view (operator endpoint) an epoch that moved is a hand back and costs one snapshot", async () => {
  const plane = new FakePlane();
  plane.enableControl();
  const session = makeSession(plane, operatorUrl);
  await session.createTask({});
  await session.openPage({ url: "http://127.0.0.1/x" });
  plane.personTakesOver();
  const refused = await toolError(session.listPages({}), "PERSON_IN_CONTROL");
  expect(refused.recovery).toContain("Hand back");
  plane.personHandsBack();
  await toolError(session.click({ x: 1, y: 1 }), "SNAPSHOT_REQUIRED");
  await session.snapshot({});
  expect(await session.click({ x: 1, y: 1 })).toMatchObject({ pageId: "page-2" });
  // An operator endpoint is never asked for a control view.
  expect(plane.hits).not.toContain("POST /product/control/view");
});

test("an endpoint that does not know the control view still gives the old behaviour", async () => {
  const plane = new FakePlane();
  const session = makeSession(plane);
  await session.createTask({});
  plane.replies.set("task.get", { status: "failed", errorCode: "LEASE_STALE" });
  const error = await toolError(session.listPages({}), "LEASE_STALE");
  expect(error.recovery).toContain("task_create");
});

// ----- the MCP surface -----

async function connect(plane: FakePlane) {
  const { server } = createMcpServer({
    commandUrl: productUrl, authorizedFetch: plane.fetch, arguments: { allowAgentResume: false, actionTimeoutMs: 2_000 }
  });
  const [serverSide, clientSide] = InMemoryTransport.createLinkedPair();
  const client = new Client({ name: "t", version: "1" }, { capabilities: {} });
  await Promise.all([server.connect(serverSide), client.connect(clientSide)]);
  const call = async (name: string, args: Record<string, unknown> = {}) => await client.callTool({ name, arguments: args }) as any;
  return { client, call, close: () => client.close() };
}

test("over MCP: task_create takes a name, errors carry code, next step and epoch, status shows the phase", async () => {
  const plane = new FakePlane();
  plane.enableControl();
  const mcp = await connect(plane);
  try {
    const tools = (await mcp.client.listTools()).tools;
    expect(tools.find((tool) => tool.name === "task_create")!.inputSchema.properties).toHaveProperty("name");
    const created = await mcp.call("task_create", { name: "Book the 9am train" });
    expect(created.structuredContent).toMatchObject({ name: "Book the 9am train" });
    expect(created.content[0].text).toContain("Book the 9am train");
    await mcp.call("page_open", { url: "http://127.0.0.1/x" });

    plane.personTakesOver();
    const refused = await mcp.call("click", { x: 1, y: 1 });
    expect(refused.isError).toBe(true);
    expect(refused.structuredContent.error.code).toBe("PERSON_IN_CONTROL");
    expect(refused.content[0].text).toContain("[PERSON_IN_CONTROL]");
    expect(refused.content[0].text).toContain("Next step:");
    const status = await mcp.call("control_status");
    expect(status.isError).toBeFalsy();
    expect(status.structuredContent).toMatchObject({ control: "human", phase: "person" });
    expect(status.content[0].text).toContain("Lease phase: person");

    plane.personHandsBack();
    const eager = await mcp.call("type", { selector: "#a", text: "x" });
    expect(eager.structuredContent.error).toMatchObject({ code: "SNAPSHOT_REQUIRED", currentEpoch: 7 });
    expect(eager.content[0].text).toContain("Next step: Call page_snapshot");
    const snap = await mcp.call("page_snapshot");
    expect(snap.isError).toBeFalsy();
    expect((await mcp.call("click", { x: 1, y: 1 })).isError).toBeFalsy();
  } finally {
    await mcp.close();
  }
});

test("typed text never survives in an action label, even when the snapshot cut the name or the value", async () => {
  const { session } = await started();
  const internals = session as unknown as {
    rememberTyped(task: unknown, text: string): void;
    safeLabel(task: unknown, entry: { role: string; name: string; inPageId: string; value?: string }): string;
    tasks: Map<string, unknown>;
  };
  const task = [...(internals.tasks as Map<string, unknown>).values()][0];
  const note = "My private note: the patient has condition X and lives at 12 Example Street, and the next visit is on Monday. " +
    "Please do not tell anyone else about this, it is only for the doctor. ".repeat(3);
  internals.rememberTyped(task, note);
  const entry = (name: string, value?: string) => ({ role: "textbox", name, inPageId: "p1", ...(value === undefined ? {} : { value }) });
  // The page echoes the whole text into the name; the snapshot keeps 256 characters of it.
  expect(internals.safeLabel(task, entry(("Notes " + note).slice(0, 256)))).toBe("");
  // A long prefix in front of the echo leaves only a piece of the typed text in the name.
  expect(internals.safeLabel(task, entry(("Notes: " + "x".repeat(200) + " " + note).slice(0, 256)))).toBe("");
  // The name is cut in the middle of the echo.
  expect(internals.safeLabel(task, entry("Notes " + "y".repeat(230) + " My private note: the pa"))).toBe("");
  // The value is cut at 200 characters plus "..." and the name echoes it.
  const value = note.slice(0, 200) + "...";
  expect(internals.safeLabel(task, entry("Notes " + note.slice(0, 120), value))).toBe("");
  // Ordinary names stay.
  expect(internals.safeLabel(task, entry("Notes"))).toBe("Notes");
  expect(internals.safeLabel(task, entry("Notes for the doctor, shown to the patient"))).toBe("Notes for the doctor, shown to the patient");
  // Short typed text still needs to appear whole.
  internals.rememberTyped(task, "SECRET-1");
  expect(internals.safeLabel(task, entry("Card SECRET-1"))).toBe("");
  expect(internals.safeLabel(task, entry("Card SECRET"))).toBe("Card SECRET");
  // A page that adds or removes separators while echoing typed text.
  internals.rememberTyped(task, "4111111111111111");
  expect(internals.safeLabel(task, entry("Pay with card 4111 1111 1111 1111"))).toBe("");
  expect(internals.safeLabel(task, entry("Pay with card 4111-1111-1111-1111"))).toBe("");
  expect(internals.safeLabel(task, entry("Pay with card \uFF14\uFF11\uFF11\uFF11 1111 1111 1111"))).toBe("");
  internals.rememberTyped(task, "555-123-4567");
  expect(internals.safeLabel(task, entry("Call (555) 123-4567"))).toBe("");
  internals.rememberTyped(task, "a b c d e f g h i j k l m n o p q r s t u v w x y z");
  expect(internals.safeLabel(task, entry("Alphabet abcdefghijklmnopqrstuvwxyz"))).toBe("");
  // Too short to compare without separators, and unrelated digits, stay.
  internals.rememberTyped(task, "1-2-3");
  expect(internals.safeLabel(task, entry("Step 123 of 5"))).toBe("Step 123 of 5");
  expect(internals.safeLabel(task, entry("Pay with card 4111 1111"))).toBe("Pay with card 4111 1111");
});
