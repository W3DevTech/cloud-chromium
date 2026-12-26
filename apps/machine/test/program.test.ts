// The program without a real browser: the control socket and its folder, the
// commands, and what they refuse.
import { afterEach, beforeEach, describe, expect, spyOn, test } from "bun:test";
import { chmod, lstat, mkdir, readFile, rm, stat, symlink, writeFile } from "node:fs/promises";
import { createConnection, createServer } from "node:net";
import { join } from "node:path";
import process from "node:process";
import { PairingStore, readMachineIdentity } from "@cloud-chrome/control-plane";
import { fakeBrowser, until } from "../../../services/control-plane/test/fixtures/paired";
import { askService, startAdminServer, type AdminService } from "../src/admin";
import { privateSocket, socketDirectories, socketDirectory, socketPath } from "../src/locations";
import { main, type ProgramOptions } from "../src/program";
import { browserFor, fromSource, places, printedLink, start, type Places } from "./fixtures/support";

const uid = process.getuid!();
let at: Places;
beforeEach(async () => { at = await places(); });
afterEach(async () => { await at.remove(); });

describe("the control socket's folder", () => {
  const find = (environment: Record<string, string | undefined>, runUserRoot: string) =>
    socketDirectory({ environment, uid, stateDirectory: at.stateDirectory, runUserRoot });

  test("is in the runtime folder, else /run/user, else the state folder", async () => {
    const runUser = join(at.root, "run-user");
    await mkdir(join(runUser, String(uid)), { recursive: true });
    expect(find({ XDG_RUNTIME_DIR: at.runtime }, runUser)).toBe(at.socketDirectory);
    expect(find({}, runUser)).toBe(join(runUser, String(uid), "cloudchromium-machine"));
    expect(find({}, join(at.root, "none"))).toBe(at.stateDirectory);
    expect(find({ XDG_RUNTIME_DIR: "relative" }, join(at.root, "none"))).toBe(at.stateDirectory);
  });

  test("ignores a runtime variable that names another user's folder", () => {
    // As `su` leaves it: the folder exists but belongs to someone else.
    expect(socketDirectories({
      environment: { XDG_RUNTIME_DIR: at.runtime }, uid: uid + 1, stateDirectory: at.stateDirectory,
      runUserRoot: join(at.root, "none")
    })).toEqual([at.stateDirectory]);
  });

  test("refuses a folder others can open, a link and a file in the socket's place", async () => {
    expect(privateSocket(at.socketDirectory, uid)).toBeUndefined();
    await mkdir(at.socketDirectory, { mode: 0o700 });
    expect(privateSocket(at.socketDirectory, uid)).toBeUndefined();

    await writeFile(join(at.socketDirectory, "admin.sock"), "");
    expect(() => privateSocket(at.socketDirectory, uid)).toThrow("not a socket of your own");
    await rm(join(at.socketDirectory, "admin.sock"));

    await chmod(at.socketDirectory, 0o755);
    expect(() => privateSocket(at.socketDirectory, uid)).toThrow("nobody else can open");
    await chmod(at.socketDirectory, 0o700);
    expect(() => privateSocket(at.socketDirectory, uid + 1)).toThrow("nobody else can open");

    const link = join(at.root, "link");
    await symlink(at.socketDirectory, link);
    expect(() => privateSocket(link, uid)).toThrow("nobody else can open");
  });

  test("says so when the path is too long for a socket", () => {
    expect(() => socketPath("/" + "a".repeat(120))).toThrow("too long");
  });
});

