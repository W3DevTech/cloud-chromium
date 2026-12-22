import { afterAll, beforeAll, describe, expect, test } from "bun:test";
import type { ViewerInputEvent } from "@cloud-chrome/contracts";
import { html, viewerWorker } from "./fixtures/viewer-v2";

const enabled = process.env.CLOUD_CHROME_TEST_CHROME_BINARY !== undefined;

const PAGE = `<title>input</title>
<style>body{margin:0;height:3000px}
#field{position:absolute;left:20px;top:20px;width:300px;height:40px;font-size:20px}
#link{position:absolute;left:20px;top:100px;width:200px;height:30px;display:block}
#pad{position:absolute;left:20px;top:160px;width:400px;height:200px;background:#ddd}
#ask{position:absolute;left:20px;top:400px;width:200px;height:40px}
#blank{position:absolute;left:300px;top:100px;width:200px;height:30px;display:block}
#text{position:absolute;left:20px;top:460px;font-size:30px}</style>
<input id=field aria-label=field><a id=link href="/next">next</a><a id=blank href="/popup" target=_blank>popup</a>
<div id=pad></div><button id=ask onclick="window.answer = prompt('Name?', 'nobody')">ask</button><div id=text>selectable words</div>
<script>
window.log = [];
for (const type of ['keydown','keyup','input','mousedown','mouseup','click','dblclick','contextmenu','mousemove','wheel'])
  addEventListener(type, (e) => log.push([type, e.key ?? e.data ?? e.button, e.buttons, e.detail, e.target.id]), true);
</script>`;

