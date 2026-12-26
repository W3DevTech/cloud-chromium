// Review defects of the MCP server, on a real CloudChromium page (skipped without CLOUD_CHROME_TEST_CHROME_BINARY;
// `bun run test:mcp` sets it):
//   1. a JavaScript dialog blocked every page tool until a 15 s time-out; there was no way to answer it
//   2. two sessions on one Space acted on each other's pages and erased each other's in-page data
//   3. typing into a page that navigates reported success, a navigating click left refs that failed in
//      a generic way, and the page's console/fetch/XHR were wrapped on first touch
import { afterAll, beforeAll, describe, expect, test } from "bun:test";
import { extractBridge } from "../../apps/cli/src/mcp/bridge";
import { McpToolError } from "../../apps/cli/src/mcp/errors";
import { agentExpression } from "../../apps/cli/src/mcp/page-agent";
import type { McpSession } from "../../apps/cli/src/mcp/session";
import {
  browserBinary, connectMcp, sessionFor, startMcpHarness, type McpHarness
} from "../fixtures/mcp-harness";
import { startMcpTestSite, type McpTestSite } from "../fixtures/mcp-site";

async function failure(promise: Promise<unknown>): Promise<McpToolError> {
  try { await promise; } catch (error) {
    expect(error).toBeInstanceOf(McpToolError);
    return error as McpToolError;
  }
  throw new Error("expected an error but the call succeeded");
}

