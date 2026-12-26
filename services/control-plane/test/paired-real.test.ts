// A paired machine with a real browser. Set CLOUD_CHROME_TEST_CHROME_BINARY to run it.
import { afterAll, beforeAll, describe, expect, test } from "bun:test";
import { mkdtemp, readdir, readFile, readlink, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import process from "node:process";
import { fileURLToPath } from "node:url";
import { device, pairedMachine, picture, stateDirectory, until, type PairedMachine } from "./fixtures/paired";

const executable = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
const asRoot = process.getuid?.() === 0;

/** The processes whose command line names `marker`, with their process groups. */
async function processesNaming(marker: string) {
  const found: Array<{ pid: number; group: number; args: string[] }> = [];
  for (const pid of await readdir("/proc")) {
    if (!/^\d+$/.test(pid) || Number(pid) === process.pid) continue;
    const command = await readFile(`/proc/${pid}/cmdline`, "utf8").catch(() => "");
    if (!command.includes(marker)) continue;
    const stat = await readFile(`/proc/${pid}/stat`, "utf8").catch(() => "");
    found.push({ pid: Number(pid), group: Number(stat.split(") ").at(-1)!.split(" ")[2]), args: command.split("\0") });
  }
  return found;
}

async function ownGroup(): Promise<number> {
  return Number((await readFile("/proc/self/stat", "utf8")).split(") ").at(-1)!.split(" ")[2]);
}

/** The listening TCP sockets of the processes whose command line names `marker`. */
async function listeningPorts(marker: string): Promise<{ processes: number; ports: number[] }> {
  const listening = new Map<string, number>();
  for (const table of ["/proc/net/tcp", "/proc/net/tcp6"]) {
    for (const line of (await readFile(table, "utf8")).trim().split("\n").slice(1)) {
      const fields = line.trim().split(/\s+/);
      if (fields[3] === "0A") listening.set(fields[9]!, parseInt(fields[1]!.split(":")[1]!, 16));
    }
  }
  let processes = 0;
  const ports: number[] = [];
  for (const pid of await readdir("/proc")) {
    if (!/^\d+$/.test(pid)) continue;
    const command = await readFile(`/proc/${pid}/cmdline`, "utf8").catch(() => "");
    if (!command.includes(marker)) continue;
    processes += 1;
    for (const handle of await readdir(`/proc/${pid}/fd`).catch(() => [] as string[])) {
      const inode = (await readlink(`/proc/${pid}/fd/${handle}`).catch(() => "")).match(/^socket:\[(\d+)\]$/)?.[1];
      if (inode !== undefined && listening.has(inode)) ports.push(listening.get(inode)!);
    }
  }
  return { processes, ports };
}

describe.skipIf(!executable || process.platform !== "linux")("a paired machine with a real browser", () => {
  let site: ReturnType<typeof Bun.serve>;
  let state: Awaited<ReturnType<typeof stateDirectory>>;
  let machine: PairedMachine;
  // The browser's home, so that what it downloads can be seen and nothing reaches a real one.
  let home: string;
  const saved = { HOME: process.env.HOME, XDG_CONFIG_HOME: process.env.XDG_CONFIG_HOME };
  let hangs = 0;
  const guardian = fileURLToPath(new URL("../src/posix-chromium-worker.ts", import.meta.url));
  const start = () => pairedMachine(state.directory, undefined, {
    chromeBinary: executable!, runtimeFactory: undefined, noSandbox: asRoot, startupTimeoutMs: 30_000,
    // Without the `.env` of the folder the tests are run from.
    guardianCommand: [process.execPath, "--no-env-file", guardian]
  });

  beforeAll(async () => {
    site = Bun.serve({
      hostname: "127.0.0.1", port: 0, idleTimeout: 120,
      fetch(request) {
        const url = new URL(request.url);
        if (url.pathname === "/hang") {
          hangs += 1;
          return new Promise<Response>(() => undefined);
        }
        if (url.pathname === "/file") {
          return new Response("dropped by the page", {
            headers: { "content-type": "application/octet-stream",
              "content-disposition": "attachment; filename=dropped.txt" }
          });
        }
        if (url.pathname === "/download") {
          return new Response(
            `<!doctype html><title>download</title><a id=link href=/file download=chosen.txt>file</a>` +
            `<script>setTimeout(() => { document.querySelector("a").click(); location.href = "/file"; ` +
            `document.title = "asked"; }, 300)</script>`,
            { headers: { "content-type": "text/html" } });
        }
        const signedIn = (request.headers.get("cookie") ?? "").includes("session=kept");
        return new Response(
          `<!doctype html><meta charset=utf-8><title>${url.pathname}</title><h1>Page ${url.pathname}</h1>` +
          `<p>${signedIn ? "Signed in" : "Signed out"}</p><label>Note <input id=note ` +
          `oninput="document.querySelector('output').textContent=this.value"></label><output></output>`,
          {
            headers: {
              "content-type": "text/html", "cache-control": "no-store",
              ...(url.pathname === "/sign-in"
                ? { "set-cookie": "session=kept; Path=/; Max-Age=3600; HttpOnly" } : {})
            }
          });
      }
    });
    state = await stateDirectory();
    home = await mkdtemp(join(tmpdir(), "cc-home-"));
    process.env.HOME = home;
    process.env.XDG_CONFIG_HOME = join(home, ".config");
    machine = await start();
  }, 60_000);

  afterAll(async () => {
    await machine?.instance.stop();
    await site?.stop(true);
    await state?.remove();
    for (const [name, value] of Object.entries(saved)) {
      if (value === undefined) delete process.env[name];
      else process.env[name] = value;
    }
    if (home) await rm(home, { recursive: true, force: true, maxRetries: 5, retryDelay: 100 });
  }, 60_000);

  const address = (path: string) => new URL(path, site.url).href;

  test("serves two browsers, keeps sign-ins, and has no DevTools port", async () => {
    const laptop = await device(machine).pair();
    const desk = await device(machine, "Desk").pair();
    const profileId = crypto.randomUUID();
    const space = await laptop.open(profileId);
    const run = async (who: typeof laptop, method: string, params: unknown, pageId?: string) => {
      const response = await who.post("/product/commands",
        space.command(method, params, pageId === undefined ? {} : { pageId }));
      if (response.json?.status !== "applied") throw new Error(method + " " + response.text);
      return response.json.result;
    };

    await run(laptop, "page.goto", { url: address("/sign-in") });
    await run(laptop, "page.goto", { url: address("/a") });
    const created = await run(desk, "pages.create", { url: address("/b") });
    const second = created.page.pageId as string;
    expect(second).not.toBe("page-1");
    await run(laptop, "page.fill", { selector: "#note", value: "from the laptop" });
    await run(desk, "page.fill", { selector: "#note", value: "from the desk" }, second);
    const first = JSON.stringify(await run(laptop, "page.snapshot", {}));
    const other = JSON.stringify(await run(desk, "page.snapshot", {}, second));
    expect(first).toContain("from the laptop");
    expect(first).toContain("Signed in");
    expect(first).not.toContain("from the desk");
    expect(other).toContain("from the desk");

    // One browser process for the Space, reachable over its pipes only.
    const userData = join(state.directory, "profiles");
    const found = await listeningPorts(userData);
    expect(found.processes).toBeGreaterThan(0);
    expect(found.ports).toEqual([]);
    const profiles = await readdir(userData, { recursive: true });
    expect(profiles.filter((name) => name.endsWith("DevToolsActivePort"))).toEqual([]);

    const watch = async (who: typeof laptop, pageId: string) => {
      const viewer = await who.post("/viewer/session",
        space.command("page.stream", { frameProtocol: "document-jpeg-v1" }, { pageId }));
      expect(viewer.status).toBe(201);
      const open = picture(machine.instance, viewer.json.ticket);
      await until(() => open.seen.frames > 0, 15_000);
      return open;
    };
    const laptopPicture = await watch(laptop, "page-1");
    const deskPicture = await watch(desk, second);
    const viewerState = await desk.post("/viewer/command",
      space.command("page.viewer_state", {}, { pageId: second }));
    expect(viewerState.json).toMatchObject({ status: "applied", result: { url: address("/b"), canControl: true } });

    machine.instance.removeDevice(laptop.id);
    await until(() => laptopPicture.seen.closed !== undefined, 1_000);
    const before = deskPicture.seen.frames;
    await run(desk, "page.goto", { url: address("/c") }, second);
    await until(() => deskPicture.seen.frames > before, 15_000);
    expect(deskPicture.seen.closed).toBeUndefined();
    deskPicture.socket.close();

    // A restart of the machine keeps the profile: the site still knows the person.
    await machine.instance.stop();
    expect((await listeningPorts(userData)).processes).toBe(0);
    machine = await start();
    const again = await device(machine, "New").pair();
    const reopened = await again.open(profileId);
    expect(reopened.spaceId).toBe(space.spaceId);
    const goto = await again.post("/product/commands",
      reopened.command("page.goto", { url: address("/after") }));
    expect(goto.json.status).toBe("applied");
    const after = await again.post("/product/commands", reopened.command("page.snapshot"));
    expect(after.text).toContain("Signed in");
  }, 120_000);

  test("saves no file that a page starts to download, and still hands over one that is asked for", async () => {
    const laptop = await device(machine).pair();
    const space = await laptop.open();
    const run = async (method: string, params: unknown) => {
      const response = await laptop.post("/product/commands", space.command(method, params));
      if (response.json?.status !== "applied") throw new Error(method + " " + response.text);
      return response.json.result;
    };
    await run("page.goto", { url: address("/download") });
    // The page clicks a download link and then goes to an attachment.
    await Bun.sleep(2_000);
    const shown = await run("page.snapshot", {});
    expect(JSON.stringify(shown)).toContain("file");
    const written = [
      ...await readdir(home, { recursive: true }),
      ...await readdir(state.directory, { recursive: true })
    ].filter((name) => /dropped\.txt|chosen\.txt|crdownload/.test(name));
    expect(written).toEqual([]);

    const asked = await laptop.post("/product/commands", space.command("page.file_download",
      { selector: "#link" }, { expectedDocumentGeneration: shown.page.documentGeneration }));
    expect(asked.json.status).toBe("applied");
    const file = asked.json.result;
    expect(Buffer.from(file.contentBase64, "base64").toString()).toBe("dropped by the page");
  }, 60_000);

  test("opens the Space again right after its browser is killed", async () => {
    const laptop = await device(machine).pair();
    const profileId = crypto.randomUUID();
    const space = await laptop.open(profileId);
    const userData = join(state.directory, "profiles", "profile-" + profileId);
    const found = await processesNaming(userData);
    // Out of this process's group, so that Ctrl+C on a service does not close the browser under it.
    const group = await ownGroup();
    expect(found.filter((entry) => entry.group === group)).toEqual([]);
    // CloudChromium writes its command line back as one string.
    const browsers = found.filter((entry) => {
      const command = entry.args.join(" ");
      return command.startsWith(executable + " ") && !command.includes("--type=");
    });
    expect(browsers).toHaveLength(1);
    const killed = performance.now();
    process.kill(browsers[0]!.pid, "SIGKILL");
    await until(() => machine.logs.some((entry) => entry.status === "browser_exited"), 10_000);
    let status = 0;
    while (status !== 200 && performance.now() - killed < 20_000) {
      status = (await laptop.post("/product/runtime", { spaceId: space.spaceId, action: "open" })).status;
      if (status !== 200) await Bun.sleep(100);
    }
    const tookMs = performance.now() - killed;
    console.log("reopened " + Math.round(tookMs) + " ms after the browser was killed");
    expect(status).toBe(200);
    // It was over 15 seconds while the worker still sent to the browser that was gone.
    expect(tookMs).toBeLessThan(10_000);
  }, 60_000);

  test("stops while a page is loading, and keeps the tabs and sign-ins", async () => {
    const laptop = await device(machine).pair();
    const profileId = crypto.randomUUID();
    const space = await laptop.open(profileId);
    const goto = (path: string, extra = {}) =>
      laptop.post("/product/commands", space.command("page.goto", { url: address(path) }, extra));
    expect((await goto("/sign-in")).json.status).toBe("applied");
    const hanging = goto("/hang", { deadlineMs: Date.now() + 55_000 }).catch(() => undefined);
    await until(() => hangs > 0, 10_000);
    const started = performance.now();
    await machine.instance.stop();
    const tookMs = performance.now() - started;
    console.log("stopped in " + Math.round(tookMs) + " ms during a page load");
    expect(tookMs).toBeLessThan(10_000);
    await hanging;
    expect((await processesNaming(join(state.directory, "profiles")))).toEqual([]);

    machine = await start();
    const again = await device(machine, "After").pair();
    const reopened = await again.open(profileId);
    const snapshot = await again.post("/product/commands", reopened.command("page.snapshot"));
    // The tab is back, at the page it was loading or the one before it.
    expect(snapshot.json.result.page.url).toMatch(/\/(hang|sign-in)$/);
    expect((await again.post("/product/commands",
      reopened.command("page.goto", { url: address("/after-stop") }))).json.status).toBe("applied");
    expect((await again.post("/product/commands", reopened.command("page.snapshot"))).text).toContain("Signed in");
  }, 90_000);
});
