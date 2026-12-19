// The MCP server and the agent control view, end to end.
//
//  1. Over stdio against the fake control plane (no browser): the refusals of the control view as MCP tool errors.
//  2. Over stdio against the real control plane (product gateway, the harness of agent-control-journey.test.ts) with a
//     real CloudChromium: the agent fills a form, the person takes over, acts, hands back, the agent is refused with
//     SNAPSHOT_REQUIRED, takes a snapshot and finishes.
//  3. The operator endpoint with a real browser: the task name and action labels reach the control plane.
//
// 2 and 3 need a browser binary:
//   CLOUD_CHROME_TEST_CHROME_BINARY=/data/chromium-160/src/out/Release/CloudChromium bun test tests/integration/mcp-control-view.test.ts
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { afterAll, beforeAll, describe, expect, test } from "bun:test";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { StdioClientTransport } from "@modelcontextprotocol/sdk/client/stdio.js";
import type { CallToolResult } from "@modelcontextprotocol/sdk/types.js";
import { DeterministicTestProvider } from "../../packages/identity/src";
import { describeAction, type CommandEnvelope, type ControlView, type PageSummary } from "../../packages/contracts/src";
import { CloudChromeClient, HttpCommandTransport, SpaceHandle } from "../../packages/sdk/src";
import { createStandaloneControlPlaneAsync } from "../../services/control-plane/src";
import { ControlPlane } from "../../apps/cli/src/mcp/control-plane";
import { McpSession } from "../../apps/cli/src/mcp/session";
import { FakePlane } from "../../apps/cli/test/mcp/fake-plane";
import { browserBinary, cliEntry, startMcpHarness, type McpHarness } from "../fixtures/mcp-harness";
import { startMcpTestSite, type McpTestSite } from "../fixtures/mcp-site";

interface Mcp {
  client: Client;
  stderr(): string;
  close(): Promise<void>;
  call(name: string, args?: Record<string, unknown>): Promise<CallToolResult & { text: string; data: Record<string, any> }>;
}

/** Spawns `entry.ts mcp` and connects an MCP client over stdio. */
async function connectStdio(env: Record<string, string>): Promise<Mcp> {
  const transport = new StdioClientTransport({
    command: process.execPath, args: [cliEntry, "mcp"], env: { PATH: process.env.PATH ?? "", ...env }, stderr: "pipe"
  });
  let errors = "";
  transport.stderr?.on("data", (chunk: Buffer) => { errors += chunk.toString(); });
  const client = new Client({ name: "control-view-test", version: "1.0.0" }, { capabilities: {} });
  await client.connect(transport);
  return {
    client, stderr: () => errors, close: () => client.close(),
    call: async (name, args = {}) => {
      const result = await client.callTool({ name, arguments: args }) as CallToolResult;
      const text = (result.content as Array<{ type: string; text?: string }>).filter((part) => part.type === "text").map((part) => part.text).join("\n");
      return { ...result, text, data: (result.structuredContent ?? {}) as Record<string, any> };
    }
  };
}

