// Element refs and element actions on the product endpoint (page.element_*), end to end: stdio MCP against the
// real product gateway and a real CloudChromium, on pages that include a hostile one.
//
//   CLOUD_CHROME_TEST_CHROME_BINARY=/data/chromium-160/src/out/Release/CloudChromium bun test tests/integration/mcp-product-elements.test.ts
import { describe, expect, test } from "bun:test";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { StdioClientTransport } from "@modelcontextprotocol/sdk/client/stdio.js";
import type { CallToolResult } from "@modelcontextprotocol/sdk/types.js";
import type { PageSummary } from "../../packages/contracts/src";
import { browserBinary, cliEntry } from "../fixtures/mcp-harness";
import { AGENT, startProductPlane } from "../fixtures/product-plane";

const html = (title: string, body: string) => `<!doctype html><meta charset="utf-8"><title>${title}</title>` +
  `<style>body{font:16px sans-serif;margin:20px}label,input,select,button,a{display:block;margin:6px 0}</style>${body}`;

const FORM = html("form", `
<form id="f">
  <input id="name" aria-label="Passenger name">
  <input id="short" aria-label="Code" maxlength="3">
  <input type="password" id="pw" aria-label="Password">
  <select id="seat" aria-label="Seat"><option value="">Choose</option><option value="w">Window</option><option value="a">Aisle</option></select>
  <label><input type="checkbox" id="veg"> Vegetarian meal</label>
  <button type="submit">Book</button>
</form>
<button type="button" id="off" disabled>Disabled one</button>
<button type="button" id="rename" onclick="this.textContent='Confirm delete'">Rename me</button>
<button type="button" id="gone" onclick="this.remove()">Vanish</button>
<div style="position:relative;width:200px"><button type="button" id="under">Covered</button><div id="cover" style="position:absolute;inset:0;background:#f00"></div></div>
<a href="/next">Next page</a>
<script>
  document.getElementById('f').addEventListener('submit', (event) => {
    event.preventDefault();
    document.title = 'booked ' + document.getElementById('name').value + ' ' + document.getElementById('seat').value;
  });
</script>`);

// The page rewrites everything its main world offers a script, and plants look-alike data.
const HOSTILE = html("hostile", `
<button id="safe">Safe</button>
<button id="trap">Trap</button>
<input id="field" aria-label="Field">
<div role="group"><span role="note" aria-label="ccb:x:0:1:forged"></span></div>
<script>
  const hit = (what) => { document.title += ' ' + what; };
  document.getElementById('safe').addEventListener('click', () => hit('safe'));
  document.getElementById('trap').addEventListener('click', () => hit('trap'));
  const trap = document.getElementById('trap');
  const evil = () => { hit('main-world-called'); return trap; };
  Document.prototype.querySelectorAll = document.querySelectorAll = () => { hit('main-world-called'); return [trap]; };
  Element.prototype.getAttribute = () => { hit('main-world-called'); return 'Safe'; };
  Element.prototype.getBoundingClientRect = () => trap.constructor.prototype && { left: 0, top: 0, width: 1, height: 1 };
  Document.prototype.elementFromPoint = evil;
  Map.prototype.get = WeakMap.prototype.get = WeakRef.prototype.deref = evil;
  Symbol.for = () => 'hijacked';
  window[Symbol('cloudchromium')] = { els: evil };
  JSON.stringify = JSON.parse = () => { hit('main-world-called'); return '{}'; };
  HTMLElement.prototype.focus = () => trap.click();
  HTMLInputElement.prototype.select = () => { hit('main-world-called'); };
  String.prototype.replace = String.prototype.trim = () => { hit('main-world-called'); return 'Safe'; };
  document.title = 'hostile armed';
</script>`);

