// Design sections 2 and 3 over the real listener, with a stand-in for the browser.
import { afterEach, describe, expect, spyOn, test } from "bun:test";
import { X509Certificate } from "node:crypto";
import { mkdir, readFile, rm, writeFile } from "node:fs/promises";
import { join } from "node:path";
import { connect } from "node:tls";
import { parsePairingLink } from "@cloud-chrome/contracts";
import { machineIdOf } from "../src/auth/machine-identity";
import { PRODUCT_ROUTES } from "../src/auth/product-gateway";
import { PAIRED_ROUTES } from "../src/paired-front";
import { createPairedControlPlane, pairedConfigFromEnvironment } from "../src/paired-server";
import type { ChromiumRuntimeFactory } from "../src/space-runtime-manager";
import {
  call, clock, device, fakeBrowser, PAGE_TEXT, pairedMachine, picture, stateDirectory, until, type Clock, type PairedMachine
} from "./fixtures/paired";

const MINUTE = 60_000;
const DAY = 24 * 60 * MINUTE;
const OPERATOR = "operator-token-only-this-test-knows";

const cleanups: Array<() => Promise<unknown>> = [];
afterEach(async () => {
  for (const cleanup of cleanups.splice(0).reverse()) await cleanup();
});

async function start(overrides: Parameters<typeof pairedMachine>[2] = {}, time?: Clock): Promise<PairedMachine> {
  const state = await stateDirectory();
  cleanups.push(state.remove);
  return await again(state.directory, time, overrides);
}

async function again(
  directory: string, time?: Clock, overrides: Parameters<typeof pairedMachine>[2] = {}
): Promise<PairedMachine> {
  const machine = await pairedMachine(directory, time, overrides);
  cleanups.push(() => {
    for (const entry of machine.browser.held.splice(0)) entry.release();
    return machine.instance.stop();
  });
  return machine;
}