describe("stdio against the fake control plane", () => {
  test("a person in control, a hand back and the snapshot that ends it, as tool errors an agent can follow", async () => {
    const plane = new FakePlane();
    plane.enableControl();
    // The fake plane's in-process fetch behind a loopback HTTP server, so the MCP child process can talk to it.
    const server = Bun.serve({
      hostname: "127.0.0.1", port: 0,
      fetch: async (request) => plane.fetch(request.url, { method: request.method, body: request.method === "POST" ? await request.text() : undefined })
    });
    const mcp = await connectStdio({
      CLOUD_CHROME_COMMAND_URL: "http://127.0.0.1:" + server.port + "/product/commands", CLOUD_CHROME_AUTH_TOKEN: "agent-session"
    });
    try {
      const created = await mcp.call("task_create", { name: "Book the 9am train" });
      expect(created.data).toMatchObject({ taskId: "task-1", name: "Book the 9am train" });
      expect((await mcp.call("page_open", { url: "http://127.0.0.1/x" })).isError).toBeFalsy();
      expect((await mcp.call("control_status")).data).toMatchObject({ control: "agent", phase: "agent", taskName: "Book the 9am train" });

      plane.personTakesOver();
      const refused = await mcp.call("click", { x: 4, y: 4 });
      expect(refused.isError).toBe(true);
      expect(refused.data.error.code).toBe("PERSON_IN_CONTROL");
      expect(refused.text).toContain("Next step:");
      expect((await mcp.call("control_status")).data).toMatchObject({ control: "human", phase: "person" });

      plane.personHandsBack();
      const eager = await mcp.call("click", { x: 4, y: 4 });
      expect(eager.data.error).toMatchObject({ code: "SNAPSHOT_REQUIRED", currentEpoch: 7 });
      expect(eager.text).toContain("epoch 7");
      expect(eager.text).toContain("Next step: Call page_snapshot");
      expect((await mcp.call("click", { x: 4, y: 4 })).data.error.code).toBe("SNAPSHOT_REQUIRED");
      expect((await mcp.call("page_snapshot")).isError).toBeFalsy();
      expect((await mcp.call("click", { x: 4, y: 4 })).isError).toBeFalsy();
      expect(mcp.stderr()).toContain("ready");
    } finally {
      await mcp.close();
      server.stop(true);
    }
  }, 60_000);
});

// Fixed positions, so that the agent can click without reading the page: the product gateway has no page.evaluate yet,
// so the MCP server's ref helpers are not available there, but clicks by x/y and the plain outline are.
const FORM = `<!doctype html><meta charset="utf-8"><title>form</title>
<style>body{margin:0;font:16px sans-serif}.c{position:absolute;left:20px;width:240px;height:36px;box-sizing:border-box}</style>
<label class="c" style="top:20px"><input type="radio" name="seat" id="window" value="window"> Window seat</label>
<label class="c" style="top:70px"><input type="checkbox" id="veg"> Vegetarian meal</label>
<input class="c" style="top:120px" id="name" aria-label="Passenger name">
<button class="c" style="top:170px" id="pay" type="button">Pay</button>
<script>
  const state = () => 'seat=' + (document.getElementById('window').checked ? 'window' : '-') + '|veg=' + document.getElementById('veg').checked +
    '|name=' + document.getElementById('name').value + '|paid=' + (document.body.dataset.paid ?? 'no');
  document.addEventListener('input', () => { document.title = state(); });
  document.addEventListener('change', () => { document.title = state(); });
  document.getElementById('pay').addEventListener('click', () => { document.body.dataset.paid = 'yes'; document.title = state(); });
</script>`;

const ISSUER = "https://issuer.test";
const AGENT = ISSUER + "#agent-mcp";