describe.skipIf(!enabled)("viewer v2 input with real Chromium", () => {
  let world: Awaited<ReturnType<typeof viewerWorker>>;
  let release: () => void = () => {};
  const gate = new Promise<void>((resolve) => { release = resolve; });

  beforeAll(async () => {
    world = await viewerWorker(async (url) => {
      if (url.pathname === "/slow-image") {
        await gate;
        return new Response("", { status: 404 });
      }
      if (url.pathname === "/loading") return html(`<title>loading</title>${PAGE}<img src="/slow-image">`);
      if (url.pathname === "/next") return html("<title>next</title>next");
      if (url.pathname === "/file") {
        return new Response("file", { headers: {
          "content-type": "application/octet-stream", "content-disposition": "attachment; filename=a.bin"
        } });
      }
      if (url.pathname === "/popup") return html("<title>popup</title>popup");
      return html(PAGE);
    });
  }, 40_000);
  afterAll(async () => {
    release();
    await world.stop();
  }, 30_000);

  const WIDTH = 800;
  const HEIGHT = 600;
  const at = (x: number, y: number) => ({ x: x / WIDTH, y: y / HEIGHT });
  const mouse = (action: "move" | "down" | "up", x: number, y: number, extra: Record<string, unknown> = {}) =>
    ({ type: "mouse", action, ...at(x, y), ...(action === "move" ? {} : { button: "left" }), ...extra }) as ViewerInputEvent;
  const click = (x: number, y: number, extra: Record<string, unknown> = {}) =>
    [mouse("down", x, y, extra), mouse("up", x, y, extra)];
  const key = (name: string, code: string, virtualKey: number, extra: Record<string, unknown> = {}) =>
    (["down", "up"] as const).map((action) => ({
      type: "key", action, key: name, code, windowsVirtualKeyCode: virtualKey, ...extra
    }) as ViewerInputEvent);
  const log = async (types: string[]) => (await world.evaluate("log") as unknown[][])
    .filter((entry) => types.includes(entry[0] as string));
  const value = (expression: string) => world.evaluate(expression);
  const eventually = async (read: () => Promise<unknown>, expected: unknown) => {
    const deadline = Date.now() + 8_000;
    let latest: unknown;
    while (Date.now() < deadline) {
      latest = await read();
      if (JSON.stringify(latest) === JSON.stringify(expected)) return;
      await Bun.sleep(40);
    }
    expect(latest).toEqual(expected);
  };
  const open = async (path: string) => {
    await world.first.goto(path);
    await world.first.viewer("page.viewer_resize", { width: WIDTH, height: HEIGHT, deviceScaleFactor: 1 });
    return world.first.until((state) => state.title !== "" && !state.loading && state.viewportRevision > 0);
  };

  test("reports protocol 2 and long polls without holding up another tab", async () => {
    const state = await open("/");
    expect(state).toMatchObject({ viewerProtocol: 2, dialog: null, opened: [], deviceScaleFactor: 1, inputSeq: 0 });
    expect(state.history.entries[state.history.index]!.url).toBe(world.site.url.href);

    const created = await world.post(world.worker.commandUrl, "pages.create", { url: "about:blank" }, undefined);
    const other = world.tab((created.result as { page: { pageId: string } }).page.pageId);
    await world.first.until((value) => !value.loading);
    let settled = await world.first.state();
    let answered = false;
    const started = Date.now();
    let waiting = world.first.state({ sinceRevision: settled.stateRevision, waitMs: 1_000 });
    // With nothing to report it waits the whole time.
    let after = await waiting;
    for (let attempt = 0; attempt < 5 && Date.now() - started < 900; attempt += 1) {
      settled = after;
      after = await world.first.state({ sinceRevision: settled.stateRevision, waitMs: 1_000 });
    }
    settled = after;
    waiting = world.first.state({ sinceRevision: settled.stateRevision, waitMs: 15_000 });
    void waiting.then(() => { answered = true; });
    const otherStarted = Date.now();
    await other.goto("/next");
    await other.viewer("page.viewer_resize", { width: 700, height: 500 });
    expect(Date.now() - otherStarted).toBeLessThan(5_000);
    expect(answered).toBe(false);
    const changedAt = Date.now();
    await value("document.title = 'changed'");
    const changed = await waiting;
    expect(Date.now() - changedAt).toBeLessThan(3_000);
    expect(changed.title).toBe("changed");
    expect(changed.stateRevision).toBeGreaterThan(settled.stateRevision);
    await world.post(world.worker.commandUrl, "page.close", {}, other.pageId);
  }, 60_000);

  test("types with key events and committed text, and refuses a repeated seq", async () => {
    await open("/");
    expect((await world.first.send(click(100, 40))).status).toBe("applied");
    expect((await world.first.send([
      ...key("h", "KeyH", 72, { text: "h" }), ...key("i", "KeyI", 73, { text: "i" }), { type: "text", text: " 世界" }
    ])).status).toBe("applied");
    await eventually(() => value("field.value"), "hi 世界");
    expect((await log(["keydown", "keyup"])).map((entry) => entry.slice(0, 2))).toEqual(
      [["keydown", "h"], ["keyup", "h"], ["keydown", "i"], ["keyup", "i"]]);
    await world.first.until((state) => state.editable);
    await world.first.send([...key("a", "KeyA", 65, { modifiers: 2, commands: ["selectAll"] }),
      ...key("Backspace", "Backspace", 8)]);
    await eventually(() => value("field.value"), "");
    const state = await world.first.state();
    const replay = await world.first.viewer("page.viewer_input",
      { type: "events", seq: state.inputSeq, viewportRevision: state.viewportRevision, events: [] },
      { expectedDocumentGeneration: state.documentGeneration });
    expect(replay).toMatchObject({ status: "failed", errorCode: "INVALID_ARGUMENT" });
  }, 60_000);

  test("hovers, double clicks, right clicks, drags and scrolls", async () => {
    await open("/");
    await world.first.send([mouse("move", 60, 115)]);
    await world.first.until((state) => state.cursor === "pointer" && !state.editable);
    await world.first.send([mouse("move", 100, 40)]);
    await world.first.until((state) => state.cursor === "text");

    await value("log.length = 0");
    await world.first.send([...click(100, 260), ...click(100, 260, { clickCount: 2 })]);
    await eventually(async () => (await log(["dblclick"])).length, 1);
    await world.first.send([mouse("down", 100, 260, { button: "right" }), mouse("up", 100, 260, { button: "right" })]);
    await eventually(async () => (await log(["contextmenu"])).map((entry) => entry[4]), ["pad"]);

    await value("log.length = 0");
    await world.first.send([mouse("down", 40, 200), mouse("move", 120, 220), mouse("move", 200, 250), mouse("up", 200, 250)]);
    // Chromium may merge moves that arrive within one frame, as with a real mouse.
    await eventually(async () => [...new Set((await log(["mousemove"])).map((entry) => entry[2]))], [1]);
    await eventually(async () => (await log(["mouseup"])).map((entry) => entry[2]), [0]);

    // A triple click selects the words.
    await world.first.send([1, 2, 3].flatMap((clickCount) => click(60, 478, { clickCount })));
    await eventually(() => value("getSelection().toString().trim()"), "selectable words");

    await world.first.send([{ type: "wheel", ...at(600, 500), deltaX: 0, deltaY: 400 }]);
    await eventually(() => value("scrollY"), 400);
  }, 60_000);

  test("lets held buttons and keys go after 3 s, on release and on a lease change", async () => {
    await open("/");
    await value("log.length = 0");
    await world.first.send([mouse("down", 100, 260), key("Shift", "ShiftLeft", 16, { modifiers: 8 })[0]!]);
    await Bun.sleep(1_500);
    expect((await log(["mouseup", "keyup"])).length).toBe(0);
    await eventually(async () => (await log(["mouseup", "keyup"])).map((entry) => entry[0]), ["mouseup", "keyup"]);

    await value("log.length = 0");
    await world.first.send([mouse("down", 100, 260)]);
    await world.first.send([{ type: "release" }]);
    await eventually(async () => (await log(["mouseup"])).length, 1);

    await value("log.length = 0");
    await world.first.send([mouse("down", 100, 260)]);
    world.worker.runtimeManager!.releaseViewerInput(world.worker.spaceId, world.worker.epoch + 1);
    await eventually(async () => (await log(["mouseup"])).length, 1);

    // A lease that ended without a successor keeps its epoch.
    await value("log.length = 0");
    await world.first.send([mouse("down", 100, 260)]);
    world.worker.runtimeManager!.releaseViewerInput(world.worker.spaceId);
    await Bun.sleep(500);
    expect((await log(["mouseup"])).length).toBe(1);
  }, 60_000);

  test("accepts input while the committed document loads, and after a same-document URL change", async () => {
    await world.first.goto("/");
    await world.first.viewer("page.viewer_resize", { width: WIDTH, height: HEIGHT });
    const goto = world.first.viewer("page.viewer_navigate",
      { action: "goto", url: new URL("/loading", world.site.url).href });
    expect((await goto).status).toBe("applied");
    await world.first.until((state) => state.loading && state.url.endsWith("/loading"));
    await eventually(() => value("document.getElementById('field') !== null"), true);
    await eventually(async () => {
      await world.first.send([...click(100, 40), { type: "text", text: "x" }]);
      return (await value("field.value") as string).startsWith("x");
    }, true);
    expect((await world.first.state()).loading).toBe(true);

    const before = await world.first.state();
    await value("history.pushState({}, '', '#moved')");
    const stale = await world.first.viewer("page.viewer_input",
      { type: "events", seq: before.inputSeq + 1, viewportRevision: before.viewportRevision, events: click(100, 40) },
      { expectedDocumentGeneration: before.documentGeneration });
    expect(stale.status).toBe("applied");

    // A stale size refuses pointer events but still takes keys.
    const oldSize = { viewportRevision: before.viewportRevision - 1 };
    expect(await world.first.send(click(100, 40), oldSize)).toMatchObject({ errorCode: "REF_STALE" });
    expect((await world.first.send(key("y", "KeyY", 89, { text: "y" }), oldSize)).status).toBe("applied");
    // Stop works while the page loads.
    expect((await world.first.viewer("page.viewer_navigate", { action: "stop" })).status).toBe("applied");
    await world.first.until((state) => !state.loading);
  }, 60_000);

  test("shows a dialog, answers it, and navigates by history entry", async () => {
    const home = await open("/");
    const started = Date.now();
    expect((await world.first.send(click(100, 420))).status).toBe("applied");
    expect(Date.now() - started).toBeLessThan(3_000);
    const asked = await world.first.until((state) => state.dialog !== null);
    expect(asked.dialog).toMatchObject({ kind: "prompt", message: "Name?", defaultPrompt: "nobody" });
    expect((await world.first.viewer("page.viewer_dialog",
      { dialogId: asked.dialog!.dialogId, accept: true, text: "Ada" })).status).toBe("applied");
    await world.first.until((state) => state.dialog === null);
    await eventually(() => value("window.answer"), "Ada");

    await world.first.send(click(60, 115));
    const next = await world.first.until((state) => state.title === "next" && !state.loading);
    expect(next.history.entries.at(-1)!.title).toBe("next");
    const homeEntry = next.history.entries[next.history.index - 1]!;
    expect(homeEntry.url).toBe(home.url);
    expect((await world.first.viewer("page.viewer_navigate", { action: "entry", entryId: homeEntry.id })).status)
      .toBe("applied");
    await world.first.until((state) => state.title === "input" && state.history.index === next.history.index - 1);
    expect(await world.first.viewer("page.viewer_navigate", { action: "entry", entryId: 999_999 }))
      .toMatchObject({ errorCode: "INVALID_ARGUMENT" });
  }, 60_000);

  test("counts the downloads a page starts", async () => {
    await open("/");
    const before = await world.first.state();
    await value("location.href = '/file'");
    const after = await world.first.until((state) => state.downloads === before.downloads + 1);
    expect(after.stateRevision).toBeGreaterThan(before.stateRevision);
    expect(after.url).toBe(before.url);
  }, 60_000);

  test("reports tabs the page opens until they are acknowledged", async () => {
    await open("/");
    const acknowledged: string[] = [];
    const openedBy = async (events: ViewerInputEvent[], path: string, foreground: boolean) => {
      await world.first.send(events);
      const state = await world.first.until((value) => value.opened.length === 1);
      expect(state.opened[0]).toMatchObject({ url: new URL(path, world.site.url).href, foreground });
      expect((await world.first.state()).opened).toHaveLength(1);
      const { openId, pageId } = state.opened[0]!;
      acknowledged.push(pageId);
      expect((await world.first.state({ ackOpenIds: [openId] })).opened).toEqual([]);
      // The new page takes the front of the headless window; return to ours.
      await world.post(world.worker.commandUrl, "page.activate", {}, world.first.pageId);
    };
    await openedBy(click(350, 115), "/popup", true);
    await openedBy(click(60, 115, { modifiers: 2 }), "/next", false);
    await openedBy(click(60, 115, { button: "middle" }), "/next", false);
    await openedBy(click(60, 115, { modifiers: 2 | 8 }), "/next", true);
    // A tab we create ourselves right after such a click is not reported.
    await world.first.send(click(100, 260, { button: "middle" }));
    await world.post(world.worker.commandUrl, "pages.create", { url: new URL("/popup", world.site.url).href }, undefined);
    await Bun.sleep(500);
    expect((await world.first.state()).opened).toEqual([]);
    expect(new Set(acknowledged).size).toBe(4);
  }, 60_000);
});