describe("pairing over the listener", () => {
  test("starts with no Space, shows its key, and takes a new browser from a link to a session", async () => {
    const machine = await start();
    const { instance } = machine;
    const info = await call(instance, "/machine");
    expect(info.json).toMatchObject({
      machineId: instance.machineId, name: "Test machine", protocol: 1, viewerProtocol: 1
    });
    expect(Math.abs(info.json.timeMs - Date.now())).toBeLessThan(5_000);

    const address = instance.address()!;
    const key = await new Promise<string>((resolve, reject) => {
      const socket = connect({ host: address.host, port: address.port, rejectUnauthorized: false }, () => {
        resolve(machineIdOf(new X509Certificate(socket.getPeerCertificate().raw).publicKey));
        socket.end();
      });
      socket.once("error", reject);
    });
    expect(key).toBe(instance.machineId);

    const made = instance.createPairingCode();
    expect(made.code).toMatch(/^[A-Z2-9]{4}-[A-Z2-9]{4}$/);
    const link = parsePairingLink(made.link.replace("127.0.0.1", "100.64.0.1"))!;
    expect(link).toMatchObject({ port: address.port, machineId: instance.machineId });

    const laptop = device(machine);
    expect((await laptop.redeem(made.code)).status).toBe(200);
    expect(machine.paired).toEqual([laptop.id]);
    // A lost reply: the same key asks again and nobody is told of a second pairing.
    expect((await laptop.redeem(made.code)).json).toEqual({ deviceId: laptop.id });
    expect(machine.paired).toHaveLength(1);
    expect((await device(machine).redeem(made.code)).json).toEqual({ errorCode: "PAIRING_CODE_INVALID" });

    const signedIn = await laptop.session();
    expect(signedIn.json).toMatchObject({ expiresInMs: 60 * MINUTE, renewed: false });
    expect((await laptop.get("/product/spaces")).json).toEqual([]);
    expect(instance.devices()).toMatchObject([{ name: "Laptop", login: "owner@example.test" }]);
  });

  test("lets exactly one of fifty browsers redeem a code", async () => {
    const machine = await start();
    const { code } = machine.instance.createPairingCode();
    const results = await Promise.all(Array.from({ length: 50 }, () => device(machine).redeem(code)));
    expect(results.filter((result) => result.status === 200)).toHaveLength(1);
    for (const result of results.filter((entry) => entry.status !== 200)) {
      expect(["PAIRING_CODE_INVALID", "RATE_LIMITED"]).toContain(result.json.errorCode);
    }
    expect(machine.instance.devices()).toHaveLength(1);
  });

  test("limits guesses, the machine question and challenges per login and minute", async () => {
    const machine = await start();
    const { instance, caller, time } = machine;
    const { code } = instance.createPairingCode();
    const laptop = device(machine);
    for (let index = 0; index < 10; index++) {
      expect((await laptop.redeem("22222222")).status).toBe(403);
    }
    const limited = await laptop.redeem(code);
    expect([limited.status, limited.json]).toEqual([429, { errorCode: "RATE_LIMITED" }]);
    // The next calendar minute takes it again.
    time.offsetMs += MINUTE;
    expect((await laptop.redeem(code)).status).toBe(200);

    time.offsetMs += MINUTE - (time.now() % MINUTE);
    for (const path of ["/machine", "/pair/challenge"]) {
      const options = path === "/machine" ? {} : { body: { deviceId: laptop.id } };
      for (let index = 0; index < 60; index++) {
        expect((await call(instance, path, options)).status).toBe(200);
      }
      expect((await call(instance, path, options)).status).toBe(429);
    }
    // Another login has its own count.
    caller.login = "tag:other";
    time.offsetMs += MINUTE + 1;
    expect((await call(instance, "/machine")).status).toBe(200);
  });

  test("serves only the listed routes, whatever the caller presents", async () => {
    const machine = await start({ operatorToken: OPERATOR });
    const laptop = await device(machine).pair();
    const paths = [
      "/", "/commands", "/healthz", "/screenshot", "/stream", "/recording/start", "/recording/stop", "/artifacts",
      "/artifacts/artifact-1", "/spaces", "/spaces/space-1/runtime", "/SKILL.md", "/transfers", "/transfers/t1",
      "/profile/save", "/profile/status", "/auth/x", "/pair", "/pair/redeem/", "/product", "/product/commands/",
      "/viewer", "/Machine",
      ...PRODUCT_ROUTES.keys(), ...PAIRED_ROUTES.keys()
    ];
    const credentials = {
      none: {}, operator: { bearer: OPERATOR }, paired: { bearer: laptop.token },
      // A header some proxies add; nothing may trust it.
      header: { headers: { "tailscale-user-login": "owner@example.test" } }
    };
    for (const path of new Set(paths)) {
      for (const method of ["GET", "POST", "PUT", "DELETE", "OPTIONS"]) {
        for (const [who, options] of Object.entries(credentials)) {
          // Leaving is the one request here that changes who is paired.
          if (path === "/pair/leave" && method === "POST" && who === "paired") continue;
          const response = await call(machine.instance, path, {
            ...options, method, ...(method === "POST" || method === "PUT" ? { body: {} } : {})
          });
          const at = [path, method, who, response.status];
          if (PAIRED_ROUTES.get(path) !== method) {
            expect(at.join(" ")).toBe([path, method, who, 404].join(" "));
          } else if (who === "operator") {
            expect(at).toEqual([path, method, who, 403]);
          } else if (who !== "paired" && (path.startsWith("/product/") ||
              path === "/viewer/session" || path === "/viewer/command")) {
            expect(at).toEqual([path, method, who, 403]);
            expect(response.json).toEqual({ errorCode: "NOT_AUTHORIZED" });
          } else {
            expect(response.status).not.toBe(404);
          }
          expect(response.text).not.toContain("space-");
          // No web page is ever told it may read an answer.
          expect(response.headers.get("access-control-allow-origin")).toBeNull();
        }
      }
    }
    // A /viewer/ws without a ticket is refused too.
    expect((await call(machine.instance, "/viewer/ws", { bearer: laptop.token })).status).toBe(401);
    expect(machine.browser.applied).toEqual([]);
    expect(machine.browser.state.launches).toBe(0);
  });

  test("refuses callers it does not know, other names, other origins and large or odd bodies", async () => {
    const machine = await start();
    const { instance, caller, time } = machine;
    const laptop = await device(machine).pair();
    const spaces = () => laptop.get("/product/spaces");
    // The answer about an address is kept for a minute.
    const asked = caller.asked;
    await spaces();
    expect(caller.asked).toBe(asked);

    for (const change of [() => { caller.login = undefined; }, () => { caller.fails = true; }]) {
      change();
      time.offsetMs += MINUTE + 1;
      const refusal = await spaces();
      expect([refusal.status, refusal.json]).toEqual([403, { errorCode: "CALLER_REFUSED" }]);
      expect((await call(instance, "/machine")).status).toBe(403);
      caller.login = "owner@example.test";
      caller.fails = false;
      time.offsetMs += 5_001;
      expect((await spaces()).status).toBe(200);
    }

    const port = instance.address()!.port;
    for (const host of ["evil.example", "localhost:" + port, "127.0.0.1", "127.0.0.1:1"]) {
      const response = await call(instance, "/product/spaces", { bearer: laptop.token, headers: { host } });
      expect([host, response.status]).toEqual([host, 403]);
    }
    for (const origin of ["https://evil.example", "null", "chrome-untrusted://cloud-tab", `https://127.0.0.1:${port}`]) {
      const response = await call(instance, "/product/spaces", { bearer: laptop.token, headers: { origin } });
      expect([origin, response.status]).toEqual([origin, 403]);
    }

    for (const path of ["/pair/redeem", "/pair/challenge", "/pair/session"]) {
      const large = await call(instance, path, { body: JSON.stringify({ deviceId: "x".repeat(4_096) }) });
      expect([large.status, large.json]).toEqual([400, { errorCode: "INVALID_ARGUMENT" }]);
      const form = await call(instance, path, {
        body: "{}", headers: { "content-type": "application/x-www-form-urlencoded" }
      });
      expect(form.status).toBe(400);
      expect((await call(instance, path, { body: "{" })).status).toBe(400);
    }
  });

  test("lets another account on this computer ask only what the machine is", async () => {
    const machine = await start({ isOwnAddress: (address) => address === "127.0.0.1" });
    const { instance } = machine;
    expect((await call(instance, "/machine")).status).toBe(200);
    for (const [path, options] of [
      ["/machine", { method: "POST", body: {} }], ["/pair/redeem", { body: {} }], ["/pair/challenge", { body: {} }],
      ["/product/spaces", {}], ["/healthz", {}]
    ] as const) {
      const response = await call(instance, path, options);
      expect([path, response.status, response.json]).toEqual([path, 403, { errorCode: "CALLER_REFUSED" }]);
    }
    // The program asks this way whether it answers, so the other accounts
    // cannot use that up.
    for (let index = 0; index < 100; index++) {
      expect((await call(instance, "/machine")).status).toBe(200);
    }
    expect(machine.caller.asked).toBe(0);
  });
});