/** The real standalone control plane with the product gateway (as in agent-control-journey.test.ts) and a real browser. */
async function startProductPlane() {
  const directory = await mkdtemp(join(tmpdir(), "cloud-chromium-mcp-control-"));
  const website = Bun.serve({
    hostname: "127.0.0.1", port: 0, fetch: () => new Response(FORM, { headers: { "content-type": "text/html; charset=utf-8" } })
  });
  const provider = new DeterministicTestProvider();
  provider.capabilities.issuer = ISSUER;
  const signIn = async (subjectId: string) => {
    const flow = provider.beginLogin({ redirectUri: "cloud-chrome://mcp" });
    const code = provider.approveLogin({ flowId: flow.flowId, subjectId });
    return provider.completeLogin({ flowId: flow.flowId, state: flow.state, redirectUri: "cloud-chrome://mcp", code });
  };
  const owner = await signIn("space-owner");
  const agent = await signIn(AGENT);
  const plane = await createStandaloneControlPlaneAsync({
    authToken: "mcp-fixture-token", runtime: "chromium", chromeBinary: browserBinary, hostname: "127.0.0.1", port: 0,
    principalId: "space-owner", noSandbox: true, headless: true, userDataRoot: join(directory, "profiles"),
    workerLocation: "cloud", productIdentityProvider: provider
  });
  const spaceId = plane.spaceId;
  const product = async (path: string, body: unknown, who: typeof owner) => {
    const response = await fetch(new URL(path, plane.commandUrl), {
      method: "POST", headers: { authorization: "Bearer " + who.sessionId, "content-type": "application/json" }, body: JSON.stringify(body ?? {})
    });
    return { status: response.status, body: await response.json() as Record<string, any> };
  };
  const lease = async () => ((await (await fetch(new URL("/product/spaces", plane.commandUrl), {
    headers: { authorization: "Bearer " + owner.sessionId }
  })).json()) as { id: string; lease: { epoch: number; runtimeGeneration: number; heldByYou: boolean } }[]).find((entry) => entry.id === spaceId)!.lease;
  const control = async (operation: string, extra: Record<string, unknown> = {}) => {
    const current = await lease();
    return product("/product/control", {
      spaceId, operation, expectedEpoch: current.epoch, expectedRuntimeGeneration: current.runtimeGeneration, ...extra
    }, owner);
  };
  const view = async () => (await product("/product/control/view", { spaceId }, owner)).body.controlView as ControlView;
  /** A command of the person (the owner) or of the agent through the product gateway. */
  const send = async (who: typeof owner, method: string, params: unknown, extra: Record<string, unknown> = {}) => {
    const current = await lease();
    return product("/product/commands", {
      protocolVersion: "v1", requestId: "t-" + crypto.randomUUID(), spaceId, expectedEpoch: extra.expectedEpoch ?? current.epoch,
      expectedRuntimeGeneration: current.runtimeGeneration, method, params, deadlineMs: Date.now() + 20_000, ...extra
    }, who);
  };
  return {
    plane, owner, agent, spaceId, website, product, lease, control, view, send,
    productUrl: new URL("/product/commands", plane.commandUrl),
    stop: async () => {
      await plane.stop();
      website.stop(true);
      await rm(directory, { recursive: true, force: true });
    }
  };
}