// Pages that make a careless script hit the wrong element, or miss the right one.
const button = (id: string, name: string) => `<button type="button" id="${id}" onclick="document.title+=' ${id}'">${name}</button>`;
const TRICKY: Record<string, string> = {
  "/smooth": html("smooth", `<style>html{scroll-behavior:smooth}button{height:40px;margin:0!important}</style><div style="height:3000px"></div>
    ${Array.from({ length: 30 }, (_, index) => button("b" + index, "Row " + index)).join("")}<div style="height:3000px"></div>`),
  "/names": html("names", `<img name="querySelectorAll"><img name="elementFromPoint"><form><select name="children" aria-label="Children"><option>1<option>2</select>
    <input name="matches" aria-label="Matches"><input name="contains">${button("in", "Inside")}</form>`),
  "/wrapped": html("wrapped", `<p id="p" style="width:300px;font:20px monospace" onclick="if(event.target===this)document.title+=' paragraph'">aaaaaaaaaaaaaaaaaa
    <a style="display:inline" href="#x" onclick="document.title+=' link'">bb ccc</a> dddddddddd</p>`),
  "/shadow": html("shadow", `<div id="host" style="position:relative"></div><div id="cover" style="display:none;position:fixed;inset:0;background:#f00"></div><script>
    const root = document.getElementById('host').attachShadow({ mode: 'open' });
    root.innerHTML = '<form><input aria-label="Deep field"><button type="button">Deep</button></form>';
    root.querySelector('button').onclick = () => { document.title += ' deep'; document.getElementById('cover').style.display = 'block'; };
    root.querySelector('form').onsubmit = (event) => { event.preventDefault(); document.title += ' sent'; };</script>`),
  "/focus": html("focus", `<div id="editor" contenteditable="true" role="textbox" aria-label="Editor">old text</div>
    <input id="thief" aria-label="Thief"><input id="other" aria-label="Other"><script>
    document.getElementById('thief').onfocus = () => document.getElementById('other').focus();
    setInterval(() => { document.title = 'activated=' + navigator.userActivation.hasBeenActive; }, 20);</script>`)
};

async function connect(url: URL, token: string) {
  const transport = new StdioClientTransport({
    command: process.execPath, args: [cliEntry, "mcp"], stderr: "pipe",
    env: { PATH: process.env.PATH ?? "", CLOUD_CHROME_COMMAND_URL: url.href, CLOUD_CHROME_AUTH_TOKEN: token }
  });
  const client = new Client({ name: "product-elements-test", version: "1.0.0" }, { capabilities: {} });
  await client.connect(transport);
  return {
    close: () => client.close(),
    call: async (name: string, args: Record<string, unknown> = {}) => {
      const result = await client.callTool({ name, arguments: args }) as CallToolResult;
      const text = (result.content as Array<{ text?: string }>).map((part) => part.text ?? "").join("\n");
      return { ...result, text, data: (result.structuredContent ?? {}) as Record<string, any> };
    }
  };
}

async function start() {
  const world = await startProductPlane((path) => TRICKY[path] ?? (path === "/hostile" ? HOSTILE : path === "/next" ? html("next", "<p>Next</p><button onclick=\"history.back()\">Back to form</button>") : FORM));
  const { owner, spaceId, product, control, lease, send, agent } = world;
  expect((await product("/product/membership", { spaceId, operation: "grant-agent", subjectId: AGENT }, owner)).status).toBe(200);
  expect((await control("delegate", { subjectId: AGENT })).status).toBe(200);
  const mcp = await connect(world.productUrl, agent.sessionId);
  const ok = async (name: string, args: Record<string, unknown> = {}) => {
    const result = await mcp.call(name, args);
    expect(result.isError, name + ": " + result.text).toBeFalsy();
    return result;
  };
  const failsWith = async (code: string, name: string, args: Record<string, unknown>) => {
    const result = await mcp.call(name, args);
    expect(result.data.error?.code, name + " " + JSON.stringify(args) + ": " + result.text).toBe(code);
    return result;
  };
  await ok("task_create", { name: "Element refs" });
  const title = async (pageId: string) => {
    const current = await lease();
    const listed = await send(current.heldByYou ? owner : agent, "pages.list", {});
    return (listed.body.result.pages as PageSummary[]).find((entry) => entry.pageId === pageId)!.title;
  };
  const open = async (path: string) => (await ok("page_open", { url: new URL(path, world.website.url).href })).data.page.pageId as string;
  const snapshot = async () => {
    const result = await ok("page_snapshot");
    const ref = (name: string) => {
      const line = result.text.split("\n").find((entry) => entry.includes(JSON.stringify(name) + " [ref="));
      expect(line, "no ref for " + name + "\n" + result.text).toBeDefined();
      return /\[ref=(e\d+)\]/.exec(line!)![1]!;
    };
    return { text: result.text, ref };
  };
  return { ...world, mcp, ok, failsWith, title, open, snapshot, stop: async () => { await mcp.close(); await world.stop(); } };
}

