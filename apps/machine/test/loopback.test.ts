// The whole program, compiled, with a real CloudChromium, on 127.0.0.1: pair with
// a link, open a page, get its picture, click, remove the browser.
// Set CLOUD_CHROME_TEST_CHROME_BINARY to run it; CLOUD_CHROME_TEST_EVIDENCE names
// a folder to keep the pictures in. Run it as a user without rights: only then do
// the commands come from the shipped program and the browser's sandbox stay on.
import { afterAll, beforeAll, describe, expect, test } from "bun:test";
import { mkdir, readdir, readFile, readlink, realpath, symlink, writeFile } from "node:fs/promises";
import { join } from "node:path";
import process from "node:process";
import type { CommandEnvelope } from "@cloud-chrome/contracts";
import { picture, until } from "../../../services/control-plane/test/fixtures/paired";
import { browserFor, loopbackEntry, places, printedLink, repository, start, type Places } from "./fixtures/support";

const asRoot = process.getuid?.() === 0;
const executable = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
const evidence = process.env.CLOUD_CHROME_TEST_EVIDENCE;

/** The command lines of the processes that name `marker`. */
async function processesNaming(marker: string): Promise<string[]> {
  const found: string[] = [];
  for (const pid of await readdir("/proc")) {
    if (!/^\d+$/.test(pid) || Number(pid) === process.pid) continue;
    const command = (await readFile(`/proc/${pid}/cmdline`, "utf8").catch(() => "")).replaceAll("\0", " ");
    if (command.includes(marker)) found.push(command);
  }
  return found;
}

/** The newest picture of a viewer socket, without the header in front of the JPEG. */
function latestFrame(socket: WebSocket) {
  const latest: { jpeg: Uint8Array | undefined; count: number } = { jpeg: undefined, count: 0 };
  socket.addEventListener("message", (event) => {
    if (typeof event.data === "string") return;
    const bytes = new Uint8Array(event.data as ArrayBuffer);
    const at = bytes.findIndex((value, index) => value === 0xff && bytes[index + 1] === 0xd8 && bytes[index + 2] === 0xff);
    if (at >= 0) {
      latest.jpeg = bytes.subarray(at);
      latest.count += 1;
    }
  });
  return latest;
}