describe.skipIf(process.platform !== "linux" || browserBinary === undefined)("with a real browser", () => {
  test("stdio MCP on the product gateway: the agent fills a form, the person takes over and hands back, SNAPSHOT_REQUIRED, snapshot, continue", async () => {
    const world = await startProductPlane();
    const { owner, agent, spaceId, product, lease, control, view, send, website } = world;
    let mcp: Mcp | undefined;
    try {
      expect((await product("/product/membership", { spaceId, operation: "grant-agent", subjectId: AGENT }, owner)).status).toBe(200);
      expect((await control("delegate", { subjectId: AGENT })).status).toBe(200);

      mcp = await connectStdio({ CLOUD_CHROME_COMMAND_URL: world.productUrl.href, CLOUD_CHROME_AUTH_TOKEN: agent.sessionId });
      const created = await mcp.call("task_create", { name: "Book the 9am train" });
      expect(created.isError, created.text).toBeFalsy();
      const opened = await mcp.call("page_open", { url: website.url.href });
      expect(opened.isError, opened.text).toBeFalsy();
      const pageId = opened.data.page.pageId as string;
      // Whoever holds the lease reads the title.
      const title = async () => {
        const current = await lease();
        const listed = await send(current.heldByYou ? owner : agent, "pages.list", {});
        return (listed.body.result.pages as PageSummary[]).find((entry) => entry.pageId === pageId)!.title;
      };
      await Bun.sleep(500);

      // The agent fills the first part of the form.
      expect((await mcp.call("page_snapshot")).text).toContain("Passenger name");
      expect((await mcp.call("click", { x: 140, y: 38 })).isError).toBeFalsy();
      expect((await mcp.call("click", { x: 140, y: 88 })).isError).toBeFalsy();
      expect(await title()).toContain("seat=window|veg=true");
      expect(await view()).toMatchObject({ phase: "agent", taskName: "Book the 9am train" });
      expect((await mcp.call("control_status")).data).toMatchObject({ control: "agent", phase: "agent", taskName: "Book the 9am train", snapshotRequired: false });

      // The person presses Take over. The agent's next action is refused, and says why.
      const takeover = await control("takeover");
      expect(takeover.status).toBe(200);
      expect(takeover.body.controlView.phase).toBe("person");
      const personEpoch = takeover.body.epoch as number;
      const refused = await mcp.call("click", { x: 140, y: 188 });
      expect(refused.isError).toBe(true);
      expect(refused.data.error.code).toBe("PERSON_IN_CONTROL");
      expect(refused.text).toContain("Next step:");
      const status = await mcp.call("control_status");
      expect(status.isError).toBeFalsy();
      expect(status.data).toMatchObject({ control: "human", phase: "person", leaseEpoch: personEpoch });
      expect(await title()).not.toContain("paid=yes");

      // The person types the name with their own commands.
      const typed = await send(owner, "page.fill", { selector: { kind: "css", value: "#name" }, value: "A. Traveller" }, { pageId, expectedEpoch: personEpoch });
      expect(typed.body.status).toBe("applied");

      // Hand back: the agent is refused until it looks at the page again, even with the right epoch.
      const handback = await control("handback");
      expect(handback.status).toBe(200);
      const agentEpoch = handback.body.epoch as number;
      expect(await view()).toMatchObject({ phase: "handed_back", snapshotRequired: true, leaseEpoch: agentEpoch });
      const eager = await mcp.call("click", { x: 140, y: 188 });
      expect(eager.isError).toBe(true);
      expect(eager.data.error).toMatchObject({ code: "SNAPSHOT_REQUIRED", currentEpoch: agentEpoch });
      expect(eager.text).toContain("Next step: Call page_snapshot");
      expect(await title()).not.toContain("paid=yes");
      expect((await mcp.call("click", { x: 140, y: 188 })).data.error.code).toBe("SNAPSHOT_REQUIRED");
      expect((await mcp.call("control_status")).data).toMatchObject({ control: "agent", phase: "handed_back", snapshotRequired: true });

      // The snapshot shows what the person did, and ends it.
      const snap = await mcp.call("page_snapshot");
      expect(snap.isError, snap.text).toBeFalsy();
      expect(snap.text).toContain("A. Traveller");
      expect(await view()).toMatchObject({ phase: "agent", snapshotRequired: false });
      const paid = await mcp.call("click", { x: 140, y: 188 });
      expect(paid.isError, paid.text).toBeFalsy();
      const final = await view();
      expect(final.action).toMatchObject({ kind: "click", outcome: "applied" });
      expect(final.action!.position!.x).toBeGreaterThan(0);
      expect(await title()).toContain("seat=window|veg=true|name=A. Traveller|paid=yes");
      expect((await mcp.call("task_stop")).isError).toBeFalsy();
      expect(mcp.stderr()).not.toContain(agent.sessionId);
    } finally {
      await mcp?.close();
      await world.stop();
    }
  }, 150_000);

  test("the SDK's task name and action label reach the browser's control view; a typed value never does", async () => {
    const world = await startProductPlane();
    const { owner, agent, spaceId, product, control, view, send, website } = world;
    try {
      expect((await product("/product/membership", { spaceId, operation: "grant-agent", subjectId: AGENT }, owner)).status).toBe(200);
      const delegated = await control("delegate", { subjectId: AGENT });
      const epoch = delegated.body.epoch as number;
      const task = await send(agent, "task.create", { name: "Book the 9am train" }, { expectedEpoch: epoch });
      const taskId = task.body.result.task.id as string;
      const page = (await send(agent, "pages.create", { url: website.url.href }, { expectedEpoch: epoch, taskId })).body.result.page as PageSummary;
      await Bun.sleep(500);
      const secret = "4111 1111 1111 1111";
      const filled = await send(agent, "page.fill", {
        selector: { kind: "css", value: "#name" }, value: secret, presentation: { targetName: "Passenger name" }
      }, { expectedEpoch: epoch, taskId, pageId: page.pageId });
      expect(filled.body.status).toBe("applied");
      const afterFill = await view();
      expect(afterFill).toMatchObject({ taskName: "Book the 9am train", action: { kind: "type", label: "Typing in Passenger name" } });
      expect(JSON.stringify(afterFill)).not.toContain(secret);
      const clicked = await send(agent, "page.click", {
        selector: { kind: "css", value: "#pay" }, presentation: { targetName: "Pay" }
      }, { expectedEpoch: epoch, taskId, pageId: page.pageId });
      expect(clicked.body.status).toBe("applied");
      expect((await view()).action).toMatchObject({ kind: "click", label: "Clicking Pay", outcome: "applied" });
    } finally {
      await world.stop();
    }
  }, 120_000);

  test("operator endpoint, real refs and typing: a person's takeover and the resume that follows cost one snapshot", async () => {
    const world = await startProductPlane();
    const { plane, owner, spaceId, control, send, website } = world;
    try {
      // The operator token acts as the Space's owner, who holds the lease as a person: no agent session, so no
      // control view. The owner's Take over pauses the task and moves the epoch; resuming the task is the hand back.
      const authorizedFetch = (url: string | URL, init: RequestInit = {}) => fetch(url, {
        ...init, headers: { ...(init.headers as Record<string, string> | undefined), authorization: "Bearer " + plane.authToken }
      });
      const session = new McpSession({ controlPlane: new ControlPlane(plane.commandUrl, authorizedFetch), authorizedFetch });
      const created = await session.createTask({ name: "Book the 9am train" });
      const opened = await session.openPage({ url: world.website.url.href });
      await session.waitFor({ selector: "#pay" });
      const first = await session.snapshot({});
      const ref = (snap: typeof first, role: string, name: string) => snap.elements.find((element) => element.role === role && element.name === name)!.ref;
      await session.type({ ref: ref(first, "textbox", "Passenger name"), text: "A. Traveller" });
      expect((await session.controlStatus({})).phase).toBeUndefined();

      expect((await control("takeover")).status).toBe(200);
      const epoch = (await world.lease()).epoch;
      await expect(session.click({ ref: ref(first, "button", "Pay") })).rejects.toMatchObject({ code: "PERSON_IN_CONTROL" });
      const person = await send(owner, "page.click", { selector: { kind: "css", value: "#veg" } }, { pageId: opened.pageId, expectedEpoch: epoch });
      expect(person.body.status).toBe("applied");
      // The person hands back by resuming the task (at the new epoch).
      const personSpace = new SpaceHandle(new CloudChromeClient(new HttpCommandTransport({
        endpoint: plane.commandUrl.href, fetch: (url, init) => authorizedFetch(url, init as RequestInit)
      })), spaceId, epoch, plane.runtimeGeneration);
      expect((await personSpace.task(created.taskId).resume()).status).toBe("applied");

      // The session notices that the epoch moved: refs are void and the next page tool has to be a snapshot.
      await expect(session.click({ ref: ref(first, "button", "Pay") })).rejects.toMatchObject({ code: "SNAPSHOT_REQUIRED", currentEpoch: epoch });
      await expect(session.type({ ref: ref(first, "textbox", "Passenger name"), text: "x" })).rejects.toMatchObject({ code: "SNAPSHOT_REQUIRED" });
      const second = await session.snapshot({});
      expect(second.text).toContain("Vegetarian meal");
      expect(second.elements.find((element) => element.name === "Vegetarian meal")).toMatchObject({ checked: true });
      await session.click({ ref: ref(second, "button", "Pay") });
      const listed = (await send(owner, "pages.list", {})).body.result.pages as PageSummary[];
      expect(listed.find((entry) => entry.pageId === opened.pageId)!.title).toContain("seat=-|veg=true|name=A. Traveller|paid=yes");
      expect(website).toBeTruthy();
    } finally {
      await world.stop();
    }
  }, 120_000);
});

