// Executor Browse's recent bugs, as tests of the path the MCP tools use (the session over the SDK
// against a loopback control plane and a real CloudChromium page). Skipped without a browser:
// set CLOUD_CHROME_TEST_CHROME_BINARY, or run `bun run test:mcp`.
//   issue 19  https://github.com/UsefulSoftwareCo/executor-browse/issues/19  snapshot refs for click and type
//   issue 15  https://github.com/UsefulSoftwareCo/executor-browse/issues/15  snapshots miss HTML label names
//   issue 14  https://github.com/UsefulSoftwareCo/executor-browse/issues/14  leaving a field must fire onchange
import { afterAll, beforeAll, describe, expect, test } from "bun:test";
import { browserBinary, sessionFor, startMcpHarness, type McpHarness } from "../fixtures/mcp-harness";
import { startMcpTestSite, type McpTestSite } from "../fixtures/mcp-site";
import type { McpSession } from "../../apps/cli/src/mcp/session";
import { McpToolError } from "../../apps/cli/src/mcp/errors";

describe.skipIf(browserBinary === undefined)("Executor Browse regressions", () => {
  let harness: McpHarness;
  let site: McpTestSite;
  let session: McpSession;

  beforeAll(async () => {
    site = startMcpTestSite();
    harness = await startMcpHarness({ browser: browserBinary! });
    session = await sessionFor(harness);
    await session.createTask({});
  }, 60_000);
  afterAll(async () => {
    await session.stopTask({ outcome: "cancel" }).catch(() => undefined);
    await harness.stop();
    await site.stop();
  });

  const open = (path: string) => session.openPage({ url: site.origin + path });
  const refs = async (role: string, name: string) =>
    (await session.snapshot({})).elements.filter((element) => element.role === role && element.name === name).map((element) => element.ref);
  const text = async () => (await session.snapshot({})).text;
  async function failure(promise: Promise<unknown>): Promise<McpToolError> {
    try { await promise; } catch (error) { return error as McpToolError; }
    throw new Error("expected an error");
  }

  describe("issue 19: snapshot references work for clicks and typing", () => {
    test("a field chosen by its label can be typed into by its ref, and so can the button next to it", async () => {
      await open("/two-forms");
      const attendees = await refs("textbox", "Attendee");
      const registers = await refs("button", "Register");
      expect(attendees.length).toBe(2);
      expect(registers.length).toBe(2);
      await session.type({ ref: attendees[1]!, text: "Grace" });
      await session.click({ ref: registers[1]! });
      expect(await text()).toContain("evening:Grace");
      await session.type({ ref: attendees[0]!, text: "Ada" });
      await session.click({ ref: registers[0]! });
      expect(await text()).toContain("morning:Ada");
    }, 60_000);

    test("a ref addresses the same element on that tab even if the controls move", async () => {
      await open("/two-forms");
      const [banner] = await refs("button", "Show banner");
      const [first, second] = await refs("textbox", "Attendee");
      const [, secondRegister] = await refs("button", "Register");
      // The announcement pushes both forms down the page.
      await session.click({ ref: banner! });
      await session.type({ ref: second!, text: "Margaret" });
      await session.type({ ref: first!, text: "Katherine" });
      await session.click({ ref: secondRegister! });
      const after = await text();
      expect(after).toContain("evening:Margaret");
      expect(after).toContain("Announcement: doors open at nine");
      expect(after).toContain('value="Katherine"');
    }, 60_000);

    test("a stale or unrelated ref stops the action and asks for a new snapshot", async () => {
      await open("/two-forms");
      const [remove] = await refs("button", "Remove evening form");
      const [, eveningField] = await refs("textbox", "Attendee");
      const [, eveningRegister] = await refs("button", "Register");
      await session.click({ ref: remove! });
      const gone = await failure(session.click({ ref: eveningRegister! }));
      expect(gone.code).toBe("REF_NOT_FOUND");
      expect(gone.recovery).toContain("page_snapshot");
      expect((await failure(session.type({ ref: eveningField!, text: "x" }))).code).toBe("REF_NOT_FOUND");
      expect(await text()).toContain("nothing yet");

      // A ref nobody ever issued.
      expect((await failure(session.click({ ref: "e999" }))).code).toBe("REF_UNKNOWN");
    }, 60_000);

    test("a ref names its own page, and is dropped when that page navigates or closes", async () => {
      const first = await open("/two-forms");
      const [register] = await refs("button", "Register");
      const second = await open("/change");
      // The ref belongs to the first page even though the second was used last.
      expect((await failure(session.click({ ref: register!, pageId: second.pageId }))).code).toBe("INVALID_INPUT");
      await session.navigate({ pageId: first.pageId, url: site.origin + "/two-forms" });
      const unrelated = await failure(session.click({ ref: register! }));
      expect(unrelated.code).toBe("REF_UNKNOWN");
      expect(unrelated.recovery).toContain("page_snapshot");

      // The same element has the same ref in every snapshot of one document, and a new document starts afresh.
      const [again] = await refs("button", "Register");
      expect((await refs("button", "Register"))[0]).toBe(again);
      await session.closePage({ pageId: first.pageId });
      expect((await failure(session.click({ ref: again! }))).code).toBe("REF_UNKNOWN");
    }, 60_000);

    test("a ref whose element changed meaning is refused", async () => {
      await open("/dynamic");
      const [load] = await refs("button", "Load");
      const [rename] = await refs("button", "Rename the first button");
      // The page renames the button behind the ref: it is no longer what the snapshot showed.
      await session.click({ ref: rename! });
      const error = await failure(session.click({ ref: load! }));
      expect(error.code).toBe("REF_CHANGED");
      expect(error.message).toContain("Something else");
    }, 60_000);

    test("CSS selectors and coordinate clicks keep working", async () => {
      await open("/two-forms");
      await session.click({ selector: "#banner" });
      expect(await text()).toContain("Announcement");
      await open("/coords");
      await session.click({ x: 160, y: 120 });
      expect(await text()).toMatch(/hit at 160,120/);
      expect((await failure(session.click({ x: 10 }))).code).toBe("INVALID_INPUT");
    }, 60_000);
  });

  describe("issue 15: snapshots include form labels", () => {
    test("explicit labels, wrapping labels and aria-label give inputs their names", async () => {
      await open("/labels");
      const snapshot = await session.snapshot({});
      const names = snapshot.elements.filter((element) => element.role === "textbox").map((element) => element.name);
      // The exact markup of the report: expected ["First", "Last", "Email"], got ["", "", "Email"].
      expect(names.slice(0, 3)).toEqual(["First", "Last", "Email"]);
      expect(snapshot.text).toContain('textbox "First"');
      expect(snapshot.text).toContain('textbox "Last"');
      expect(snapshot.text).toContain('textbox "Email"');
    }, 60_000);

    test("names also come from aria-labelledby, placeholders, select labels and checkbox labels", async () => {
      await open("/labels");
      const snapshot = await session.snapshot({});
      const byName = (name: string) => snapshot.elements.find((element) => element.name === name);
      expect(byName("Company")?.role).toBe("textbox");
      expect(byName("Phone number")?.role).toBe("textbox");
      expect(byName("Country")?.role).toBe("combobox");
      expect(byName("Country")?.options?.map((option) => option.label)).toEqual(["Norway", "Peru"]);
      expect(byName("Newsletter")?.role).toBe("checkbox");
    }, 60_000);
  });

  describe("issue 14: leaving a field fires its change event", () => {
    const output = text;

    test("typing and then clicking another control updates what onchange writes", async () => {
      await open("/change");
      await session.type({ selector: "#q", text: "abc", leaveField: false });
      await session.click({ selector: "#go" });
      await session.waitFor({ text: "abc" });
      const after = await output();
      expect(after).toContain('text "abc"');
      expect(after).toContain('text "1"');
    }, 60_000);

    test("typing leaves the field by default, so the change event has fired when type returns", async () => {
      await open("/change");
      const done = await session.type({ selector: "#q", text: "xyz" });
      expect(done.leftField).toBe(true);
      await session.waitFor({ text: "xyz", timeoutMs: 2_000 });
      const after = await output();
      expect(after).toContain('text "xyz"');
      // One edit, one change event: leaving the field again by clicking away does not repeat it.
      await session.click({ selector: "#go" });
      expect(await output()).toContain('text "1"');
    }, 60_000);

    test("pressing Tab leaves the field too", async () => {
      await open("/change");
      await session.type({ selector: "#q", text: "tabbed", leaveField: false });
      await session.pressKey({ key: "Tab" });
      await session.waitFor({ text: "tabbed", timeoutMs: 2_000 });
      expect(await output()).toContain('text "1"');
    }, 60_000);

    test("typing the same value again does not fire a second change event", async () => {
      await open("/change");
      await session.type({ selector: "#q", text: "same" });
      await session.type({ selector: "#q", text: "same" });
      expect(await output()).toContain('text "1"');
    }, 60_000);
  });
});