describe.skipIf(browserBinary === undefined)("MCP review defects, real browser", () => {
  let harness: McpHarness;
  let site: McpTestSite;

  beforeAll(async () => {
    site = startMcpTestSite();
    harness = await startMcpHarness({ browser: browserBinary! });
  }, 60_000);
  afterAll(async () => { await harness.stop(); await site.stop(); });

  async function started(extra: Parameters<typeof sessionFor>[1] = {}): Promise<McpSession> {
    const session = await sessionFor(harness, extra);
    await session.createTask({});
    return session;
  }
  const refOf = async (session: McpSession, role: string, name: string, pageId?: string) => {
    const snap = await session.snapshot(pageId === undefined ? {} : { pageId });
    const found = snap.elements.find((element) => element.role === role && element.name === name);
    if (found === undefined) throw new Error("No " + role + " " + name + " in " + snap.text);
    return found.ref;
  };
  const textOf = async (session: McpSession, pageId?: string) => (await session.snapshot(pageId === undefined ? {} : { pageId })).text;

  describe("1. JavaScript dialogs", () => {
    test("an alert opened by a click is reported at once as DIALOG_OPEN and the dialog tool answers it", async () => {
      const session = await started();
      try {
        const page = await session.openPage({ url: site.origin + "/dialogs" });
        const alertRef = await refOf(session, "button", "Alert");

        const began = Date.now();
        const blocked = await failure(session.click({ ref: alertRef }));
        expect(blocked.code).toBe("DIALOG_OPEN");
        expect(Date.now() - began).toBeLessThan(6_000);
        expect(blocked.message).toContain("Fixture alert");
        expect(blocked.recovery).toContain("dialog");

        // The page is unusable until the dialog is answered, and says so without waiting for a deadline.
        const again = Date.now();
        expect((await failure(session.snapshot({}))).code).toBe("DIALOG_OPEN");
        expect(Date.now() - again).toBeLessThan(3_000);
        // Only that page: what else the Space is asked for does not wait behind it.
        const listing = Date.now();
        expect(JSON.stringify(await session.listPages({}))).toContain(page.pageId);
        expect(Date.now() - listing).toBeLessThan(6_000);

        const answered = await session.dialog({ action: "accept" });
        expect(answered).toMatchObject({ pageId: page.pageId, kind: "alert", action: "accept" });
        expect(await textOf(session)).toContain("alert accepted");
        expect((await failure(session.dialog({ action: "accept" }))).code).toBe("NO_DIALOG");
      } finally {
        await session.stopTask({ outcome: "cancel" }).catch(() => undefined);
      }
    }, 90_000);

    test("confirm is dismissed, prompt is accepted with text, and a dialog that opens later interrupts a wait", async () => {
      const session = await started();
      try {
        await session.openPage({ url: site.origin + "/dialogs" });
        const confirmRef = await refOf(session, "button", "Confirm");
        const promptRef = await refOf(session, "button", "Prompt");
        const laterRef = await refOf(session, "button", "Alert later");

        expect((await failure(session.click({ ref: confirmRef }))).code).toBe("DIALOG_OPEN");
        expect(await session.dialog({ action: "dismiss" })).toMatchObject({ kind: "confirm", action: "dismiss" });
        expect(await textOf(session)).toContain("declined");

        expect((await failure(session.click({ ref: promptRef }))).code).toBe("DIALOG_OPEN");
        expect(await session.dialog({ action: "accept", promptText: "Ada" })).toMatchObject({ kind: "prompt", promptText: "Ada" });
        expect(await textOf(session)).toContain("prompt:Ada");

        await session.click({ ref: laterRef });
        const waiting = Date.now();
        const interrupted = await failure(session.waitFor({ text: "never appears", timeoutMs: 20_000 }));
        expect(interrupted.code).toBe("DIALOG_OPEN");
        expect(interrupted.message).toContain("Late alert");
        expect(Date.now() - waiting).toBeLessThan(8_000);
        await session.dialog({ action: "dismiss" });
        // The interrupted 20 s wait must not keep the browser busy: the next command of any task goes through.
        const next = Date.now();
        await session.snapshot({});
        expect(Date.now() - next).toBeLessThan(5_000);
      } finally {
        await session.stopTask({ outcome: "cancel" }).catch(() => undefined);
      }
    }, 90_000);

    test("through the MCP surface: the dialog tool exists and a blocked click reports DIALOG_OPEN", async () => {
      const mcp = await connectMcp(harness);
      try {
        expect((await mcp.client.listTools()).tools.map((tool) => tool.name)).toContain("dialog");
        await mcp.call("task_create");
        const opened = await mcp.call("page_open", { url: site.origin + "/dialogs" });
        expect(opened.isError, opened.text).toBeFalsy();
        const snapshot = await mcp.call("page_snapshot");
        expect(snapshot.isError, snapshot.text).toBeFalsy();
        const confirmRef = (snapshot.data.elements as Array<{ ref: string; name: string }>).find((element) => element.name === "Confirm")!.ref;
        const clicked = await mcp.call("click", { ref: confirmRef });
        expect(clicked.isError).toBe(true);
        expect(clicked.data.error.code).toBe("DIALOG_OPEN");
        const answered = await mcp.call("dialog", { action: "accept" });
        expect(answered.isError).toBeFalsy();
        expect((await mcp.call("page_snapshot")).text).toContain("confirmed");
        await mcp.call("task_stop", { outcome: "cancel" });
      } finally {
        await mcp.close();
      }
    }, 90_000);
  });

  describe("2. sessions sharing a Space", () => {
    test("a session acts only on pages it opened or adopted, and two sessions on one page keep their own data", async () => {
      const a = await started();
      const b = await started();
      try {
        const page = await a.openPage({ url: site.origin + "/form" });
        const aFirst = await refOf(a, "textbox", "First name");

        // B can see the tab but not act on it.
        const listed = (await b.listPages({})).find((entry) => entry.pageId === page.pageId)!;
        expect(listed.ownedByTask).toBe(false);
        expect((await a.listPages({})).find((entry) => entry.pageId === page.pageId)!.ownedByTask).toBe(true);
        for (const attempt of [
          () => b.snapshot({ pageId: page.pageId }),
          () => b.click({ pageId: page.pageId, selector: "#submit" }),
          () => b.type({ pageId: page.pageId, selector: "#first", text: "intruder" }),
          () => b.navigate({ pageId: page.pageId, url: site.origin + "/blocked" }),
          () => b.pressKey({ pageId: page.pageId, key: "Tab" }),
          () => b.waitFor({ pageId: page.pageId, text: "Register" }),
          () => b.pageErrors({ pageId: page.pageId }),
          () => b.screenshot({ pageId: page.pageId }),
          () => b.closePage({ pageId: page.pageId })
        ]) {
          const refused = await failure(attempt());
          expect(refused.code).toBe("PAGE_NOT_OWNED");
          expect(refused.recovery).toContain("adopt");
        }
        expect((await failure(b.snapshot({}))).code).toBe("NO_PAGE");
        // Nothing of B's reached the page.
        await a.type({ ref: aFirst, text: "Ada" });
        expect(await textOf(a)).toContain('value="Ada"');
        expect(await textOf(a)).not.toContain("intruder");

        // Adopting is explicit. Both sessions then snapshot at the same moment, many times: neither erases the
        // other's refs or data.
        await b.snapshot({ pageId: page.pageId, adopt: true });
        for (let round = 0; round < 6; round += 1) {
          const [fromA, fromB] = await Promise.all([a.snapshot({ pageId: page.pageId }), b.snapshot({ pageId: page.pageId })]);
          for (const snap of [fromA, fromB]) {
            expect(snap.text).not.toContain("refs are unavailable");
            expect(snap.elements.some((element) => element.name === "First name")).toBe(true);
          }
        }
        // B's marks and snapshots did not void A's ref, and each session still types by its own ref.
        await Promise.all([a.type({ ref: aFirst, text: "Grace" }), b.type({ ref: await refOf(b, "textbox", "Last name"), text: "Hopper" })]);
        const final = await textOf(a);
        expect(final).toContain('value="Grace"');
        expect(final).toContain('value="Hopper"');

        // Closing is the owner's (or an adopter's, explicitly) job.
        await b.closePage({ pageId: page.pageId, adopt: true });
        expect((await failure(a.snapshot({}))).code).toBe("UNKNOWN_PAGE");
      } finally {
        await a.stopTask({ outcome: "cancel" }).catch(() => undefined);
        await b.stopTask({ outcome: "cancel" }).catch(() => undefined);
      }
    }, 120_000);

    test("the page script keeps one namespace per task: marks, bridge boxes and logs do not collide", async () => {
      const a = await started();
      try {
        const page = await a.openPage({ url: site.origin + "/errors" });
        const generation = page.documentGeneration;
        const person = harness.person.page(page.pageId, generation);
        const run = async (ns: string, body: Record<string, unknown>) =>
          expect((await person.evaluate(agentExpression({ ns, ...body } as never))).status).toBe("applied");

        // Two tasks write their data bridge into the same page one after the other, then one snapshot reads both.
        await run("nsa", { op: "errors", token: "tokena", clear: false });
        await run("nsb", { op: "errors", token: "tokenb", clear: false });
        await run("nsa", { op: "mark", mark: "ma", purpose: "read", target: { selector: "#trigger" } });
        await run("nsb", { op: "mark", mark: "mb", purpose: "read", target: { selector: "#trigger" } });
        const snapshot = await person.snapshot();
        const nodes = (snapshot.result as { snapshot: { nodes: Array<{ role: string; name?: string; depth?: number }> } }).snapshot.nodes;
        expect(extractBridge<{ logs: unknown[] }>(nodes as never, "tokena").payload?.logs).toBeDefined();
        expect(extractBridge<{ logs: unknown[] }>(nodes as never, "tokenb").payload?.logs).toBeDefined();
        // Both marks are still on the element: B's mark did not clear A's.
        expect((await person.waitFor("css:[data-cc-nsa=\"ma\"]", { timeoutMs: 1000 })).status).toBe("applied");
        expect((await person.waitFor("css:[data-cc-nsb=\"mb\"]", { timeoutMs: 1000 })).status).toBe("applied");
        // Cleaning up one task leaves the other's box and mark alone.
        await run("nsa", { op: "cleanup" });
        expect((await person.waitFor("css:[data-cc-nsb=\"mb\"]", { timeoutMs: 1000 })).status).toBe("applied");
        const after = await person.snapshot();
        const afterNodes = (after.result as { snapshot: { nodes: Array<{ role: string; name?: string; depth?: number }> } }).snapshot.nodes;
        expect(extractBridge<{ logs: unknown[] }>(afterNodes as never, "tokenb").payload?.logs).toBeDefined();
      } finally {
        await a.stopTask({ outcome: "cancel" }).catch(() => undefined);
      }
    }, 90_000);

    test("page errors are collected per task on a shared page", async () => {
      const a = await started();
      const b = await started();
      try {
        const page = await a.openPage({ url: site.origin + "/errors" });
        expect((await a.pageErrors({ pageId: page.pageId })).startedNow).toBe(true);
        await b.snapshot({ pageId: page.pageId, adopt: true });
        expect((await b.pageErrors({ pageId: page.pageId })).startedNow).toBe(true);
        await a.click({ selector: "#trigger" });
        await a.waitFor({ text: "triggered" });
        await Bun.sleep(200);
        // A forgets what it has read; B still has everything.
        const first = await a.pageErrors({ pageId: page.pageId, clear: true });
        expect(first.entries.map((entry) => entry.message).join("\n")).toContain("boom happened");
        expect((await a.pageErrors({ pageId: page.pageId })).entries.map((entry) => entry.message).join("\n")).not.toContain("boom happened");
        const second = await b.pageErrors({ pageId: page.pageId });
        expect(second.startedNow).toBe(false);
        expect(second.entries.map((entry) => entry.message).join("\n")).toContain("boom happened");
      } finally {
        await a.stopTask({ outcome: "cancel" }).catch(() => undefined);
        await b.stopTask({ outcome: "cancel" }).catch(() => undefined);
      }
    }, 90_000);
  });

  describe("3. navigation during an action, and page globals", () => {
    test("typing into a field that clears itself or leaves the page is an error, not a success", async () => {
      const session = await started();
      try {
        await session.openPage({ url: site.origin + "/typing" });
        const snap = await session.snapshot({});
        const ref = (name: string) => snap.elements.find((element) => element.name === name)!.ref;

        const lost = await failure(session.type({ ref: ref("Lossy"), text: "hello" }));
        expect(lost.code).toBe("VALUE_NOT_APPLIED");
        expect(lost.message).toContain("hello".length + " characters typed");

        const moved = await failure(session.type({ ref: ref("Mover"), text: "hello" }));
        expect(moved.code).toBe("NAVIGATED");
        expect(moved.recovery).toContain("page_snapshot");

        // A field that keeps its text still succeeds, with the check reported.
        await session.navigate({ url: site.origin + "/typing" });
        const fresh = await session.snapshot({});
        const typed = await session.type({ ref: fresh.elements.find((element) => element.name === "Fine")!.ref, text: "kept" });
        expect(typed).toMatchObject({ verified: true, navigated: false });
      } finally {
        await session.stopTask({ outcome: "cancel" }).catch(() => undefined);
      }
    }, 90_000);

    test("a click or Enter that navigates voids the old refs with REF_STALE, and Enter in a form is not an error", async () => {
      const session = await started();
      try {
        await session.openPage({ url: site.origin + "/slow-nav" });
        const nav = await refOf(session, "button", "Go slow");
        const other = await refOf(session, "button", "Other");
        await session.click({ ref: nav });
        // The new document is still loading (the server holds it): the old one is going away. Whichever moment
        // this call lands in, it is REF_STALE, never a generic failure.
        const early = await failure(session.click({ ref: other }));
        expect(early.code).toBe("REF_STALE");
        await Bun.sleep(1_800);
        const late = await failure(session.click({ ref: other }));
        expect(late.code).toBe("REF_STALE");
        expect(late.recovery).toContain("page_snapshot");
        expect(await textOf(session)).toContain("arrived slowly");

        await session.navigate({ url: site.origin + "/search" });
        const query = await refOf(session, "textbox", "Query");
        const submitted = await session.type({ ref: query, text: "cloud", submit: true });
        expect(submitted).toMatchObject({ submitted: true, navigated: true });
        await session.waitFor({ text: "Load" });
        expect((await failure(session.type({ ref: query, text: "again" }))).code).toBe("REF_STALE");
      } finally {
        await session.stopTask({ outcome: "cancel" }).catch(() => undefined);
      }
    }, 90_000);

    test("the page's console, fetch and XHR are not wrapped until page_errors is first asked for", async () => {
      const session = await started();
      try {
        await session.openPage({ url: site.origin + "/probe" });
        // Everything a tool normally does to a page: snapshot, type, click, wait.
        const probe = await refOf(session, "button", "Probe");
        await session.waitFor({ text: "not probed" });
        await session.click({ ref: probe });
        const before = await textOf(session);
        expect(before).toContain("console.error=native");
        expect(before).toContain("console.warn=native");
        expect(before).toContain("fetch=native");
        expect(before).toContain("xhr.send=native");

        const first = await session.pageErrors({});
        expect(first.startedNow).toBe(true);
        await session.click({ ref: await refOf(session, "button", "Probe") });
        const after = await textOf(session);
        expect(after).toContain("console.error=wrapped");
        expect(after).toContain("fetch=wrapped");
        expect((await session.pageErrors({})).startedNow).toBe(false);

        // A new document starts clean again.
        await session.navigate({ url: site.origin + "/probe" });
        await session.click({ ref: await refOf(session, "button", "Probe") });
        expect(await textOf(session)).toContain("console.error=native");
      } finally {
        await session.stopTask({ outcome: "cancel" }).catch(() => undefined);
      }
    }, 90_000);
  });
});