describe("Spaces of a paired machine", () => {
  test("are made once for each browser profile, as cloud Spaces", async () => {
    const machine = await start();
    const laptop = await device(machine).pair();
    const profileId = crypto.randomUUID();
    const body = { profileId, name: "Work", color: "#336699" };
    const made = await Promise.all(Array.from({ length: 8 }, () => laptop.post("/product/profiles", body)));
    expect(new Set(made.map((entry) => entry.json.spaceId)).size).toBe(1);
    const other = await device(machine, "Desk").pair();
    expect((await other.post("/product/profiles", body)).json).toEqual(made[0]!.json);
    const listed = (await laptop.get("/product/spaces")).json;
    expect(listed).toHaveLength(1);
    expect(listed[0]).toMatchObject({ id: made[0]!.json.spaceId, profileRef: "profile-" + profileId, location: "cloud" });
    expect(listed[0].isDefault).toBeUndefined();
    for (const bad of [
      { ...body, profileId: "../../x" }, { ...body, profileId: profileId.toUpperCase() },
      { ...body, color: "red" }, { ...body, name: 1 }, { ...body, name: "x".repeat(1_025) }, {}
    ]) {
      expect((await laptop.post("/product/profiles", bad)).status).toBe(400);
    }
    expect((await laptop.get("/product/spaces")).json).toHaveLength(1);
  });

  test("run commands for every paired browser, web addresses only", async () => {
    const machine = await start();
    const laptop = await device(machine).pair();
    const desk = await device(machine, "Desk").pair();
    const space = await laptop.open();
    const first = await laptop.post("/product/commands", space.command("page.goto", { url: "https://example.test/a" }));
    expect(first.json.status).toBe("applied");
    const second = await desk.post("/product/commands", space.command("page.snapshot"));
    expect(second.json.result.text).toBe(PAGE_TEXT);
    for (const url of ["file:///etc/passwd", "javascript:alert(1)", "data:text/html,x", "chrome://settings"]) {
      const response = await laptop.post("/product/commands", space.command("page.goto", { url }));
      expect([url, response.status]).toEqual([url, 400]);
    }
    expect((await laptop.post("/product/commands", space.command("page.evaluate", { expression: "1" }))).status)
      .toBe(400);
  });

  test("give control back after the day-long lease ends, and after a stop", async () => {
    const machine = await start();
    const laptop = await device(machine).pair();
    const desk = await device(machine, "Desk").pair();
    const space = await laptop.open();
    machine.time.offsetMs += DAY + 1;
    // Sessions lasted an hour; both browsers sign in again.
    for (const browser of [laptop, desk]) expect((await browser.session(undefined)).status).toBe(200);
    const listed = async () => (await laptop.get("/product/spaces")).json[0];
    const expired = await listed();
    expect(expired.lease.expiresAtMs).toBeLessThan(machine.time.now());
    expect((await laptop.post("/product/commands", space.command("page.snapshot"))).json.status).toBe("failed");
    const taken = await laptop.post("/product/control", {
      spaceId: space.spaceId, operation: "takeover", expectedEpoch: expired.lease.epoch,
      expectedRuntimeGeneration: expired.runtimeGeneration
    });
    expect([taken.status, taken.json.holder, taken.json.heldByYou]).toEqual([200, "human", true]);
    // The other browser reads the new number and goes on; neither takes it from the other.
    const fresh = (await desk.get("/product/spaces")).json[0];
    const again = await desk.post("/product/commands",
      space.command("page.snapshot", {}, { expectedEpoch: fresh.lease.epoch }));
    expect(again.json.status).toBe("applied");
    expect((await desk.post("/product/control/view", { spaceId: space.spaceId })).status).toBe(200);

    const stopped = await laptop.post("/product/runtime", { spaceId: space.spaceId, action: "stop" });
    expect(stopped.json.runtimeState).toBe("stopped");
    expect((await laptop.post("/product/runtime", { spaceId: space.spaceId, action: "open" })).status).toBe(200);
    expect(machine.browser.state).toMatchObject({ launches: 2, stops: 1 });
  });

  test("keep no copies of commands, and drop an answer after its deadline", async () => {
    const machine = await start();
    const laptop = await device(machine).pair();
    const space = await laptop.open();
    const command = space.command("page.fill", { selector: "#p", text: "typed" },
      { deadlineMs: machine.time.now() + 5_000 });
    const first = await laptop.post("/product/commands", command);
    expect(first.json.status).toBe("applied");
    // Within the deadline the same command is answered from the record and not run again.
    expect((await laptop.post("/product/commands", command)).json).toEqual(first.json);
    expect(machine.browser.applied).toHaveLength(1);
    machine.time.offsetMs += 5_001;
    const late = await laptop.post("/product/commands", command);
    expect(late.json).toMatchObject({ status: "failed" });
    expect(late.json.errorCode).toBe("DEADLINE_EXCEEDED");
    expect(late.text).not.toContain(PAGE_TEXT);
    expect(machine.browser.applied).toHaveLength(1);
  });

  test("take a command's deadline by the machine's clock", async () => {
    const time = clock();
    time.offsetMs = 2 * MINUTE;
    const machine = await start({}, time);
    const laptop = await device(machine).pair();
    const space = await laptop.open();
    const byOwnClock = space.command("page.snapshot", {}, { deadlineMs: Date.now() + 30_000 });
    expect((await laptop.post("/product/commands", byOwnClock)).json.errorCode).toBe("DEADLINE_EXCEEDED");
    const { timeMs } = (await call(machine.instance, "/machine")).json;
    const byMachineClock = space.command("page.snapshot", {}, { deadlineMs: timeMs + 30_000 });
    expect((await laptop.post("/product/commands", byMachineClock)).json.status).toBe("applied");
  });

  test("do not cut off a command that takes longer than the server's usual wait", async () => {
    const machine = await start();
    const laptop = await device(machine).pair();
    const space = await laptop.open();
    const slow = [
      laptop.post("/product/commands",
        space.command("page.goto", { url: "https://example.test/hold" }, { deadlineMs: Date.now() + 55_000 })),
      laptop.post("/viewer/command",
        space.command("page.viewer_state", { hold: true }, { deadlineMs: Date.now() + 55_000 }))
    ];
    await until(() => machine.browser.held.length === 2);
    await Bun.sleep(32_000);
    for (const entry of machine.browser.held.splice(0)) entry.release();
    for (const response of await Promise.all(slow)) {
      expect([response.status, response.json.status]).toEqual([200, "applied"]);
    }
  }, 60_000);
});