describe.skipIf(browserBinary === undefined)("task name and action labels on the operator endpoint", () => {
  let harness: McpHarness;
  let site: McpTestSite;
  beforeAll(async () => {
    site = startMcpTestSite();
    harness = await startMcpHarness({ browser: browserBinary! });
  }, 60_000);
  afterAll(async () => { await harness.stop(); await site.stop(); });

  test("task_create's name is stored, and clicks and typing carry the element's own name, never the typed text", async () => {
    const sent: CommandEnvelope[] = [];
    const authorizedFetch = async (url: string | URL, init: RequestInit = {}) => {
      if (typeof init.body === "string" && init.body.startsWith("{")) {
        const command = JSON.parse(init.body) as CommandEnvelope;
        if (typeof command.method === "string") sent.push(command);
      }
      return fetch(url, { ...init, headers: { ...(init.headers as Record<string, string> | undefined), authorization: "Bearer " + harness.plane.authToken } });
    };
    const session = new McpSession({ controlPlane: new ControlPlane(harness.plane.commandUrl, authorizedFetch), authorizedFetch });
    const created = await session.createTask({ name: "Register for the meetup" });
    expect(created.name).toBe("Register for the meetup");
    const tasks = await harness.person.listTasks();
    expect((tasks.result as { tasks: Array<{ id: string; name?: string }> }).tasks.find((task) => task.id === created.taskId)?.name)
      .toBe("Register for the meetup");

    await session.openPage({ url: site.origin + "/form" });
    await session.waitFor({ text: "Register for the meetup" });
    const snapshot = await session.snapshot({});
    const ref = (role: string, name: string) => snapshot.elements.find((element) => element.role === role && element.name === name)!.ref;
    const secret = "correct horse battery staple";
    await session.type({ ref: ref("textbox", "First name"), text: secret });
    await session.click({ ref: ref("button", "Register") });
    await session.click({ selector: "#terms" });

    const fill = sent.find((command) => command.method === "page.fill")!;
    const click = sent.filter((command) => command.method === "page.click");
    expect((fill.params as any).presentation).toEqual({ targetName: "First name" });
    expect((click[0]!.params as any).presentation).toEqual({ targetName: "Register" });
    // A selector has no accessible name the session knows: no label rather than a guess.
    expect((click[1]!.params as any)).not.toHaveProperty("presentation");
    for (const command of sent) {
      expect(JSON.stringify((command.params as any)?.presentation ?? {})).not.toContain(secret);
      const label = (command.params as any)?.presentation?.targetName;
      if (label !== undefined) expect(label.length).toBeLessThanOrEqual(60);
    }
    await session.stopTask({ outcome: "cancel" });
  }, 90_000);

  test("text typed earlier never comes back in an action label, even when the page echoes it into the field's name", async () => {
    // Floating labels, live counters and validation messages wired in with aria-labelledby or a span inside a wrapping
    // label make the field's accessible name contain what was typed. The next snapshot then carries the typed text.
    const page = `<!doctype html><meta charset=utf-8><title>echo</title>
<span id=mirror></span>
<input id=card aria-labelledby="lbl mirror"><span id=lbl>Card</span>
<label>Notes <span class=echo></span><input id=notes></label>
<script>
document.getElementById('card').addEventListener('input', e => { document.getElementById('mirror').textContent = e.target.value; });
document.getElementById('notes').addEventListener('input', e => { document.querySelector('.echo').textContent = e.target.value; });
</script>`;
    const echo = Bun.serve({ hostname: "127.0.0.1", port: 0, fetch: () => new Response(page, { headers: { "content-type": "text/html" } }) });
    const sent: CommandEnvelope[] = [];
    const authorizedFetch = async (url: string | URL, init: RequestInit = {}) => {
      if (typeof init.body === "string" && init.body.startsWith("{")) {
        const command = JSON.parse(init.body) as CommandEnvelope;
        if (typeof command.method === "string") sent.push(command);
      }
      return fetch(url, { ...init, headers: { ...(init.headers as Record<string, string> | undefined), authorization: "Bearer " + harness.plane.authToken } });
    };
    const session = new McpSession({ controlPlane: new ControlPlane(harness.plane.commandUrl, authorizedFetch), authorizedFetch });
    try {
      await session.createTask({ name: "Echoing form" });
      await session.openPage({ url: echo.url.href });
      await session.waitFor({ selector: "#card" });
      const first = await session.snapshot({});
      const textbox = (snapshot: typeof first, name: string) =>
        snapshot.elements.find((element) => element.role === "textbox" && element.name.startsWith(name))!.ref;
      const one = "SECRET-ONE-1234";
      const two = "SECRET-TWO-5678";
      await session.type({ ref: textbox(first, "Card"), text: one });
      await session.type({ ref: textbox(first, "Notes"), text: two });
      // The new snapshot shows the echo in both names (the leak this test is about), so the refs are found by prefix.
      const second = await session.snapshot({});
      expect(second.elements.map((element) => element.name).join("|")).toContain(one);
      await session.type({ ref: textbox(second, "Card"), text: "again" });
      await session.type({ ref: textbox(second, "Notes"), text: "again" });
      const fills = sent.filter((command) => command.method === "page.fill");
      expect(fills).toHaveLength(4);
      for (const command of sent) {
        const presentation = JSON.stringify((command.params as any)?.presentation ?? {});
        expect(presentation).not.toContain(one);
        expect(presentation).not.toContain(two);
        expect(describeAction(command).label).not.toContain("SECRET");
      }
      // A name that holds typed text is dropped, not trimmed: the action carries no label at all.
      expect(fills[2]!.params as any).not.toHaveProperty("presentation");
      expect(fills[3]!.params as any).not.toHaveProperty("presentation");
      await session.stopTask({ outcome: "cancel" });
    } finally {
      echo.stop(true);
    }
  }, 90_000);

  test("a long text echoed into the field's name (cut by the snapshot) never comes back in an action label", async () => {
    const page = `<!doctype html><meta charset=utf-8><title>echo</title>
<label>Notes <span class=echo></span><input id=notes></label>
<script>
document.getElementById('notes').addEventListener('input', e => { document.querySelector('.echo').textContent = e.target.value; });
</script>`;
    const echo = Bun.serve({ hostname: "127.0.0.1", port: 0, fetch: () => new Response(page, { headers: { "content-type": "text/html" } }) });
    const sent: CommandEnvelope[] = [];
    const authorizedFetch = async (url: string | URL, init: RequestInit = {}) => {
      if (typeof init.body === "string" && init.body.startsWith("{")) {
        const command = JSON.parse(init.body) as CommandEnvelope;
        if (typeof command.method === "string") sent.push(command);
      }
      return fetch(url, { ...init, headers: { ...(init.headers as Record<string, string> | undefined), authorization: "Bearer " + harness.plane.authToken } });
    };
    const session = new McpSession({ controlPlane: new ControlPlane(harness.plane.commandUrl, authorizedFetch), authorizedFetch });
    try {
      await session.createTask({ name: "Long echo" });
      await session.openPage({ url: echo.url.href });
      await session.waitFor({ selector: "#notes" });
      const first = await session.snapshot({});
      const note = "My private note: the patient has condition X and lives at 12 Example Street. ".repeat(5);
      await session.type({ ref: first.elements.find((element) => element.role === "textbox")!.ref, text: note });
      const second = await session.snapshot({});
      const field = second.elements.find((element) => element.role === "textbox")!;
      expect(field.name.length).toBeLessThanOrEqual(256);
      expect(field.name).toContain("My private note");
      await session.type({ ref: field.ref, text: "again" });
      for (const command of sent) {
        expect(JSON.stringify((command.params as any)?.presentation ?? {})).not.toContain("private note");
        expect(describeAction(command).label).not.toContain("private note");
      }
      await session.stopTask({ outcome: "cancel" });
    } finally {
      echo.stop(true);
    }
  }, 90_000);
});