describe("the control socket", () => {
  const made: string[] = [];
  const service = (expiresInMs = 60_000): AdminService => ({
    status: () => ({
      pid: 1, machineId: "abcdefgh-machine", name: "Test", version: "1", browser: "/b", startedAtMs: 0,
      address: { host: "127.0.0.1", port: 1 }, browsers: 0
    }),
    devices: () => [],
    remove: () => ({ removed: false, persisted: true }),
    createPairingCode: () => ({ id: made.push("code"), code: "AAAA-AAAA", link: "link", expiresAtMs: Date.now() + expiresInMs }),
    cancelPairingCode: (code) => { made.push("cancelled " + code); return true; },
    stop: () => undefined
  });
  beforeEach(async () => {
    made.length = 0;
    await mkdir(at.socketDirectory, { mode: 0o700 });
  });
  const path = () => join(at.socketDirectory, "admin.sock");

  test("is closed to others, replaces what a crash left and leaves a running service alone", async () => {
    // A service that was killed leaves its socket behind.
    await Bun.spawn([process.execPath, "-e",
      `require("node:net").createServer().listen(${JSON.stringify(path())}, () => process.kill(process.pid, "SIGKILL"))`]).exited;
    expect((await lstat(path())).isSocket()).toBe(true);
    const server = await startAdminServer(path(), service());
    expect((await lstat(path())).mode & 0o777).toBe(0o600);
    await expect(startAdminServer(path(), service())).rejects.toThrow("already running");
    await server.close();
    await expect(lstat(path())).rejects.toThrow();
  });

  test("withdraws the code when the asker goes away, and says when it expired", async () => {
    const server = await startAdminServer(path(), service(150));
    const gone = (await askService(path(), { op: "pair" }))!;
    expect((await gone.next())?.code).toBe("AAAA-AAAA");
    gone.close();
    await until(() => made.includes("cancelled AAAA-AAAA"));

    const waiting = (await askService(path(), { op: "pair" }))!;
    expect((await waiting.next())?.ok).toBe(true);
    expect(await waiting.next()).toEqual({ event: "expired" });
    expect(await waiting.next()).toBeUndefined();

    const stopped = (await askService(path(), { op: "pair" }))!;
    await stopped.next();
    const [last] = await Promise.all([stopped.next(), server.close()]);
    expect(last).toEqual({ event: "stopped" });
  });

  test("answers one line of its own version only", async () => {
    const server = await startAdminServer(path(), service());
    const raw = (line: string) => new Promise<string>((resolve) => {
      let received = "";
      const connection = createConnection(path(), () => connection.write(line));
      connection.on("data", (chunk) => { received += chunk; });
      connection.on("close", () => resolve(received));
      connection.on("error", () => undefined);
    });
    expect(await raw('{"v":99,"op":"status"}\n')).toContain('"other_version"');
    expect(await raw("not json\n")).toContain('"invalid_request"');
    expect(await raw('{"v":1,"op":"devices.add"}\n')).toContain('"invalid_request"');
    expect(await raw("x".repeat(5_000))).toContain('"invalid_request"');
    await server.close();
  });
});

/** The service in this process, with a stand-in for the browser. */
async function running(options: ProgramOptions = {}) {
  const lines: string[] = [];
  const browser = fakeBrowser();
  const shared: ProgramOptions = {
    environment: at.environment,
    allowRoot: true,
    runUserRoot: join(at.root, "none"),
    write: (line) => lines.push(line),
    writeError: (line) => lines.push("error: " + line),
    machine: {
      listenAddress: () => "127.0.0.1", addressCheckMs: 3_600_000, port: 0,
      lookupCaller: async () => ({ login: "owner@example.test" }), isOwnAddress: () => false,
      runtimeFactory: browser.factory, noSandbox: uid === 0
    },
    runTailscale: async (args) => args[0] === "status"
      ? JSON.stringify({ BackendState: "Running", TUN: true })
      : JSON.stringify({ ShieldsUp: false, NetfilterMode: 2 }),
    ...options
  };
  const served = main(["serve"], shared);
  await until(() => lines.some((line) => line.includes('"status":"started"')), 10_000);
  const run = async (...args: string[]) => {
    const out: string[] = [];
    const code = await main(args, {
      ...shared, write: (line) => out.push(line), writeError: (line) => out.push("error: " + line)
    });
    return { code, text: out.join("\n") };
  };
  return { served, lines, run, shared, browser };
}

/** Runs `pair` and lets one browser use what it printed. */
async function pairOne(service: Awaited<ReturnType<typeof running>>, name: string) {
  const out: string[] = [];
  const command = main(["pair"], { ...service.shared, write: (line) => out.push(line) });
  await until(() => out.some((line) => line.startsWith("Waiting")));
  const paired = browserFor(printedLink(out.join("\n")), name);
  expect((await paired.browser.redeem(paired.code)).status).toBe(200);
  expect(await command).toBe(0);
  expect((await paired.browser.session()).status).toBe(200);
  return { browser: paired.browser, text: out.join("\n") };
}