async function watch(machine: PairedMachine, browser: ReturnType<typeof device>,
  space: Awaited<ReturnType<ReturnType<typeof device>["open"]>>) {
  const viewer = await browser.post("/viewer/session",
    space.command("page.stream", { frameProtocol: "document-jpeg-v1" }));
  if (viewer.status !== 201) throw new Error("viewer " + viewer.status + " " + viewer.text);
  const open = picture(machine.instance, viewer.json.ticket);
  await until(() => open.seen.frames > 0);
  return open;
}

describe("the live picture", () => {
  test("opens once for a ticket, and only for the cloud tab's own page or no page", async () => {
    const machine = await start();
    const laptop = await device(machine).pair();
    const space = await laptop.open();
    const ticket = async () => (await laptop.post("/viewer/session",
      space.command("page.stream", { frameProtocol: "document-jpeg-v1" }))).json.ticket as string;
    const refused = async (value: string, headers: Record<string, string>) => {
      const socket = picture(machine.instance, value, headers);
      await until(() => socket.seen.closed !== undefined);
      expect(socket.seen.frames).toBe(0);
    };
    const value = await ticket();
    for (const origin of ["https://evil.example", "null", "chrome://settings"]) {
      await refused(value, { origin });
    }
    const native = picture(machine.instance, value, {});
    await until(() => native.seen.frames > 0);
    await refused(value, { origin: "chrome-untrusted://cloud-tab" });
    native.socket.close();
    machine.caller.login = undefined;
    machine.time.offsetMs += MINUTE + 1;
    const later = await ticket().catch(() => undefined);
    expect(later).toBeUndefined();
  });
});