describe.skipIf(!executable || process.platform !== "linux")("the compiled program with a real browser", () => {
  let at: Places;
  let site: ReturnType<typeof Bun.serve>;
  /** As shipped, and the same with loopback in place of Tailscale. */
  let shipped: string;
  let loopback: string;
  let environment: Record<string, string>;
  let service: ReturnType<typeof start> | undefined;

  beforeAll(async () => {
    at = await places();
    // The package's layout: the program beside the browser, which it finds by itself.
    const bin = join(at.root, "bin");
    await mkdir(bin);
    await symlink(await realpath(executable!), join(bin, "CloudChromium"));
    shipped = join(bin, "cloudchromium");
    loopback = join(bin, "cloudchromium-loopback");
    for (const [output, entry] of [[shipped], [loopback, loopbackEntry]]) {
      const build = Bun.spawn(["bash", join(repository, "infra/machine/build.sh"), output!, ...(entry ? [entry] : [])],
        { stdout: "pipe", stderr: "pipe", env: { ...process.env } as Record<string, string> });
      if (await build.exited !== 0) throw new Error(await new Response(build.stderr).text());
    }
    const { CLOUD_CHROME_CHROME_BINARY: _, ...rest } = at.environment;
    environment = rest;
    site = Bun.serve({
      hostname: "127.0.0.1", port: 0,
      fetch: (request) => ["/sign-in", "/account"].includes(new URL(request.url).pathname) ? new Response(
        "Cookies sent: " + (request.headers.get("cookie") ?? "none"), {
          headers: {
            "content-type": "text/plain",
            ...(request.url.endsWith("/sign-in") ? { "set-cookie": "session=kept; Max-Age=3600; Path=/" } : {})
          }
        }
      ) : new Response(
        `<!doctype html><meta charset=utf-8><title>Not clicked</title><style>body{margin:0}` +
        `button{width:100vw;height:100vh;border:0;background:#b00020;color:#fff;font:700 64px sans-serif}</style>` +
        `<button onclick="this.style.background='#00704a';this.textContent='Clicked';document.title='Clicked';` +
        `seen.textContent=navigator.userAgent">Click me</button><p id=seen></p>`,
        { headers: { "content-type": "text/html", "cache-control": "no-store" } })
    });
  }, 180_000);

  afterAll(async () => {
    service?.child.kill("SIGTERM");
    await service?.child.exited;
    await site?.stop(true);
    await at?.remove();
  }, 60_000);

  // The shipped program refuses root; the loopback one is the same code.
  const commands = () => [asRoot ? loopback : shipped];
  const command = (...args: string[]) => start(commands(), args, at, environment).done();
  const serve = async () => {
    service = start([loopback], ["serve"], at, environment);
    await service.wrote('"status":"started"', 30_000);
  };
  const pair = async (name: string) => {
    const waiting = start(commands(), ["pair"], at, environment);
    await waiting.wrote("Waiting");
    const offered = browserFor(printedLink(waiting.output.out), name);
    expect((await offered.browser.redeem(offered.code)).status).toBe(200);
    const result = await waiting.done();
    expect(result.code).toBe(0);
    expect(result.out).toContain("Paired: " + name + " (owner@example.test)");
    expect((await offered.browser.session()).status).toBe(200);
    return offered;
  };

  test("pairs with a link, shows the picture, takes a click and ends access on remove", async () => {
    await serve();
    const { browser, machine } = await pair("Laptop");
    const profileId = crypto.randomUUID();
    const space = await browser.open(profileId);
    const applied = async (response: { json: any; text: string }) => {
      expect(response.json?.status, response.text).toBe("applied");
      return response.json.result;
    };
    await applied(await browser.post("/product/commands", space.command("page.goto", { url: site.url.href })));

    // The guardian is the compiled program, and the browser has pipes and the fixed store.
    const running = await processesNaming(join(at.stateDirectory, "profiles"));
    expect(running.some((line) => line.includes("cloudchromium-loopback __guardian --clear-singletons"))).toBe(true);
    const chrome = running.find((line) => line.startsWith(join(at.root, "bin", "CloudChromium")))!;
    expect(chrome).toContain("--headless=new");
    expect(chrome).toContain("--remote-debugging-pipe");
    expect(chrome).toContain("--password-store=basic");
    // With the sandbox on, except where the test itself runs as root.
    expect(chrome.includes("--no-sandbox")).toBe(asRoot);
    expect(chrome).not.toContain("--remote-debugging-port");

    const ticket = await browser.post("/viewer/session",
      space.command("page.stream", { frameProtocol: "document-jpeg-v1" }));
    expect(ticket.status).toBe(201);
    const view = picture(machine.instance, ticket.json.ticket);
    const frames = latestFrame(view.socket);
    await until(() => frames.count > 0, 20_000);
    const state = async () => await applied(await browser.post("/viewer/command",
      space.command("page.viewer_state")));
    const before = await state();
    expect(before).toMatchObject({ title: "Not clicked", canControl: true });
    const keep = async (name: string) => {
      if (evidence) await writeFile(join(evidence, name), frames.jpeg!);
    };
    await Bun.sleep(1_000);
    await keep("picture-before-click.jpg");
    const seen = frames.count;

    const mouse = (action: "move" | "down" | "up") => ({
      type: "mouse", action, x: 0.5, y: 0.45, button: action === "move" ? "none" : "left",
      buttons: action === "down" ? 1 : 0, clickCount: action === "move" ? 0 : 1, modifiers: 0
    });
    await applied(await browser.post("/viewer/command", space.command("page.viewer_input", {
      type: "events", seq: before.inputSeq + 1, viewportRevision: before.viewportRevision,
      events: [mouse("move"), mouse("down"), mouse("up")]
    } as CommandEnvelope["params"], { expectedDocumentGeneration: before.documentGeneration })));
    await until(() => frames.count > seen, 20_000);
    await Bun.sleep(1_000);
    await keep("picture-after-click.jpg");
    expect((await state()).title).toBe("Clicked");
    // Sites see the name the browser has with a window.
    const snapshot = JSON.stringify(await applied(await browser.post("/product/commands",
      space.command("page.snapshot"))));
    expect(snapshot).toMatch(/Chrome\/\d+\.0\.0\.0 Safari/);
    expect(snapshot).not.toContain("Headless");

    const listed = await command("devices");
    expect(listed.out).toContain("Laptop");
    const status = await command("status");
    if (evidence) await writeFile(join(evidence, "status.txt"), status.out + "\n" + listed.out);
    expect(status.out).toContain("ok    Answers on 127.0.0.1:");

    const removedAt = performance.now();
    expect((await command("remove", "1")).out).toContain("Removed Laptop. It has no access any more.");
    await until(() => view.seen.closed !== undefined, 2_000);
    expect(view.seen.closedAtMs - removedAt).toBeLessThan(1_000);
    expect((await browser.get("/product/spaces")).status).toBe(403);
    expect((await browser.post("/product/commands", space.command("page.snapshot"))).status).toBe(403);
    expect((await browser.post("/viewer/command", space.command("page.viewer_state"))).status).toBe(403);
    await expect(browser.sessionBody()).rejects.toThrow("challenge DEVICE_REMOVED");

    // A second browser finds the same profile, also after a restart that follows a
    // crash on a computer that had another name then.
    const second = await pair("Desk");
    expect((await second.browser.open(profileId)).spaceId).toBe(space.spaceId);
    expect((await command("stop")).out).toContain("Stopped.");
    expect((await service!.done()).code).toBe(0);
    expect(await processesNaming(join(at.stateDirectory, "profiles"))).toEqual([]);
    const profiles = join(at.stateDirectory, "profiles");
    const folders = (await readdir(profiles, { recursive: true })).filter((name) => name.endsWith("Local State"));
    expect(folders.length).toBe(1);
    const lock = join(profiles, folders[0]!, "..", "SingletonLock");
    await Bun.spawn(["ln", "-sfn", "another-name-4242", lock]).exited;
    expect(await readlink(lock)).toBe("another-name-4242");

    await serve();
    const again = await pair("Again");
    const reopened = await again.browser.open(profileId);
    await applied(await again.browser.post("/product/commands",
      reopened.command("page.goto", { url: site.url.href })));
    expect((await readlink(lock)).startsWith("another-name")).toBe(false);
    expect((await command("remove", "--all")).code).toBe(0);
    expect((await command("stop")).out).toContain("Stopped.");
    expect((await service!.done()).code).toBe(0);
  }, 180_000);

  test("saves its tabs when Ctrl+C signals its whole process group", async () => {
    service = start(["setsid", loopback], ["serve"], at, environment);
    await service.wrote('"status":"started"', 30_000);
    const { browser } = await pair("Terminal");
    const space = await browser.open();
    expect((await browser.post("/product/commands",
      space.command("page.goto", { url: site.url.href }))).json.status).toBe("applied");
    // As a terminal does on Ctrl+C: every process of the group, not only the service.
    process.kill(-service.child.pid, "SIGINT");
    const result = await service.done();
    expect(result.code).toBe(0);
    expect(result.err).not.toContain("standalone_tab_checkpoint_save");
    expect(await processesNaming(join(at.stateDirectory, "profiles"))).toEqual([]);
    expect((await command("remove", "--all")).code).toBe(0);
  }, 120_000);

  test("keeps a sign-in made just before the service is killed", async () => {
    await serve();
    const { browser } = await pair("Killed");
    const profileId = crypto.randomUUID();
    const visit = async (path: string) => {
      const space = await browser.open(profileId);
      expect((await browser.post("/product/commands",
        space.command("page.goto", { url: new URL(path, site.url).href }))).json.status).toBe("applied");
      return (await browser.post("/product/commands", space.command("page.snapshot"))).text;
    };
    expect(await visit("/sign-in")).toContain("Cookies sent: none");
    // Away from the page that signs in, which the restored tab would load again.
    expect(await visit("/account")).toContain("Cookies sent: session=kept");
    service!.child.kill("SIGKILL");
    await service!.done();
    const profiles = join(at.stateDirectory, "profiles");
    const deadline = Date.now() + 10_000;
    while ((await processesNaming(profiles)).length > 0 && Date.now() < deadline) await Bun.sleep(50);
    expect(await processesNaming(profiles)).toEqual([]);

    await serve();
    expect((await browser.session()).status).toBe(200);
    expect(await visit("/account")).toContain("Cookies sent: session=kept");
    expect((await command("remove", "--all")).code).toBe(0);
    expect((await command("stop")).out).toContain("Stopped.");
    expect((await service!.done()).code).toBe(0);
  }, 120_000);
});