describe("the commands", () => {
  test("pair, list, remove and stop", async () => {
    const service = await running();
    const socket = await lstat(join(at.socketDirectory, "admin.sock"));
    expect(socket.mode & 0o777).toBe(0o600);
    expect((await stat(at.stateDirectory)).mode & 0o777).toBe(0o700);
    expect((await service.run("devices")).text).toBe("No browser is paired. Run `cloudchromium pair`.");

    const laptop = await pairOne(service, "Laptop");
    const machineId = readMachineIdentity(join(at.stateDirectory, "machine.json"))!.machineId;
    expect(laptop.text).toContain("Works once. Expires in 5 minutes.");
    expect(laptop.text).toContain("it starts " + machineId.slice(0, 8));
    expect(laptop.text).toContain("Paired: Laptop (owner@example.test)");
    const desk = await pairOne(service, "Desk");

    const listed = (await service.run("devices")).text.split("\n");
    expect(listed[1]).toMatch(/^1 +Laptop +owner@example\.test +\d{4}-\d\d-\d\d \d\d:\d\d /);
    expect(listed[2]).toStartWith("2");
    expect((await service.run("list")).code).toBe(0);
    expect(await service.run("remove", "3")).toMatchObject({ code: 1 });
    expect(await service.run("remove", "nope")).toMatchObject({ code: 2 });

    expect((await service.run("remove", "1")).text).toBe("Removed Laptop. It has no access any more.");
    expect((await laptop.browser.get("/product/spaces")).status).toBe(403);
    expect((await desk.browser.get("/product/spaces")).status).toBe(200);

    const status = await service.run("status");
    expect(status.code).toBe(0);
    expect(status.text).toContain("Paired    1 browser");
    expect(status.text).toContain("Version   160.0.1.2");
    expect(status.text).toContain("ok    Answers on 127.0.0.1:");

    expect(await service.run("stop")).toEqual({ code: 0, text: "Stopping...\nStopped." });
    expect(await service.served).toBe(0);
    await expect(lstat(join(at.socketDirectory, "admin.sock"))).rejects.toThrow();

    // The log says who paired, and never a code, a key or a session.
    const log = await readFile(join(at.stateDirectory, "log"), "utf8");
    expect(log).toContain('"browser":"Desk"');
    expect((await stat(join(at.stateDirectory, "log"))).mode & 0o777).toBe(0o600);
    for (const secret of [desk.browser.token, printedLink(laptop.text), printedLink(desk.text)]) {
      expect(log).not.toContain(secret);
    }
  }, 30_000);

  test("answer Settings > Machines in one line of JSON, and remove by id", async () => {
    const service = await running();
    const json = async (...args: string[]) => JSON.parse((await service.run(...args)).text);
    expect(await json("devices", "--json")).toEqual([]);
    const laptop = await pairOne(service, "Laptop  two");
    await pairOne(service, "Desk");

    const listed = await json("devices", "--json") as Array<Record<string, unknown>>;
    expect(listed.map((device) => device.name)).toEqual(["Laptop  two", "Desk"]);
    expect(Object.keys(listed[0]!).sort()).toEqual(["id", "lastUsedAtMs", "login", "name", "pairedAtMs"]);
    const status = await json("status", "--json");
    expect(status).toMatchObject({ running: true, address: expect.stringMatching(/^127\.0\.0\.1:\d+$/) });
    expect(status.checks).toContainEqual({ ok: true, text: "Tailscale is on at 127.0.0.1" });

    expect((await service.run("remove", "--id", "nobody")).text).toBe("No browser was removed.");
    expect((await service.run("remove", "--id", String(listed[0]!.id))).text)
      .toBe("Removed Laptop  two. It has no access any more.");
    expect((await laptop.browser.get("/product/spaces")).status).toBe(403);
    await service.run("stop");
    await service.served;
    expect(await json("status", "--json")).toEqual({ running: false });
    // Also while it is stopped.
    expect((await service.run("remove", "--id", String(listed[1]!.id))).text)
      .toBe("Removed Desk. It has no access any more.");
    expect(await json("devices", "--json")).toEqual([]);
  }, 30_000);

  test("list and remove also while the service is stopped, so a lost laptop can always go", async () => {
    const service = await running();
    await pairOne(service, "Lost");
    await pairOne(service, "Kept");
    await service.run("stop");
    await service.served;

    expect((await service.run("devices")).text).toContain("Lost");
    expect((await service.run("remove", "1")).text).toBe("Removed Lost. It has no access any more.");
    const machineId = readMachineIdentity(join(at.stateDirectory, "machine.json"))!.machineId;
    const store = PairingStore.open({ path: join(at.stateDirectory, "devices.json"), machineId });
    expect(store.devices().map((device) => device.name)).toEqual(["Kept"]);
    expect((await service.run("remove", "--all")).text).toBe("Removed Kept. It has no access any more.");
    expect((await service.run("devices")).text).toStartWith("No browser is paired.");
    expect(await service.run("stop")).toEqual({ code: 0, text: "The service is not running." });
    expect((await service.run("pair")).text).toContain("The service is not running.");
  }, 30_000);

  test("still remove a browser after the runtime folder and its socket are gone", async () => {
    const service = await running();
    const laptop = await pairOne(service, "Lost");
    // As at the end of the last login of a user without lingering.
    await rm(at.runtime, { recursive: true });
    expect((await service.run("status")).text).toContain("Paired    1 browser");
    expect((await service.run("devices")).text).toContain("Lost");
    expect((await service.run("remove", "1")).text).toBe("Removed Lost. It has no access any more.");
    expect((await laptop.browser.get("/product/spaces")).status).toBe(403);
    await pairOne(service, "Found");
    expect((await service.run("stop")).text).toBe("Stopping...\nStopped.");
    expect(await service.served).toBe(0);
    await expect(lstat(join(at.stateDirectory, "admin.sock"))).rejects.toThrow();
  }, 30_000);

  test("say the same, with the process to stop, when no socket answers but the service runs", async () => {
    const service = start(fromSource, ["serve"], at);
    try {
      await service.wrote('"status":"started"');
      await rm(join(at.socketDirectory, "admin.sock"));
      await rm(join(at.stateDirectory, "admin.sock"));
      const expected = "The service is running (process " + service.child.pid +
        "), but its control socket does not answer.";
      for (const command of [["devices"], ["remove", "--all"], ["status"], ["pair"], ["stop"], ["serve"]]) {
        const result = await start(fromSource, command, at).done();
        expect({ command, code: result.code }).toEqual({ command, code: 1 });
        expect(result.err).toContain(expected);
        expect(result.err).toContain("kill " + service.child.pid);
      }
    } finally {
      service.child.kill("SIGTERM");
      await service.child.exited;
    }
  }, 60_000);

  test("say that the service already runs when `serve` is started again", async () => {
    const service = await running();
    expect(await service.run("serve")).toEqual({
      code: 1, text: "error: The service is already running. See `cloudchromium status`."
    });
    expect((await service.run("status")).code).toBe(0);
    await service.run("stop");
    await service.served;
  }, 30_000);

  test("say in `serve` that pairing can start, or why the browser does not start", async () => {
    const ready = await running();
    await until(() => ready.lines.includes("Ready. Run `cloudchromium pair`."));
    await ready.run("stop");
    await ready.served;

    await writeFile(at.browser, `#!/bin/sh
case "$*" in
  *--version*) echo "CloudChromium 160.0.1.2" ;;
  *) echo "CloudChromium: error while loading shared libraries: libgtk-3.so.0" >&2; exit 127 ;;
esac
`);
    const broken = await running();
    await until(() => broken.lines.some((line) => line.startsWith("CloudChromium does not start here:")));
    const sentence = broken.lines.find((line) => line.startsWith("CloudChromium does not start here:"))!;
    expect(sentence).toContain("libgtk-3.so.0");
    expect(sentence).toContain("Run `cloudchromium status`.");
    expect(await readFile(join(at.stateDirectory, "log"), "utf8")).toContain('"status":"browser_check_failed"');
    await broken.run("stop");
    await broken.served;
  }, 30_000);

  test("say what to fix when Tailscale is off, and refuse to pair without an address", async () => {
    let checks = 0;
    const service = await running({
      machine: {
        listenAddress: () => { checks += 1; return undefined; }, addressCheckMs: 20, noSandbox: uid === 0,
        runtimeFactory: fakeBrowser().factory
      },
      runTailscale: async () => JSON.stringify({ BackendState: "Stopped" })
    });
    const sentence = "Tailscale is off or signed out. Run: sudo tailscale up";
    await until(() => service.lines.includes(sentence) && checks > 10);
    // Once, however often the address is checked, and the log keeps its room for who paired.
    expect(service.lines.filter((line) => line === sentence)).toHaveLength(1);
    const log = await readFile(join(at.stateDirectory, "log"), "utf8");
    expect(log.match(/"status":"waiting_for_address"/g)).toHaveLength(1);
    const pair = await service.run("pair");
    expect(pair.code).toBe(1);
    expect(pair.text).toContain("no address to pair through");
    const status = await service.run("status");
    expect(status.code).toBe(1);
    expect(status.text).toContain("Address   none yet");
    expect(status.text).toContain("sudo tailscale up");
    await service.run("stop");
    await service.served;
  }, 30_000);

  test("say so once when Tailscale is missing or does not answer", async () => {
    let checks = 0;
    const missing = async (): Promise<string> => { throw new Error("tailscale_unavailable"); };
    const service = await running({
      machine: {
        listenAddress: () => { checks += 1; return missing(); }, addressCheckMs: 20, noSandbox: uid === 0,
        runtimeFactory: fakeBrowser().factory
      },
      runTailscale: missing
    });
    await until(() => service.lines.some((line) => line.startsWith("Tailscale is not installed")) && checks > 10);
    expect(service.lines.filter((line) => line.startsWith("Tailscale is not installed"))).toHaveLength(1);
    expect(service.lines.filter((line) => line.includes('"status":"address_check_failed"'))).toHaveLength(1);
    await service.run("stop");
    await service.served;
  }, 30_000);

  test("name the two Tailscale settings that keep browsers out", async () => {
    const service = await running({
      runTailscale: async (args) => args[0] === "status"
        ? JSON.stringify({ BackendState: "Running", TUN: true })
        : JSON.stringify({ ShieldsUp: true, NetfilterMode: 0 })
    });
    const status = await service.run("status");
    expect(status.text).toContain("sudo tailscale set --shields-up=false");
    expect(status.text).toContain("sudo tailscale set --netfilter-mode=on");
    await service.run("stop");
    await service.served;
  }, 30_000);

  test("refuse root, unknown words and the settings of other workers", async () => {
    const errors: string[] = [];
    const options: ProgramOptions = {
      environment: at.environment, write: () => undefined, writeError: (line) => errors.push(line)
    };
    const root = spyOn(process, "getuid").mockImplementation(() => 0);
    try {
      for (const command of ["serve", "pair", "devices", "status", "stop", "setup", "uninstall", "update"]) {
        expect(await main([command], options)).toBe(1);
      }
    } finally {
      root.mockRestore();
    }
    expect(errors[0]).toContain("Do not run cloudchromium as root");
    expect(await main([], options)).toBe(2);
    expect(await main(["install"], options)).toBe(2);
    expect(await main(["pair", "extra"], options)).toBe(2);
    expect(await main(["remove"], options)).toBe(2);

    errors.length = 0;
    expect(await main(["serve"], {
      ...options, allowRoot: true,
      environment: { ...at.environment, CLOUD_CHROME_AUTH_TOKEN: "x", CLOUD_CHROME_NO_SANDBOX: "1" }
    })).toBe(1);
    expect(errors[0]).toBe("Unset these settings, which belong to another kind of worker: " +
      "CLOUD_CHROME_NO_SANDBOX, CLOUD_CHROME_AUTH_TOKEN");
  });

  test("Ctrl+C on `pair` withdraws the code", async () => {
    const service = start(fromSource, ["serve"], at);
    try {
      await service.wrote('"status":"started"');
      const pair = start(fromSource, ["pair"], at);
      await pair.wrote("Waiting");
      pair.child.kill("SIGINT");
      const result = await pair.done();
      expect(result.code).toBe(130);
      expect(result.out).toContain("Cancelled. The code no longer works.");
      const { browser, code } = browserFor(printedLink(result.out));
      expect((await browser.redeem(code)).json).toEqual({ errorCode: "PAIRING_CODE_INVALID" });
      expect((await start(fromSource, ["stop"], at).done()).out).toContain("Stopped.");
      expect((await service.done()).code).toBe(0);
    } finally {
      service.child.kill("SIGTERM");
      await service.child.exited;
    }
  }, 60_000);
});