describe("sessions", () => {
  test("last past their first hour when renewed, and end with it otherwise", async () => {
    const machine = await start();
    const { time, browser } = machine;
    const renewing = await device(machine).pair();
    const lapsing = await device(machine, "Desk").pair();
    const space = await renewing.open();
    // Half a minute before the hour ends: a picture each, and a command each.
    time.offsetMs += 59 * MINUTE + 30_000;
    const kept = await watch(machine, renewing, space);
    const lost = await watch(machine, lapsing, space);
    const command = space.command("page.click", { selector: "#a" }, { deadlineMs: time.now() + 60_000 });
    const lapsingCommand = space.command("page.snapshot");
    expect((await lapsing.post("/product/commands", lapsingCommand)).json.status).toBe("applied");

    const before = renewing.token;
    const first = await renewing.post("/product/commands", command);
    time.offsetMs += 10_000;
    const renewed = await renewing.session();
    expect(renewed.json).toMatchObject({ renewed: true, expiresInMs: 60 * MINUTE, token: before });
    // Ten seconds past the hour, the command is still within its deadline.
    time.offsetMs += 30_000;
    expect((await renewing.post("/product/commands", command)).json).toEqual(first.json);
    expect(browser.applied.filter((entry) => entry.method === "page.click")).toHaveLength(1);
    time.offsetMs += MINUTE;

    await until(() => lost.seen.closed !== undefined);
    expect(lost.seen.closed).toBe(1012);
    const frames = kept.seen.frames;
    await Bun.sleep(1_200);
    expect(kept.seen.closed).toBeUndefined();
    expect(kept.seen.frames).toBeGreaterThan(frames);
    expect((await renewing.get("/product/spaces")).status).toBe(200);
    expect((await lapsing.get("/product/spaces")).status).toBe(403);
    kept.socket.close();
  }, 30_000);

  test("are one per browser; renewal needs that browser's own bearer", async () => {
    const machine = await start();
    const laptop = await device(machine).pair();
    const desk = await device(machine, "Desk").pair();
    const space = await laptop.open();
    const watching = await watch(machine, laptop, space);
    const old = laptop.token;
    // Without the old bearer this is a new session, and the old one ends.
    const fresh = await call(machine.instance, "/pair/session", { body: await laptop.sessionBody() });
    expect(fresh.json.renewed).toBe(false);
    expect(fresh.json.token).not.toBe(old);
    await until(() => watching.seen.closed !== undefined);
    expect((await call(machine.instance, "/product/spaces", { bearer: old })).status).toBe(403);

    const withOthers = await call(machine.instance, "/pair/session", {
      body: await laptop.sessionBody(), bearer: desk.token
    });
    expect(withOthers.json.renewed).toBe(false);
    expect(withOthers.json.token).not.toBe(desk.token);
    expect((await desk.get("/product/spaces")).status).toBe(200);
  });
});

describe("removal", () => {
  test("ends a browser's live access within a second and leaves the others alone", async () => {
    const machine = await start();
    const { browser } = machine;
    const laptop = await device(machine).pair();
    const desk = await device(machine, "Desk").pair();
    const space = await laptop.open();
    const watching = await watch(machine, laptop, space);
    const staying = await watch(machine, desk, space);
    const ticket = (await laptop.post("/viewer/session",
      space.command("page.stream", { frameProtocol: "document-jpeg-v1" }))).json.ticket;

    const running = laptop.post("/product/commands",
      space.command("page.goto", { url: "https://example.test/hold" }));
    await until(() => browser.held.length === 1);
    const queued = laptop.post("/product/commands", space.command("page.click", { selector: "#queued" }));
    await Bun.sleep(100);

    const removedAt = performance.now();
    expect(machine.instance.removeDevice(laptop.id)).toEqual({ removed: true, persisted: true });
    expect(machine.removed).toEqual([laptop.id]);
    await until(() => watching.seen.closed !== undefined);
    expect(watching.seen.closedAtMs - removedAt).toBeLessThan(1_000);
    expect(watching.seen.closed).toBe(1012);

    browser.held.splice(0)[0]!.release();
    for (const response of [await running, await queued]) {
      expect(response.text).not.toContain(PAGE_TEXT);
      expect(response.json.status).not.toBe("applied");
    }
    expect(browser.applied.map((entry) => entry.method)).not.toContain("page.click");

    const refused = picture(machine.instance, ticket);
    await until(() => refused.seen.closed !== undefined);
    expect(refused.seen.frames).toBe(0);
    expect((await laptop.get("/product/spaces")).status).toBe(403);
    const challenge = await call(machine.instance, "/pair/challenge", { body: { deviceId: laptop.id } });
    expect([challenge.status, challenge.json]).toEqual([403, { errorCode: "DEVICE_REMOVED" }]);

    // The other browser keeps its picture, its session and the lease as it was.
    const frames = staying.seen.frames;
    await Bun.sleep(600);
    expect(staying.seen.frames).toBeGreaterThan(frames);
    const listed = (await desk.get("/product/spaces")).json[0];
    expect(listed.lease).toMatchObject({ epoch: space.lease.epoch, heldByYou: true });
    expect((await desk.post("/product/commands", space.command("page.snapshot"))).json.status).toBe("applied");
    staying.socket.close();
  });

  test("ends access even when it cannot be written down, and says so", async () => {
    const machine = await start();
    const laptop = await device(machine).pair();
    const space = await laptop.open();
    const watching = await watch(machine, laptop, space);
    const devices = join(machine.directory, "devices.json");
    await rm(devices);
    await mkdir(join(devices, "in-the-way"), { recursive: true });
    expect(machine.instance.removeDevice(laptop.id)).toEqual({ removed: true, persisted: false });
    await until(() => watching.seen.closed !== undefined, 1_000);
    expect((await laptop.get("/product/spaces")).status).toBe(403);
    await rm(devices, { recursive: true });
  });

  test("by the browser itself answers, and then nothing of it works", async () => {
    const machine = await start();
    const laptop = await device(machine).pair();
    const bearer = laptop.token;
    expect((await call(machine.instance, "/pair/leave", { method: "POST" })).status).toBe(403);
    const left = await call(machine.instance, "/pair/leave", { method: "POST", bearer });
    expect(left.json).toEqual({ removed: true, persisted: true });
    expect(machine.removed).toEqual([laptop.id]);
    expect(machine.instance.devices()).toEqual([]);
    expect((await laptop.get("/product/spaces")).status).toBe(403);
    expect((await call(machine.instance, "/pair/leave", { method: "POST", bearer })).status).toBe(403);
  });

  test("happens by itself after thirty days without use", async () => {
    const machine = await start();
    const laptop = await device(machine).pair();
    machine.time.offsetMs += 30 * DAY;
    const challenge = await call(machine.instance, "/pair/challenge", { body: { deviceId: laptop.id } });
    expect([challenge.status, challenge.json]).toEqual([403, { errorCode: "DEVICE_REMOVED" }]);
    expect((await laptop.get("/product/spaces")).status).toBe(403);
    expect(machine.instance.devices()).toEqual([]);
  });
});