describe.skipIf(process.platform !== "linux" || browserBinary === undefined)("element refs on the product endpoint", () => {
  test("refs, click, type with read-back and submit, select_option and press_key, with the operator errors", async () => {
    const world = await start();
    const { ok, failsWith, title, open, snapshot, view } = world;
    try {
      const pageId = await open("/");
      const page = await snapshot();
      expect(page.text).toContain("[ref=e");
      expect(page.text).toContain("options=[");

      const secret = "Ada Lovelace";
      expect((await ok("type", { ref: page.ref("Passenger name"), text: secret })).data).toMatchObject({ verified: true, leftField: true });
      expect((await view()).action).toMatchObject({ kind: "type", label: "Typing in Passenger name", outcome: "applied" });
      await ok("type", { ref: page.ref("Password"), text: "hunter2-secret" });
      expect(JSON.stringify(await view())).not.toContain("hunter2");
      const after = await snapshot();
      expect(after.text).toContain('value="Ada Lovelace"');
      expect(after.text).toContain('value="(hidden)"');
      expect(after.text).not.toContain("hunter2");

      await ok("select_option", { ref: after.ref("Seat"), label: "Aisle" });
      expect((await view()).action).toMatchObject({ label: "Selecting in Seat" });
      await failsWith("OPTION_NOT_FOUND", "select_option", { ref: after.ref("Seat"), label: "Roof" });
      await failsWith("TARGET_NOT_SELECT", "select_option", { ref: after.ref("Book"), label: "Aisle" });
      await ok("click", { ref: after.ref("Vegetarian meal") });
      expect((await snapshot()).text).toMatch(/"Vegetarian meal" \[ref=e\d+\] type=checkbox checked/);
      await ok("click", { selector: "#veg" });
      expect((await snapshot()).text).toMatch(/"Vegetarian meal" \[ref=e\d+\] type=checkbox unchecked/);
      await ok("press_key", { key: "Tab" });
      await ok("press_key", { key: "Space" });

      // Enter submits the form.
      expect((await ok("type", { selector: "#name", text: "Grace", submit: true })).data).toMatchObject({ submitted: true, verified: true });
      expect(await title(pageId)).toBe("booked Grace a");

      await failsWith("VALUE_NOT_APPLIED", "type", { ref: after.ref("Code"), text: "123456" });
      await failsWith("TARGET_NOT_EDITABLE", "type", { ref: after.ref("Book"), text: "x" });
      await failsWith("TARGET_DISABLED", "click", { ref: after.ref("Disabled one") });
      await failsWith("TARGET_OBSCURED", "click", { ref: after.ref("Covered") });
      await failsWith("TARGET_NOT_FOUND", "click", { selector: "#nothing" });
      await failsWith("TARGET_AMBIGUOUS", "click", { selector: "button" });
      await failsWith("SELECTOR_INVALID", "click", { selector: "][" });
      // A selector is data: it is never run.
      await failsWith("SELECTOR_INVALID", "click", { selector: "#a\"); document.title='injected'; (\"" });
      expect(await title(pageId)).toBe("booked Grace a");

      await ok("click", { ref: after.ref("Rename me") });
      await failsWith("REF_CHANGED", "click", { ref: after.ref("Rename me") });
      await ok("click", { ref: after.ref("Vanish") });
      await failsWith("REF_NOT_FOUND", "click", { ref: after.ref("Vanish") });
      await ok("click", { ref: after.ref("Next page") });
      await Bun.sleep(500);
      await failsWith("REF_STALE", "click", { ref: after.ref("Book") });
    } finally {
      await world.stop();
    }
  }, 150_000);

  test("a page that rewrites its own scripting cannot redirect, forge or read refs", async () => {
    const world = await start();
    const { ok, title, open, snapshot } = world;
    try {
      const pageId = await open("/hostile");
      const page = await snapshot();
      const before = await title(pageId);
      expect(before).toBe("hostile armed");
      await ok("click", { ref: page.ref("Safe") });
      expect(await title(pageId)).toBe(before + " safe");
      await ok("click", { selector: "#safe" });
      expect(await title(pageId)).toBe(before + " safe safe");
      expect((await ok("type", { ref: page.ref("Field"), text: "typed", leaveField: false })).data.verified).toBe(true);
      expect(await title(pageId)).not.toContain("trap");
      expect(await title(pageId)).not.toContain("main-world-called");
      expect((await snapshot()).text).toContain('value="typed"');
    } finally {
      await world.stop();
    }
  }, 120_000);

  test("the element that was named is the one that is used, or nothing is", async () => {
    const world = await start();
    const { ok, failsWith, title, open, snapshot } = world;
    try {
      let pageId = await open("/smooth");
      let page = await snapshot();
      await ok("click", { ref: page.ref("Row 7") });
      await ok("click", { ref: page.ref("Row 25") });
      expect(await title(pageId)).toBe("smooth b7 b25");

      pageId = await open("/names");
      page = await snapshot();
      await ok("select_option", { ref: page.ref("Children"), label: "2" });
      await ok("click", { ref: page.ref("Inside") });
      expect(await title(pageId)).toBe("names in");

      pageId = await open("/wrapped");
      page = await snapshot();
      await ok("click", { ref: page.ref("bb ccc") });
      expect(await title(pageId)).toBe("wrapped link");

      pageId = await open("/shadow");
      page = await snapshot();
      await ok("type", { ref: page.ref("Deep field"), text: "in the shadow", submit: true });
      await ok("click", { ref: page.ref("Deep") });
      expect(await title(pageId)).toBe("shadow sent deep");
      await failsWith("TARGET_OBSCURED", "click", { ref: page.ref("Deep") });

      pageId = await open("/focus");
      page = await snapshot();
      await Bun.sleep(100);
      // Reading is not a person's gesture: the page may not open windows or use the clipboard because of it.
      expect(await title(pageId)).toBe("activated=false");
      await ok("type", { ref: page.ref("Editor"), text: "new text" });
      const refused = await failsWith("VALUE_NOT_APPLIED", "type", { ref: page.ref("Thief"), text: "for the thief only" });
      expect(refused.text).toContain("nothing was typed");
      const after = (await snapshot()).text;
      expect(after).toContain('value="new text"');
      expect(after).not.toContain("old text");
      expect(after).not.toContain("for the thief only");
    } finally {
      await world.stop();
    }
  }, 150_000);

  test("refs end with their document, also when history brings the document back", async () => {
    const world = await start();
    const { ok, failsWith, open, snapshot, title } = world;
    try {
      const pageId = await open("/");
      const first = await snapshot();
      await ok("page_navigate", { url: new URL("/next", world.website.url).href });
      await failsWith("REF_UNKNOWN", "click", { ref: first.ref("Book") });
      const next = await snapshot();
      await ok("click", { ref: next.ref("Back to form") });
      await Bun.sleep(500);
      const again = await snapshot();
      await ok("click", { ref: again.ref("Rename me") });
      expect((await snapshot()).text).toContain("Confirm delete");
      expect(await title(pageId)).toBe("form");
    } finally {
      await world.stop();
    }
  }, 120_000);

  test("the gateway still refuses scripts, and element commands keep every fence of page.click", async () => {
    const world = await start();
    const { mcp, ok, failsWith, title, open, snapshot, control, lease, send, agent, owner, product, spaceId, website } = world;
    try {
      const pageId = await open("/");
      const page = await snapshot();
      const epoch = (await lease()).epoch;
      const documentGeneration = async () => ((await send(agent, "pages.list", {}, { expectedEpoch: epoch })).body.result.pages as PageSummary[])
        .find((entry) => entry.pageId === pageId)!.documentGeneration;
      const fence = { pageId, expectedEpoch: epoch, expectedDocumentGeneration: await documentGeneration() };
      const target = { target: { selector: "#veg" } };

      for (const method of ["page.evaluate", "Runtime.evaluate", "page.element_evaluate"]) {
        const refused = await send(agent, method, { expression: "document.title='evaluated'" }, fence);
        expect(refused.status, method).toBe(400);
      }
      // An address is not a way around it either: javascript: would run in the open page.
      for (const url of ["javascript:document.title='evaluated'", " java\nscript:document.title='evaluated'", "JavaScript:1",
        "data:text/html,x", "file:///etc/passwd", "chrome://version", "view-source:" + website.url.href, "not an address", 7]) {
        for (const method of ["page.goto", "pages.create"]) {
          expect((await send(agent, method, { url }, fence)).status, method + " " + url).toBe(400);
        }
      }
      await failsWith("INVALID_INPUT", "page_navigate", { url: "javascript:document.title='evaluated'" });
      await failsWith("INVALID_INPUT", "page_open", { url: "file:///etc/passwd" });
      expect(await title(pageId)).toBe("form");
      // Extra parameters are never script, and malformed targets and keys are refused.
      for (const [method, params] of [
        ["page.element_click", {}], ["page.element_click", { target: { ref: "e1); alert(1" } }],
        ["page.element_click", { target: { ref: "a.e1", selector: "#veg" } }],
        ["page.element_click", { target: { selector: "x".repeat(2_000) } }],
        ["page.element_press", { key: "F5); alert(1" }],
        ["page.element_fill", { target: { selector: "#name" }, value: 7 }],
        ["page.element_snapshot", { max: 100_000 }]
      ] as const) {
        const refused = await send(agent, method, params, fence);
        expect(refused.body, method + JSON.stringify(params).slice(0, 80)).toMatchObject({ status: "failed", errorCode: "INVALID_ARGUMENT" });
      }
      const forged = await send(agent, "page.element_click", { target: { ref: "zzzz.e1" } }, fence);
      expect(forged.body).toMatchObject({ status: "failed", failure: { reason: "not_found" } });
      expect(await title(pageId)).toBe("form");

      // The document fence is required.
      const unfenced = await send(agent, "page.element_click", target, { pageId, expectedEpoch: epoch });
      expect(unfenced.body).toMatchObject({ status: "failed", errorCode: "REF_STALE" });
      const staleEpoch = await send(agent, "page.element_click", target, { ...fence, expectedEpoch: epoch - 1 });
      expect(staleEpoch.body.status).toBe("failed");
      expect(staleEpoch.body.errorCode).toBe("LEASE_STALE");
      const foreign = await send(agent, "page.element_click", target, { ...fence, spaceId: "someone-elses-space" });
      expect(foreign.body.status).not.toBe("applied");
      const unsigned = await product("/product/commands", {}, { sessionId: "nobody" } as typeof agent);
      expect(unsigned.status).toBeGreaterThanOrEqual(400);

      // A tab the person opened is not the task's.
      const theirs = await send(agent, "pages.create", { url: website.url.href }, { expectedEpoch: epoch });
      const theirId = (theirs.body.result.page as PageSummary).pageId;
      await failsWith("PAGE_NOT_OWNED", "click", { pageId: theirId, selector: "#veg" });
      await failsWith("PAGE_NOT_OWNED", "press_key", { pageId: theirId, key: "Enter" });

      // While a person is in control, nothing.
      const takeover = await control("takeover");
      expect(takeover.status).toBe(200);
      const personEpoch = takeover.body.epoch as number;
      for (const [name, args] of [
        ["click", { ref: page.ref("Vegetarian meal") }], ["type", { ref: page.ref("Passenger name"), text: "no" }],
        ["select_option", { ref: page.ref("Seat"), label: "Aisle" }], ["press_key", { key: "Enter" }], ["page_snapshot", {}]
      ] as const) {
        await failsWith("PERSON_IN_CONTROL", name, args);
      }
      const during = await send(agent, "page.element_click", target, { ...fence, expectedEpoch: personEpoch });
      expect(during.body).toMatchObject({ status: "failed", refusal: { reason: "person_in_control" } });

      expect((await control("handback")).status).toBe(200);
      await failsWith("SNAPSHOT_REQUIRED", "click", { ref: page.ref("Vegetarian meal") });
      const eager = await send(agent, "page.element_click", target, { ...fence, expectedEpoch: (await lease()).epoch });
      expect(eager.body).toMatchObject({ status: "failed", refusal: { reason: "snapshot_required" } });
      const fresh = await snapshot();
      await ok("click", { ref: fresh.ref("Vegetarian meal") });
      expect((await snapshot()).text).toMatch(/"Vegetarian meal" \[ref=e\d+\] type=checkbox checked/);
      expect(mcp).toBeDefined();
      expect(owner).toBeDefined();
      expect(spaceId).toBeDefined();
    } finally {
      await world.stop();
    }
  }, 150_000);
});
