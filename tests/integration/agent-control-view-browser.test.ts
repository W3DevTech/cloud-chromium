// Agent control view, browser side, in a real headed CloudChromium on an X display: the glow, the agent cursor
// and the control bar are drawn by the browser, the person uses the real bar button and the real keyboard
// shortcut (XTest input), and the control plane is the real standalone one over loopback. Two runs:
//
//   local  a local Space: the agent drives the same headed window the person uses; the person types into the
//          page with real mouse and keyboard while in control;
//   cloud  a cloud-style Space: the worker is a headless browser; the person's window is a headed viewer-style
//          page (a scaled replica of the worker page), and the cursor lands on the replica through the
//          viewport size the control plane sends.
//
// Needs a display (run under xvfb-run), scrot and a C compiler for the XTest driver:
//
//   AGENT_CONTROL_VIEW_EVIDENCE=.agents/tasks/2026-12-19/04-agent-control-view/evidence \
//   CLOUD_CHROME_TEST_CHROME_BINARY=/data/chromium-160/src/out/Release/CloudChromium \
//     xvfb-run -a -s '-screen 0 1400x900x24' bun test tests/integration/agent-control-view-browser.test.ts
//
// The browser reads the control plane's address and the person's session from a private file named by
// --cloud-chrome-agent-control-test-config (loopback only), and writes where its buttons and cursor are to
// <that file>.geometry.json, so the harness can click the real buttons.
import { spawn, spawnSync, type ChildProcess } from "node:child_process";
import { chmod, mkdir, mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { expect, test } from "bun:test";
import { DeterministicTestProvider } from "../../packages/identity/src";
import type { ControlView, PageSummary } from "../../packages/contracts/src";
import { createStandaloneControlPlaneAsync } from "../../services/control-plane/src";
import { connectCdp } from "../fixtures/native-cdp";
import { decodePng, countNear, pixelAt } from "../fixtures/png-pixels";
import { compileX11InputDriver, x11Click, x11Hotkey, x11Type } from "../fixtures/x11-input";

const chromePath = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
const evidenceDirectory = process.env.AGENT_CONTROL_VIEW_EVIDENCE;
const hasDisplay = (process.env.DISPLAY ?? "") !== "" && Bun.which("scrot") !== null && Bun.which("cc") !== null;
const ISSUER = "https://issuer.test";
const AGENT = ISSUER + "#agent-view";
const TASK = "Book the 9am train";
const SPACE = "agent-view-space";

/** Phase numbers as the browser writes them (control_view.h: Phase). */
const PHASE = { none: 0, agent: 1, takeoverRequested: 2, clickInFlight: 3, person: 4, handedBack: 5 };

/** The page the agent works on: absolute layout so the person can be told where to click. */
const FORM = `<!doctype html><meta charset="utf-8"><title>form</title>
<style>
  body { margin: 0; font: 16px sans-serif; background: #fff; }
  h1 { position: absolute; left: 80px; top: 20px; margin: 0; font-size: 24px; }
  .box { position: absolute; left: 80px; width: 320px; height: 36px; box-sizing: border-box; font-size: 16px; }
  button { position: absolute; left: 80px; width: 140px; height: 44px; font-size: 16px; }
</style>
<h1>Train booking</h1>
<main id="step1">
  <input class="box" id="name" aria-label="Passenger name" placeholder="Passenger name" style="top: 80px">
  <input class="box" id="email" aria-label="Email" placeholder="Email" style="top: 140px">
  <button id="next" type="button" style="top: 210px">Continue</button>
</main>
<main id="step2" hidden>
  <input class="box" id="seat" aria-label="Seat" placeholder="Seat" style="top: 80px">
  <button id="pay" type="button" style="top: 150px">Pay</button>
</main>
<script>
  const state = () => ['name', 'email', 'seat'].map((id) => id + '=' + document.getElementById(id).value).join('|') +
    '|step=' + (document.getElementById('step2').hidden ? 1 : 2) + '|paid=' + (document.body.dataset.paid ?? 'no');
  document.addEventListener('input', () => { document.title = state(); });
  document.getElementById('next').addEventListener('click', () => {
    document.getElementById('step1').hidden = true; document.getElementById('step2').hidden = false;
    document.title = state();
  });
  document.getElementById('pay').addEventListener('click', () => { document.body.dataset.paid = 'yes'; document.title = state(); });
</script>`;

/** What the person's viewer shows in the cloud-style run: the same page, scaled to the window. */
const REPLICA = `<!doctype html><meta charset="utf-8"><title>Cloud Space viewer</title>
<style>
  html, body { margin: 0; height: 100%; overflow: hidden; background: #e8eaed; font: 16px sans-serif; }
  #stage { position: absolute; left: 0; top: 0; width: 1000px; height: 700px; background: #fff; transform-origin: 0 0; }
  h1 { position: absolute; left: 80px; top: 20px; margin: 0; font-size: 24px; }
  .box { position: absolute; left: 80px; width: 320px; height: 36px; box-sizing: border-box; border: 1px solid #767676;
    padding: 6px; background: #fff; }
  .btn { position: absolute; left: 80px; width: 140px; height: 44px; box-sizing: border-box; border: 1px solid #767676;
    background: #efefef; display: flex; align-items: center; justify-content: center; }
  #paid { position: absolute; left: 80px; top: 230px; font-weight: bold; color: #0a7d36; }
</style>
<div id="stage">
  <h1>Train booking <small style="font-size:12px;color:#5f6368">(live view of the cloud browser)</small></h1>
  <div id="s1">
    <div class="box" id="name" style="top: 80px"></div>
    <div class="box" id="email" style="top: 140px"></div>
    <div class="btn" id="next" style="top: 210px">Continue</div>
  </div>
  <div id="s2" hidden>
    <div class="box" id="seat" style="top: 80px"></div>
    <div class="btn" id="pay" style="top: 150px">Pay</div>
    <div id="paid"></div>
  </div>
</div>
<script>
  const fit = () => { stage.style.transform = 'scale(' + innerWidth / 1000 + ',' + innerHeight / 700 + ')'; };
  addEventListener('resize', fit); fit();
  const set = (id, text) => { document.getElementById(id).textContent = text; };
  const poll = async () => {
    try {
      const s = await (await fetch('/state')).json();
      set('name', s.name); set('email', s.email); set('seat', s.seat);
      document.getElementById('s1').hidden = s.step !== 1; document.getElementById('s2').hidden = s.step !== 2;
      set('paid', s.paid ? 'Paid' : '');
    } catch {}
    setTimeout(poll, 250);
  };
  poll();
</script>`;

interface Rect { x: number; y: number; width: number; height: number }
interface Button extends Rect { text: string; visible: boolean; enabled: boolean }
interface Geometry {
  overlayVisible: boolean;
  glow: boolean;
  watching: boolean;
  phase: number;
  window: Rect;
  contents: Rect;
  bar: Rect;
  status: string;
  detail: string;
  primary: Button;
  stop: Button;
  cursor: { visible: boolean; x?: number; y?: number; gliding: boolean; label: string };
}

const centre = (rect: Rect): [number, number] => [
  Math.round(rect.x + rect.width / 2), Math.round(rect.y + rect.height / 2)
];

async function waitFor<T>(label: string, read: () => Promise<T | undefined> | T | undefined, timeoutMs = 20_000): Promise<T> {
  const deadline = Date.now() + timeoutMs;
  let last: unknown;
  while (Date.now() < deadline) {
    try {
      const value = await read();
      if (value !== undefined) return value;
    } catch (error) {
      last = error;
    }
    await Bun.sleep(100);
  }
  throw new Error("timed out waiting for " + label + (last === undefined ? "" : ": " + String(last)));
}

async function runJourney(mode: "local" | "cloud"): Promise<void> {
  const directory = await mkdtemp(join(tmpdir(), "cloud-chromium-agent-view-" + mode + "-"));
  const driver = join(directory, "x11-input");
  compileX11InputDriver(join(import.meta.dir, "../fixtures/x11-input-driver.c"), driver);
  if (evidenceDirectory !== undefined) await mkdir(evidenceDirectory, { recursive: true });
  const shown = { name: "", email: "", seat: "", step: 1, paid: false };
  const website = Bun.serve({
    hostname: "127.0.0.1", port: 0,
    fetch: (request) => {
      const path = new URL(request.url).pathname;
      if (path === "/replica") return new Response(REPLICA, { headers: { "content-type": "text/html; charset=utf-8" } });
      if (path === "/state") return Response.json(shown);
      return new Response(FORM, { headers: { "content-type": "text/html; charset=utf-8" } });
    }
  });
  const provider = new DeterministicTestProvider();
  provider.capabilities.issuer = ISSUER;
  const signIn = async (subjectId: string) => {
    const flow = provider.beginLogin({ redirectUri: "cloud-chrome://agent-view" });
    const code = provider.approveLogin({ flowId: flow.flowId, subjectId });
    return provider.completeLogin({
      flowId: flow.flowId, state: flow.state, redirectUri: "cloud-chrome://agent-view", code
    });
  };
  const owner = await signIn("space-owner");
  const agent = await signIn(AGENT);
  const configPath = join(directory, "agent-control-test.json");
  const geometryPath = configPath + ".geometry.json";
  const children: ChildProcess[] = [];
  let instance: Awaited<ReturnType<typeof createStandaloneControlPlaneAsync>> | undefined;
  const trace: unknown[] = [];
  const shot = async (name: string): Promise<string> => {
    const target = join(evidenceDirectory ?? directory, mode + "-" + name + ".png");
    const result = spawnSync("scrot", ["--overwrite", target], { encoding: "utf8", env: process.env });
    expect(result.status).toBe(0);
    return target;
  };
  const geometry = async (label: string, accept: (value: Geometry) => boolean, timeoutMs = 20_000): Promise<Geometry> =>
    waitFor(label, async () => {
      const text = await readFile(geometryPath, "utf8").catch(() => undefined);
      if (text === undefined) return undefined;
      const value = JSON.parse(text) as Geometry;
      return accept(value) ? value : undefined;
    }, timeoutMs);
  try {
    const wrapperPath = join(directory, "cloud-chromium-with-agent-view.sh");
    const viewport = mode === "cloud" ? { viewportWidth: 1000, viewportHeight: 700 } : { viewportWidth: 1200, viewportHeight: 800 };
    await writeFile(wrapperPath,
      "#!/bin/sh\nexec '" + chromePath + "' \"$@\" --window-position=0,0 --cloud-chrome-agent-control-test-config='" +
      configPath + "'\n");
    await chmod(wrapperPath, 0o700);
    // The browser reads its configuration when its first window opens, so the file is there before the control
    // plane (which starts the local browser) is: pick the port first.
    const probe = Bun.serve({ hostname: "127.0.0.1", port: 0, fetch: () => new Response("") });
    const planePort = probe.port;
    probe.stop(true);
    await writeFile(configPath, JSON.stringify({
      origin: "http://127.0.0.1:" + planePort, spaceId: SPACE, bearer: owner.sessionId
    }), { mode: 0o600 });
    await chmod(configPath, 0o600);
    instance = await createStandaloneControlPlaneAsync({
      authToken: "agent-view-fixture-token", runtime: "chromium",
      chromeBinary: mode === "local" ? wrapperPath : chromePath,
      hostname: "127.0.0.1", port: planePort, principalId: "space-owner", spaceId: SPACE, noSandbox: true,
      headless: mode === "cloud", userDataRoot: join(directory, "profiles"),
      workerLocation: mode === "cloud" ? "cloud" : "local",
      ...viewport,
      productIdentityProvider: provider
    });
    const spaceId = instance.spaceId;
    expect(spaceId).toBe(SPACE);
    if (mode === "cloud") {
      // The person's window: a headed viewer-style browser showing a scaled replica of the worker's page.
      const viewer = spawn(chromePath!, [
        "--user-data-dir=" + join(directory, "viewer-profile"), "--no-first-run", "--no-default-browser-check",
        "--no-sandbox", "--window-position=0,0", "--window-size=1200,800",
        "--cloud-chrome-agent-control-test-config=" + configPath, new URL("/replica", website.url).href
      ], { stdio: "ignore", env: process.env });
      children.push(viewer);
    }

    const product = async (path: string, body: unknown, who: typeof owner) => {
      const response = await fetch(new URL(path, instance!.commandUrl), {
        method: "POST",
        headers: { authorization: "Bearer " + who.sessionId, "content-type": "application/json" },
        body: JSON.stringify(body ?? {})
      });
      return { status: response.status, body: await response.json() as Record<string, any> };
    };
    const listSpaces = async () => (await (await fetch(new URL("/product/spaces", instance!.commandUrl), {
      headers: { authorization: "Bearer " + owner.sessionId }
    })).json()) as { id: string; lease: { epoch: number; runtimeGeneration: number; heldByYou: boolean } }[];
    expect((await product("/product/membership", { spaceId, operation: "grant-agent", subjectId: AGENT }, owner)).status)
      .toBe(200);
    const generation = (await listSpaces()).find((entry) => entry.id === spaceId)!.lease.runtimeGeneration;
    let counter = 0;
    const send = (who: typeof owner, epoch: number, method: string, params: unknown = {}, extra: Record<string, unknown> = {}) =>
      product("/product/commands", {
        protocolVersion: "v1", requestId: "view-" + mode + "-" + ++counter, spaceId, expectedEpoch: epoch,
        expectedRuntimeGeneration: generation, method, params, deadlineMs: Date.now() + 30_000, ...extra
      }, who);
    const currentEpoch = async () => (await listSpaces()).find((entry) => entry.id === spaceId)!.lease.epoch;
    const controlView = async () => (await product("/product/control/view", { spaceId }, owner)).body.controlView as ControlView;
    const control = (operation: string, extra: Record<string, unknown> = {}) =>
      currentEpoch().then((epoch) => product("/product/control", {
        spaceId, operation, expectedEpoch: epoch, expectedRuntimeGeneration: generation, ...extra
      }, owner));

    const delegated = await control("delegate", { subjectId: AGENT });
    expect(delegated.status).toBe(200);
    let agentEpoch = delegated.body.epoch as number;
    const created = await send(agent, agentEpoch, "pages.create", { url: website.url.href });
    expect(created.body.status).toBe("applied");
    const page = created.body.result.page as PageSummary;
    const act = (who: typeof owner, epoch: number, method: string, params: unknown, extra: Record<string, unknown> = {}) =>
      send(who, epoch, method, params, { pageId: page.pageId, ...extra });
    expect((await act(agent, agentEpoch, "page.activate", {})).body.status).toBe("applied");
    const title = async () => {
      const lease = (await listSpaces()).find((entry) => entry.id === spaceId)!.lease;
      const listed = await send(lease.heldByYou ? owner : agent, lease.epoch, "pages.list", {});
      return (listed.body.result.pages as PageSummary[]).find((entry) => entry.pageId === page.pageId)!.title;
    };
    await Bun.sleep(500);

    // The window that shows the Space tells the control plane it is watching.
    const first = await geometry("the window's overlay", (value) => value.window?.width > 0 && value.contents?.width > 0);
    expect(first.contents.width).toBeGreaterThan(300);

    // 1. The agent names its Task and fills the first field. The glow, the cursor and the bar are up.
    const task = await send(agent, agentEpoch, "task.create", { name: TASK });
    expect(task.body.status).toBe("applied");
    const taskId = task.body.result.task.id as string;
    const started = Date.now();
    const name = await act(agent, agentEpoch, "page.fill",
      { selector: { kind: "css", value: "#name" }, value: "A. Traveller" }, { taskId });
    expect(name.body.status).toBe("applied");
    shown.name = "A. Traveller";
    const glide = Date.now() - started;
    const filling = await geometry("the glow and the bar while the agent works", (value) =>
      value.glow && value.cursor.visible && value.phase === PHASE.agent);
    expect(filling.status).toBe("Agent is in control");
    expect(filling.detail).toContain(TASK);
    expect(filling.primary.text).toBe("Take over");
    expect(filling.stop.visible).toBe(true);
    expect(filling.cursor.label).toContain("Typing");
    const view = await controlView();
    expect(view.action?.position).toBeDefined();
    // The cursor sits on the field the agent typed into: the position the control plane sent, scaled to the page
    // area of this window.
    const position = view.action!.position!;
    const expectX = filling.contents.x + position.x * filling.contents.width / (position.viewportWidth ?? filling.contents.width);
    const expectY = filling.contents.y + position.y * filling.contents.height / (position.viewportHeight ?? filling.contents.height);
    expect(Math.abs(filling.cursor.x! - expectX)).toBeLessThan(3);
    expect(Math.abs(filling.cursor.y! - expectY)).toBeLessThan(3);
    await Bun.sleep(400);
    const glowShot = decodePng(await readFile(await shot("01-agent-filling-the-form")));
    // The blue glow is really on the screen around the whole window: a solid edge on all four sides.
    const edge = filling.window;
    const blue: [number, number, number] = [0x1b, 0x6e, 0xf3];
    const near = (pixel: [number, number, number]) => pixel.every((channel, index) => Math.abs(channel - blue[index]) <= 12);
    expect(near(pixelAt(glowShot, edge.x + 1, edge.y + Math.floor(edge.height / 2)))).toBe(true);
    expect(near(pixelAt(glowShot, edge.x + edge.width - 2, edge.y + Math.floor(edge.height / 2)))).toBe(true);
    expect(near(pixelAt(glowShot, edge.x + Math.floor(edge.width / 2), edge.y + 1))).toBe(true);
    expect(near(pixelAt(glowShot, edge.x + Math.floor(edge.width / 2), edge.y + edge.height - 2))).toBe(true);
    trace.push({ step: "agent filled the first field", glideMs: glide, geometry: filling, view });

    // 2. The agent's own screenshot of the page has none of it.
    // (The product gateway has no screenshot route yet; this is the same DevTools call the runtime's
    // page.screenshot makes: the page's own surface, beyond the viewport.)
    const targets = await (await fetch("http://127.0.0.1:" + instance.runtime!.cdpPort + "/json/list")).json() as
      { type: string; url: string; webSocketDebuggerUrl: string }[];
    const target = targets.find((entry) => entry.type === "page" && entry.url.startsWith(website.url.href))!;
    const cdp = await connectCdp(target.webSocketDebuggerUrl);
    const captured = await cdp.call("Page.captureScreenshot", { format: "png", fromSurface: true, captureBeyondViewport: true });
    cdp.socket.close();
    const artifact = { contentType: "image/png", data: new Uint8Array(Buffer.from(captured.data as string, "base64")) };
    const agentPicture = decodePng(artifact.data);
    expect(countNear(agentPicture, blue, 10)).toBe(0);
    expect(countNear(agentPicture, [0x4c, 0x8d, 0xf6], 10)).toBe(0);
    if (evidenceDirectory !== undefined) {
      await writeFile(join(evidenceDirectory, mode + "-agent-screenshot.png"), artifact.data);
    }

    // 3. The person takes over with the real button. The bar says so only once the agent has stopped.
    const [buttonX, buttonY] = centre(filling.primary);
    x11Click(driver, buttonX, buttonY);
    const person = await geometry("the person in control", (value) => value.phase === PHASE.person);
    expect(person.status).toBe("You are in control");
    expect(person.primary.text).toBe("Hand back");
    expect(person.cursor.visible).toBe(false);
    expect((await controlView()).phase).toBe("person");
    await shot("02-person-took-over");
    trace.push({ step: "person took over", geometry: person });
    const refused = await act(agent, agentEpoch, "page.fill",
      { selector: { kind: "css", value: "#email" }, value: "agent@example.test" }, { taskId });
    expect(refused.body).toMatchObject({ status: "failed", refusal: { reason: "person_in_control" } });

    // 4. The person finishes a step: in a local Space with the real mouse and keyboard on the page; in a
    //    cloud-style Space through the viewer's commands (a viewer forwards the person's input as commands).
    const personEpoch = await currentEpoch();
    if (mode === "local") {
      const origin = person.contents;
      x11Click(driver, origin.x + 90, origin.y + 140 + 18);
      await Bun.sleep(200);
      x11Type(driver, "me-example.test");
      await waitFor("the person's typing", async () => ((await title()).includes("email=me-example.test") ? true : undefined));
      x11Click(driver, origin.x + 80 + 70, origin.y + 210 + 22);
      await waitFor("the person's click on Continue", async () => ((await title()).includes("step=2") ? true : undefined));
    } else {
      expect((await act(owner, personEpoch, "page.fill",
        { selector: { kind: "css", value: "#email" }, value: "me-example.test" })).body.status).toBe("applied");
      expect((await act(owner, personEpoch, "page.click", { selector: { kind: "css", value: "#next" } })).body.status)
        .toBe("applied");
    }
    shown.email = "me-example.test";
    shown.step = 2;
    await Bun.sleep(500);
    expect(await title()).toContain("name=A. Traveller|email=me-example.test");
    expect(await title()).toContain("step=2");
    await shot("03-person-finished-a-step");

    // 5. Hand back with the keyboard shortcut. The agent has to look at the page again.
    x11Hotkey(driver, "ctrl+shift+.");
    const handedBack = await geometry("the hand back", (value) => value.phase === PHASE.handedBack);
    expect(handedBack.status).toBe("Agent is in control");
    expect(handedBack.detail).toContain("look at the page again");
    expect(handedBack.primary.text).toBe("Take over");
    expect((await controlView()).phase).toBe("handed_back");
    await shot("04-handed-back");
    agentEpoch = await currentEpoch();
    trace.push({ step: "person handed back", geometry: handedBack });
    const eager = await act(agent, agentEpoch, "page.fill",
      { selector: { kind: "css", value: "#seat" }, value: "12A" }, { taskId });
    expect(eager.body).toMatchObject({ status: "failed", refusal: { reason: "snapshot_required" } });
    expect((await act(agent, agentEpoch, "page.snapshot", {}, { taskId })).body.status).toBe("applied");
    await geometry("the agent looking again", (value) => value.phase === PHASE.agent);

    // 6. The agent carries on: it fills the seat and clicks Pay, with the cursor gliding to each target.
    expect((await act(agent, agentEpoch, "page.fill",
      { selector: { kind: "css", value: "#seat" }, value: "12A" }, { taskId })).body.status).toBe("applied");
    shown.seat = "12A";
    const clicking = await act(agent, agentEpoch, "page.click",
      { selector: { kind: "role", role: "button", name: "Pay" } }, { taskId });
    expect(clicking.body.status).toBe("applied");
    shown.paid = true;
    const paying = await geometry("the cursor at Pay", (value) => value.phase === PHASE.agent && value.cursor.label.includes("Pay"));
    expect(paying.cursor.visible).toBe(true);
    await Bun.sleep(400);
    await shot("05-agent-clicked-pay");
    expect(await title()).toContain("seat=12A|step=2|paid=yes");
    trace.push({ step: "agent clicked Pay", geometry: paying, view: await controlView() });

    // 7. The person stops the agent with the real Stop button: the glow and the bar go.
    const [stopX, stopY] = centre(paying.stop);
    x11Click(driver, stopX, stopY);
    const stopped = await geometry("the stop", (value) => !value.glow);
    expect(stopped.overlayVisible).toBe(false);
    await shot("06-stopped");
    if (evidenceDirectory !== undefined) {
      await writeFile(join(evidenceDirectory, mode + "-run.json"), JSON.stringify(trace, null, 2) + "\n");
    }
  } finally {
    for (const child of children) child.kill("SIGTERM");
    await instance?.stop();
    website.stop(true);
    await rm(directory, { recursive: true, force: true });
  }
}

test.skipIf(process.platform !== "linux" || chromePath === undefined || !hasDisplay)(
  "local Space: agent fills a form, the person takes over with the button, types, hands back with the shortcut",
  () => runJourney("local"),
  180_000
);

test.skipIf(process.platform !== "linux" || chromePath === undefined || !hasDisplay)(
  "cloud-style Space: the person's viewer window shows the glow, the cursor and the bar for the cloud agent",
  () => runJourney("cloud"),
  180_000
);