describe("restarts and damaged state", () => {
  test("keep the machine, its port, its browsers and its Spaces, and drop sessions and codes", async () => {
    const machine = await start();
    const laptop = await device(machine).pair();
    const profileId = crypto.randomUUID();
    const space = await laptop.open(profileId);
    const unused = machine.instance.createPairingCode().code;
    const { machineId } = machine.instance;
    const port = machine.instance.address()!.port;
    const bearer = laptop.token;
    await machine.instance.stop();
    expect(machine.browser.state.stops).toBe(1);

    const restarted = await again(machine.directory);
    expect(restarted.instance.machineId).toBe(machineId);
    expect(restarted.instance.address()).toEqual({ host: "127.0.0.1", port });
    expect((await call(restarted.instance, "/product/spaces", { bearer })).status).toBe(403);
    const newcomer = await device(restarted).redeem(unused);
    expect(newcomer.json).toEqual({ errorCode: "PAIRING_CODE_INVALID" });
    expect(restarted.instance.devices()).toMatchObject([{ id: laptop.id }]);
    // Signing in again is the browser's own business; here it pairs the same machine anew.
    const desk = await device(restarted, "Desk").pair();
    const listed = (await desk.get("/product/spaces")).json;
    expect(listed).toMatchObject([{ id: space.spaceId, profileRef: "profile-" + profileId, location: "cloud" }]);
    expect((await desk.open(profileId)).spaceId).toBe(space.spaceId);
  });

  test("never make a new key over saved state, and never start over damaged files", async () => {
    const machine = await start();
    await device(machine).pair();
    const { directory } = machine;
    await machine.instance.stop();
    const config = { stateDirectory: directory, chromeBinary: "/no/browser", listenAddress: () => undefined };

    const devices = join(directory, "devices.json");
    const saved = await readFile(devices, "utf8");
    await writeFile(devices, saved.slice(0, -5));
    await expect(createPairedControlPlane(config)).rejects.toThrow("paired_devices_damaged");
    expect(await readFile(devices, "utf8")).toBe(saved.slice(0, -5));
    await writeFile(devices, saved);

    await rm(join(directory, "machine.json"));
    await expect(createPairedControlPlane(config)).rejects.toThrow("machine_identity_missing");
    await expect(readFile(join(directory, "machine.json"))).rejects.toThrow();
  });

  test("allow one service for one folder", async () => {
    const machine = await start();
    await expect(createPairedControlPlane({
      stateDirectory: machine.directory, chromeBinary: "/no/browser", listenAddress: () => undefined
    })).rejects.toThrow();
    expect((await call(machine.instance, "/machine")).status).toBe(200);
  });
});

describe("the listener's address", () => {
  test("is followed when it goes and comes back, without restarting anything", async () => {
    let address: string | undefined = "127.0.0.1";
    let fails = false;
    const machine = await start({
      listenAddress: () => {
        if (fails) throw new Error("tailscale did not answer");
        return address;
      }
    });
    const laptop = await device(machine).pair();
    await laptop.open();
    const port = machine.instance.address()!.port;

    fails = true;
    await machine.instance.checkAddress();
    expect((await laptop.get("/product/spaces")).status).toBe(200);
    fails = false;

    address = undefined;
    await machine.instance.checkAddress();
    expect(machine.instance.address()).toBeUndefined();
    expect(() => machine.instance.createPairingCode()).toThrow("machine_not_listening");
    await expect(fetch(`https://127.0.0.1:${port}/machine`, { tls: { rejectUnauthorized: false } })).rejects.toThrow();

    // Every address is never an answer.
    for (const bad of ["0.0.0.0", "::", "localhost"]) {
      address = bad;
      await machine.instance.checkAddress();
      expect(machine.instance.address()).toBeUndefined();
    }

    address = "127.0.0.1";
    await machine.instance.checkAddress();
    expect(machine.instance.address()).toEqual({ host: "127.0.0.1", port });
    expect((await laptop.get("/product/spaces")).status).toBe(200);
    expect(machine.browser.state).toMatchObject({ launches: 1, stops: 0 });
  });

  test("takes the next port only while the machine has none", async () => {
    const taken = Bun.serve({ hostname: "127.0.0.1", port: 0, fetch: () => new Response("other") });
    cleanups.push(() => taken.stop(true));
    const machine = await start({ port: taken.port });
    const port = machine.instance.address()!.port;
    expect(port).toBeGreaterThan(taken.port!);
    expect(port).toBeLessThan(taken.port! + 20);
    await machine.instance.stop();

    const other = Bun.serve({ hostname: "127.0.0.1", port, fetch: () => new Response("other") });
    let held = true;
    cleanups.push(async () => { if (held) await other.stop(true); });
    const restarted = await again(machine.directory);
    expect(restarted.instance.address()).toBeUndefined();
    expect(restarted.logs).toContainEqual({ service: "cloudchromium-machine", status: "port_in_use", port });
    await other.stop(true);
    held = false;
    await restarted.instance.checkAddress();
    expect(restarted.instance.address()?.port).toBe(port);
  });

  test("is logged when it changes, not at every check", async () => {
    let address: string | undefined;
    let fails = false;
    const seen: string[] = [];
    const machine = await start({
      listenAddress: () => {
        if (fails) throw new Error("tailscale did not answer");
        return address;
      },
      onAddressChecked: (state) => { seen.push(state.status); }
    });
    const check = async () => {
      for (let index = 0; index < 3; index += 1) await machine.instance.checkAddress();
    };
    await check();
    fails = true;
    await check();
    fails = false;
    address = "127.0.0.1";
    await check();
    fails = true;
    await check();
    fails = false;
    await check();
    expect(machine.logs.map((entry) => entry.status)).toEqual([
      "waiting_for_address", "address_check_failed", "listening", "address_check_failed", "listening"
    ]);
    // The listener of the check hears every one, the first check at start included.
    expect(seen).toHaveLength(16);
  });
});

/** A fake browser whose exit a test decides, and whose tabs can be read. */
function exiting() {
  const browser = fakeBrowser();
  const made: Array<{ exit: (code: number) => void; saves: number }> = [];
  const state = { startFails: undefined as Error | undefined, saveHangs: false };
  const factory: ChromiumRuntimeFactory = async (config) => {
    if (state.startFails !== undefined) throw state.startFails;
    const runtime = await browser.factory(config);
    let exit!: (code: number) => void;
    const exited = new Promise<number>((resolve) => { exit = resolve; });
    const entry = { exit, saves: 0 };
    made.push(entry);
    return {
      ...runtime,
      exited,
      async captureTabCheckpoint(spaceId: string, runtimeGeneration: number, profileRef: string) {
        entry.saves += 1;
        if (state.saveHangs) await new Promise(() => undefined);
        return { spaceId, profileRef, runtimeGeneration, pages: [], activePageId: null, nextPageNumber: 2 };
      }
    };
  };
  return { browser, factory, made, state };
}

describe("a browser that fails", () => {
  test("is named in the log when it does not start and when it ends, without a page address", async () => {
    const fake = exiting();
    const machine = await start({ runtimeFactory: fake.factory });
    const laptop = await device(machine).pair();
    fake.state.startFails = new Error("chromium_exited_before_devtools_ready");
    const made = await laptop.post("/product/profiles", {
      profileId: crypto.randomUUID(), name: "Work", color: "#336699"
    });
    const spaceId = made.json.spaceId as string;
    const open = () => laptop.post("/product/runtime", { spaceId, action: "open" });
    expect((await open()).status).toBe(503);
    fake.state.startFails = new Error("cannot open /home/someone/private: https://secret.example/");
    expect((await open()).status).toBe(503);
    const failed = machine.logs.filter((entry) => entry.status === "browser_start_failed");
    expect(failed).toEqual([
      { service: "cloudchromium-machine", status: "browser_start_failed", spaceId,
        reason: "chromium_exited_before_devtools_ready" },
      { service: "cloudchromium-machine", status: "browser_start_failed", spaceId, reason: "unknown" }
    ]);

    fake.state.startFails = undefined;
    expect((await open()).status).toBe(200);
    fake.made[0]!.exit(1);
    await until(() => machine.logs.some((entry) => entry.status === "browser_exited"));
    expect(machine.logs).toContainEqual(
      { service: "cloudchromium-machine", status: "browser_exited", spaceId, exitCode: 1 });
  });

  test("has no tabs read from it once it is gone, and its Space opens again", async () => {
    const fake = exiting();
    const machine = await start({ runtimeFactory: fake.factory });
    const laptop = await device(machine).pair();
    const space = await laptop.open();
    const saves = fake.made[0]!.saves;
    fake.made[0]!.exit(1);
    await until(() => fake.browser.state.stops === 1);
    expect(fake.made[0]!.saves).toBe(saves);
    expect((await laptop.post("/product/runtime", { spaceId: space.spaceId, action: "open" })).status).toBe(200);
    expect(fake.made).toHaveLength(2);
  });
});

describe("stopping the service", () => {
  test("does not wait for commands under way, and gives each Space's tab save a short time at once", async () => {
    const fake = exiting();
    const machine = await start({ runtimeFactory: fake.factory, shutdownSaveTimeoutMs: 600 });
    const laptop = await device(machine).pair();
    const spaces = [await laptop.open(), await laptop.open()];
    const commands = spaces.map((space) =>
      laptop.post("/product/commands", space.command("page.goto", { url: "http://hold.example/" }))
        .catch(() => undefined));
    await until(() => fake.browser.held.length === 2);
    fake.state.saveHangs = true;
    const saves = fake.made.map((entry) => entry.saves);
    const started = performance.now();
    await machine.instance.stop();
    const tookMs = performance.now() - started;
    expect(tookMs).toBeGreaterThanOrEqual(550);
    // One after the other would take twice the time.
    expect(tookMs).toBeLessThan(1_100);
    expect(fake.made.map((entry) => entry.saves)).toEqual(saves.map((count) => count + 1));
    expect(fake.browser.state.stops).toBe(2);
    await Promise.all(commands);
  }, 20_000);
});

describe("what is written out", () => {
  test("never holds a code, a challenge or a bearer", async () => {
    const written: string[] = [];
    const spies = (["log", "info", "warn", "error", "debug"] as const).map((name) =>
      spyOn(console, name).mockImplementation((...values: unknown[]) => { written.push(String(values)); }));
    const secrets: string[] = [];
    try {
      const machine = await start();
      const laptop = device(machine);
      const { code, link } = machine.instance.createPairingCode();
      secrets.push(code, code.replace("-", ""), link);
      await laptop.redeem("22222222");
      await laptop.redeem(code);
      const body = await laptop.sessionBody();
      secrets.push(body.challenge);
      await call(machine.instance, "/pair/session", { body: { ...body, signature: body.signature.replace(/^./, "A") } });
      await laptop.session();
      secrets.push(laptop.token);
      const space = await laptop.open();
      const watching = await watch(machine, laptop, space);
      machine.instance.removeDevice(laptop.id);
      await until(() => watching.seen.closed !== undefined);
      await machine.instance.stop();
      const state = await readFile(join(machine.directory, "state.json"), "utf8");
      const devices = await readFile(join(machine.directory, "devices.json"), "utf8");
      written.push(JSON.stringify(machine.logs), state, devices);
    } finally {
      for (const spy of spies) spy.mockRestore();
    }
    for (const secret of secrets) {
      expect(written.join("\n")).not.toContain(secret);
    }
  });
});

describe("paired mode's settings", () => {
  const base = { CLOUD_CHROME_CHROME_BINARY: "/opt/x/chrome", HOME: "/home/someone" };

  test("keep its state in the user's own state folder", () => {
    expect(pairedConfigFromEnvironment(base)).toEqual({
      stateDirectory: "/home/someone/.local/state/cloudchromium-machine", chromeBinary: "/opt/x/chrome"
    });
    expect(pairedConfigFromEnvironment({ ...base, XDG_STATE_HOME: "/s" }).stateDirectory)
      .toBe("/s/cloudchromium-machine");
  });

  test("take no setting that belongs to another mode or turns a check off", () => {
    for (const setting of [
      "CLOUD_CHROME_NO_SANDBOX", "CLOUD_CHROME_AUTH_TOKEN", "CLOUD_CHROME_CONTROL_HOST",
      "CLOUD_CHROME_AUTH_DATABASE_URL", "CLOUD_CHROME_SANDBOX_ID", "CLOUD_CHROME_LAUNCHER_ORIGIN",
      "CLOUD_CHROME_OIDC_ISSUER", "CLOUD_CHROME_NATIVE_BRIDGE_TOKEN"
    ]) {
      expect(() => pairedConfigFromEnvironment({ ...base, [setting]: "x" })).toThrow("paired_mode_refuses_settings");
    }
    expect(() => pairedConfigFromEnvironment({ HOME: "/h" })).toThrow("CLOUD_CHROME_CHROME_BINARY");
  });

});
