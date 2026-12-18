import { describe, expect, test } from "bun:test";
import { memoryAdapter } from "better-auth/adapters/memory";
import {
  BetterAuthLoginProvider,
  createProductAuthRoutes,
  createProductBetterAuth,
  DEFAULT_LOOPBACK_REDIRECT,
  MemoryProductSessionStore
} from "@cloud-chrome/auth";
import {
  BRIDGE_FILE_PREFIX,
  createLauncherHandler,
  installKey,
  Launcher,
  MemoryInstallRegistry,
  MemorySandboxRegistry,
  nativeBridgeToken,
  sandboxSecret,
  BoatApiError,
  type BoatApi,
  type BoatCommand,
  type BoatCreateInput,
  type SyncStore,
  type BoatSandbox
} from "../src";

const ORIGIN = "https://launcher.example.test";
const SECRET = "auth-secret-that-is-at-least-32-characters";
const LAUNCHER_SECRET = "launcher-secret-that-is-at-least-32-chars";
const CRON = "cron-secret-0123456789";

class FakeBoat implements BoatApi {
  readonly sandboxes = new Map<string, BoatSandbox>();
  readonly commands: Array<{ id: string; command: BoatCommand }> = [];
  readonly creates: BoatCreateInput[] = [];
  readonly hosted = new Set<string>();
  private counter = 0;

  async create(input: BoatCreateInput): Promise<BoatSandbox> {
    this.creates.push(input);
    this.counter += 1;
    const sandbox = { id: "bx_fake" + String(this.counter).padStart(4, "0"), state: "provisioning" };
    this.sandboxes.set(sandbox.id, sandbox);
    return { ...sandbox };
  }
  async get(id: string) {
    const sandbox = this.sandboxes.get(id);
    return sandbox === undefined ? undefined : { ...sandbox };
  }
  async resume(id: string) { this.sandboxes.get(id)!.state = "provisioning"; }
  async stop(id: string) { this.sandboxes.get(id)!.state = "archiving"; }
  async run(id: string, command: BoatCommand) { this.commands.push({ id, command }); }
  async delete(id: string) { this.sandboxes.delete(id); }
  async host(id: string) { this.hosted.add(id); return "https://" + id.replace("_", "-") + "-8787.on.boat.dev"; }
  set(id: string, state: string) { this.sandboxes.get(id)!.state = state; }
}

interface World {
  boat: FakeBoat;
  registry: MemorySandboxRegistry;
  healthy: Set<string>;
  clock: { now: number };
  handle: (request: Request) => Promise<Response | undefined>;
  provider: BetterAuthLoginProvider;
  launcher: Launcher;
  installs: MemoryInstallRegistry;
}

function world(maxRunning = 3, installDailyCap = 50, sync?: SyncStore): World {
  const boat = new FakeBoat();
  const registry = new MemorySandboxRegistry();
  const healthy = new Set<string>();
  const clock = { now: Date.parse("2026-12-10T12:00:00Z") };
  const auth = createProductBetterAuth({
    publicOrigin: ORIGIN, secret: SECRET, signUpAllowlist: ["*"],
    database: memoryAdapter({ user: [], session: [], account: [], verification: [] })
  });
  const provider = new BetterAuthLoginProvider({ publicOrigin: ORIGIN, sessions: new MemoryProductSessionStore() });
  const fakeFetch = (async (input: string | URL | Request) => {
    const url = new URL(input instanceof Request ? input.url : input);
    return new Response(null, { status: healthy.has(url.origin) ? 200 : 502 });
  }) as typeof fetch;
  const launcher = new Launcher({
    registry, boat, launcherSecret: LAUNCHER_SECRET, launcherOrigin: ORIGIN, goldenSnapshot: "golden",
    maxRunning, fetch: fakeFetch, now: () => clock.now
  });
  const installs = new MemoryInstallRegistry();
  const handle = createLauncherHandler({
    provider, launcher, cronSecret: CRON, installs, installDailyCap, ...(sync === undefined ? {} : { sync }),
    authRoutes: createProductAuthRoutes({ auth, provider, publicOrigin: ORIGIN, signUpOpen: true })
  });
  return { boat, registry, healthy, clock, handle, provider, launcher, installs };
}

let ip = 0;
function request(path: string, init: { method?: string; body?: unknown; bearer?: string; cookie?: string } = {}): Request {
  ip += 1;
  const headers: Record<string, string> = { origin: ORIGIN, "x-forwarded-for": "203.0.113." + (ip % 250) };
  if (init.body !== undefined) headers["content-type"] = "application/json";
  if (init.bearer) headers.authorization = "Bearer " + init.bearer;
  if (init.cookie) headers.cookie = init.cookie;
  return new Request(ORIGIN + path, {
    method: init.method ?? (init.body === undefined ? "GET" : "POST"),
    headers,
    ...(init.body === undefined ? {} : { body: JSON.stringify(init.body) })
  });
}

async function call(w: World, path: string, init: Parameters<typeof request>[1] = {}) {
  const response = (await w.handle(request(path, init)))!;
  return { status: response.status, body: await response.json() as Record<string, any> };
}

/** The CLI's loopback sign-in, driven through the launcher's own HTTP routes. */
async function signIn(w: World, email: string): Promise<{ token: string; subjectId: string; userId: string }> {
  const signUp = (await w.handle(request("/auth/api/sign-up/email",
    { body: { email, password: "correct horse battery", name: "T" } })))!;
  expect(signUp.status).toBe(200);
  const cookie = signUp.headers.getSetCookie().map((c) => c.split(";")[0]).join("; ");
  const start = await call(w, "/api/product/login/start", { body: { redirectUri: DEFAULT_LOOPBACK_REDIRECT } });
  expect(start.status).toBe(201);
  expect(start.body.authorizationUrl.startsWith(ORIGIN + "/auth/")).toBe(true);
  const decision = await call(w, "/auth/authorize", { body: { flow: start.body.flowId, decision: "allow" }, cookie });
  const callback = new URL(decision.body.redirectTo);
  const complete = await call(w, "/api/product/login/complete", { body: {
    flowId: start.body.flowId, state: start.body.state, redirectUri: DEFAULT_LOOPBACK_REDIRECT,
    code: callback.searchParams.get("code")
  } });
  expect(complete.status).toBe(201);
  const subjectId = complete.body.subjectId as string;
  return { token: complete.body.sessionId, subjectId, userId: w.provider.userIdFor(subjectId)! };
}

async function startUntilRunning(w: World, token: string): Promise<{ workerOrigin: string; sandboxId: string; polls: number }> {
  for (let polls = 1; polls <= 20; polls += 1) {
    const status = await call(w, "/api/sandbox", { method: "POST", bearer: token });
    expect(status.status).toBe(200);
    if (status.body.state === "running") {
      const sandboxId = [...w.boat.sandboxes.keys()].find((id) => status.body.workerOrigin.includes(id.replace("_", "-")))!;
      return { workerOrigin: status.body.workerOrigin, sandboxId, polls };
    }
    expect(status.body.state).toBe("starting");
    // Simulate boat and the worker making progress between polls.
    for (const sandbox of w.boat.sandboxes.values()) {
      if (sandbox.state === "provisioning") sandbox.state = "idle";
      if (sandbox.state === "archiving") sandbox.state = "archived";
    }
    for (const { id } of w.boat.commands) {
      w.healthy.add("https://" + id.replace("_", "-") + "-8787.on.boat.dev");
    }
  }
  throw new Error("never running");
}

describe("launcher", () => {
  test("sign-in, waitlist, approval, create, worker start and running", async () => {
    const w = world();
    const alice = await signIn(w, "alice@example.test");
    expect(alice.subjectId).toBe(ORIGIN + "/auth#" + encodeURIComponent(alice.userId));
    expect((await call(w, "/api/sandbox", { method: "POST", bearer: alice.token })).body).toEqual({ state: "waitlist" });
    expect(w.boat.creates).toHaveLength(0);

    await w.registry.approve(alice.userId, w.clock.now);
    const run = await startUntilRunning(w, alice.token);
    expect(w.boat.creates).toHaveLength(1);
    expect(w.boat.creates[0]).toMatchObject({ from: "golden", type: "small", idempotencyKey: "cloudchromium-" + alice.userId + "-0" });
    expect(w.boat.hosted.has(run.sandboxId)).toBe(true);
    expect(w.boat.commands).toHaveLength(1);
    const env = w.boat.commands[0]!.command.env!;
    expect(w.boat.commands[0]!.command.detached).toBe(true);
    expect(env.CLOUD_CHROME_PRINCIPAL_ID).toBe(alice.subjectId);
    expect(env.CLOUD_CHROME_SANDBOX_ID).toBe(run.sandboxId);
    expect(env.CLOUD_CHROME_SANDBOX_SECRET).toBe(await sandboxSecret(LAUNCHER_SECRET, run.sandboxId));
    expect(env.CLOUD_CHROME_LAUNCHER_ORIGIN).toBe(ORIGIN);

    // Running is stable and makes no further boat calls.
    const again = await call(w, "/api/sandbox", { method: "POST", bearer: alice.token });
    expect(again.body).toEqual({
      state: "running", workerOrigin: run.workerOrigin, nativeBridgeToken: w.boat.commands[0]!.command.env!.CLOUD_CHROME_BRIDGE_VALUE,
      subjectId: alice.subjectId
    });
    // The bridge credential goes to a private file before the worker starts.
    expect(w.boat.commands[0]!.command.command.startsWith(BRIDGE_FILE_PREFIX)).toBe(true);
    expect(w.boat.commands).toHaveLength(1);
    expect((await call(w, "/api/sandbox", { bearer: alice.token })).body.state).toBe("running");
  });

  test("an install registers, waits for approval, then gets its own sandbox", async () => {
    const w = world();
    const registered = await call(w, "/api/installs", { method: "POST" });
    expect(registered.status).toBe(201);
    const { installId, installToken } = registered.body as { installId: string; installToken: string };
    expect(installId).toMatch(/^[0-9a-f-]{36}$/);
    expect(installToken).toMatch(/^cci_[A-Za-z0-9_-]{43}$/);

    expect((await call(w, "/api/sandbox", { method: "POST", bearer: installToken })).body).toEqual({ state: "waitlist" });
    expect(w.boat.creates).toHaveLength(0);

    await w.registry.approve(installKey(installId), w.clock.now);
    const run = await startUntilRunning(w, installToken);
    expect(w.boat.creates[0]).toMatchObject({ idempotencyKey: "cloudchromium-install:" + installId + "-0" });
    expect(w.boat.commands[0]!.command.env!.CLOUD_CHROME_PRINCIPAL_ID).toBe(ORIGIN + "/auth#" + encodeURIComponent(installKey(installId)));
    expect((await call(w, "/api/sandbox", { bearer: installToken })).body).toEqual({
      state: "running", workerOrigin: run.workerOrigin,
      nativeBridgeToken: w.boat.commands[0]!.command.env!.CLOUD_CHROME_BRIDGE_VALUE,
      subjectId: ORIGIN + "/auth#" + encodeURIComponent(installKey(installId))
    });

    // A second install is a different key and gets no access to the first sandbox.
    const other = (await call(w, "/api/installs", { method: "POST" })).body as { installToken: string };
    expect((await call(w, "/api/sandbox", { bearer: other.installToken })).body).toEqual({ state: "waitlist" });
    // A made-up token in the install format is not an install.
    const fake = "cci_" + "A".repeat(43);
    expect((await call(w, "/api/sandbox", { bearer: fake })).status).toBe(401);
  });

  test("install registration stops at the daily cap", async () => {
    const w = world(3, 2);
    expect((await call(w, "/api/installs", { method: "POST" })).status).toBe(201);
    expect((await call(w, "/api/installs", { method: "POST" })).status).toBe(201);
    const third = await call(w, "/api/installs", { method: "POST" });
    expect(third.status).toBe(429);
    expect(third.body.errorCode).toBe("INSTALL_CAP_REACHED");
    expect((await call(w, "/api/installs")).status).toBe(405);
  });

  test("anonymous and logged-out callers cannot start sandboxes", async () => {
    const w = world();
    expect((await call(w, "/api/sandbox", { method: "POST" })).status).toBe(401);
    expect((await call(w, "/api/sandbox", { method: "POST", bearer: "x".repeat(43) })).status).toBe(401);
    const bob = await signIn(w, "bob@example.test");
    expect((await call(w, "/api/product/logout", { method: "POST", bearer: bob.token })).status).toBe(200);
    expect((await call(w, "/api/sandbox", { method: "POST", bearer: bob.token })).status).toBe(401);
  });

  test("at most N sandboxes run; the next account gets busy until one stops", async () => {
    const w = world(2);
    const users = [];
    for (const name of ["a", "b", "c"]) {
      const u = await signIn(w, name + "@example.test");
      await w.registry.approve(u.userId, w.clock.now);
      users.push(u);
    }
    await startUntilRunning(w, users[0]!.token);
    const second = await startUntilRunning(w, users[1]!.token);
    const busy = await call(w, "/api/sandbox", { method: "POST", bearer: users[2]!.token });
    expect(busy.body).toEqual({ state: "busy", retryAfterSeconds: 30 });
    expect(busy.status).toBe(503);

    const record = (await w.registry.getBySandbox(second.sandboxId))!;
    const secret = await sandboxSecret(LAUNCHER_SECRET, second.sandboxId);
    const idle = await call(w, "/api/sandboxes/heartbeat",
      { body: { sandboxId: second.sandboxId, idleForMs: 15 * 60_000 }, bearer: secret });
    expect(idle.body).toEqual({ action: "stop" });
    expect(w.boat.sandboxes.get(second.sandboxId)!.state).toBe("archiving");
    expect((await w.registry.get(record.userId))!.status).toBe("stopped");
    await startUntilRunning(w, users[2]!.token);
  });

  test("a stopped sandbox resumes and the worker is started again", async () => {
    const w = world();
    const u = await signIn(w, "resume@example.test");
    await w.registry.approve(u.userId, w.clock.now);
    const first = await startUntilRunning(w, u.token);
    const record = (await w.registry.get(u.userId))!;
    await w.launcher.stop(record, "idle");
    w.healthy.clear();
    w.boat.set(first.sandboxId, "archived");
    w.boat.commands.length = 0;
    const resumed = await startUntilRunning(w, u.token);
    expect(resumed.sandboxId).toBe(first.sandboxId);
    expect(resumed.workerOrigin).toBe(first.workerOrigin);
    expect(w.boat.creates).toHaveLength(1);
    expect(w.boat.commands).toHaveLength(1);
  });

  test("introspection answers only for the session owner's sandbox", async () => {
    const w = world();
    const owner = await signIn(w, "owner@example.test");
    const other = await signIn(w, "other@example.test");
    await w.registry.approve(owner.userId, w.clock.now);
    const run = await startUntilRunning(w, owner.token);
    const secret = await sandboxSecret(LAUNCHER_SECRET, run.sandboxId);

    const ok = await call(w, "/api/sessions/introspect", { body: { sandboxId: run.sandboxId, token: owner.token }, bearer: secret });
    expect(ok.body).toMatchObject({ active: true, subjectId: owner.subjectId });
    const foreign = await call(w, "/api/sessions/introspect", { body: { sandboxId: run.sandboxId, token: other.token }, bearer: secret });
    expect(foreign.body).toEqual({ active: false });
    const forged = await call(w, "/api/sessions/introspect",
      { body: { sandboxId: run.sandboxId, token: owner.token }, bearer: await sandboxSecret("x".repeat(40), run.sandboxId) });
    expect(forged.status).toBe(401);
    const unknown = await call(w, "/api/sessions/introspect",
      { body: { sandboxId: "bx_unknown1", token: owner.token }, bearer: await sandboxSecret(LAUNCHER_SECRET, "bx_unknown1") });
    expect(unknown.status).toBe(401);
    await call(w, "/api/product/logout", { method: "POST", bearer: owner.token });
    const revoked = await call(w, "/api/sessions/introspect", { body: { sandboxId: run.sandboxId, token: owner.token }, bearer: secret });
    expect(revoked.body).toEqual({ active: false });
  });

  test("the reaper stops silent workers and stuck starts, and needs the cron secret", async () => {
    const w = world();
    const quiet = await signIn(w, "quiet@example.test");
    const stuck = await signIn(w, "stuck@example.test");
    await w.registry.approve(quiet.userId, w.clock.now);
    await w.registry.approve(stuck.userId, w.clock.now);
    const run = await startUntilRunning(w, quiet.token);
    const pending = await call(w, "/api/sandbox", { method: "POST", bearer: stuck.token });
    expect(pending.body.state).toBe("starting");

    expect((await call(w, "/api/cron/reap", { bearer: "wrong-secret-000000" })).status).toBe(401);
    expect((await call(w, "/api/cron/reap", { bearer: CRON })).body).toEqual({ stopped: [], deleted: [] });
    w.clock.now += 21 * 60_000;
    const reaped = await call(w, "/api/cron/reap", { bearer: CRON });
    expect(reaped.body.stopped).toHaveLength(2);
    expect(reaped.body.stopped).toContain(run.sandboxId);
    expect((await w.registry.get(stuck.userId))!.lastError).toBe("start timed out");
  });

  describe("the reaper isolates failures", () => {
    /** An expired install sandbox: a record with a sandbox whose deadline has passed. */
    async function expired(w: World, key: string, sandboxId: string) {
      await w.registry.approve(key, w.clock.now);
      await w.registry.update(key, { sandboxId, status: "stopped", deleteAfterMs: w.clock.now - 1 });
      w.boat.sandboxes.set(sandboxId, { id: sandboxId, state: "archived" });
    }
    /** A running sandbox whose worker went quiet, so the reaper stops it. */
    async function quiet(w: World, key: string, sandboxId: string) {
      await w.registry.approve(key, w.clock.now);
      await w.registry.update(key, { sandboxId, status: "running", lastActiveAtMs: w.clock.now - 60 * 60_000 });
      w.boat.sandboxes.set(sandboxId, { id: sandboxId, state: "running" });
    }
    function logged() {
      const lines: string[] = [];
      const original = console.error;
      console.error = (...args: unknown[]) => { lines.push(args.map(String).join(" ")); };
      return { lines, restore: () => { console.error = original; } };
    }

    test("a failing delete does not stop the other deletes, the stops or sync.reap; its record is kept and retried", async () => {
      let syncReaps = 0;
      const w = world(3, 50, { reap: async () => { syncReaps += 1; return 4; } } as unknown as SyncStore);
      await expired(w, "u-bad", "bx_bad0001");
      await expired(w, "u-good", "bx_good001");
      await quiet(w, "u-quiet", "bx_quiet01");
      const realDelete = w.boat.delete.bind(w.boat);
      let failing = true;
      w.boat.delete = async (id: string) => {
        if (failing && id === "bx_bad0001") throw new Error("secret-token-abc user@example.test");
        return realDelete(id);
      };
      const log = logged();
      let first;
      try {
        first = await call(w, "/api/cron/reap", { bearer: CRON });
      } finally { log.restore(); }
      expect(first.status).toBe(502);
      expect(first.body.deleted).toEqual(["bx_good001"]);
      expect(first.body.stopped).toEqual(["bx_quiet01"]);
      expect(first.body.snapshotsDropped).toBe(4);
      expect(syncReaps).toBe(1);
      expect(first.body.failed).toEqual([{ step: "delete", sandboxId: "bx_bad0001", errorCode: "Error" }]);
      expect(first.body.counts).toEqual({ stopped: 1, deleted: 1, failed: 1 });
      expect(log.lines.join("\n")).toContain("bx_bad0001");
      expect(log.lines.join("\n")).not.toContain("secret-token");
      expect(log.lines.join("\n")).not.toContain("example.test");
      // Kept and retried: the failed record is still there with its deadline; the good one is gone.
      expect((await w.registry.get("u-bad"))!.deleteAfterMs).toBeDefined();
      expect(await w.registry.get("u-good")).toBeUndefined();
      failing = false;
      const second = await call(w, "/api/cron/reap", { bearer: CRON });
      expect(second.status).toBe(200);
      expect(second.body.deleted).toEqual(["bx_bad0001"]);
      expect(await w.registry.get("u-bad")).toBeUndefined();
    });

    test("a failing stop does not stop the other stops, the deletes or sync.reap, and is retried", async () => {
      const w = world(3, 50, { reap: async () => 1 } as unknown as SyncStore);
      await quiet(w, "u-a", "bx_stopa001");
      await quiet(w, "u-b", "bx_stopb001");
      await expired(w, "u-del", "bx_del00001");
      const realStop = w.boat.stop.bind(w.boat);
      let failing = true;
      w.boat.stop = async (id: string) => {
        if (failing && id === "bx_stopa001") throw new BoatApiError(500, "boat_down", "internal detail");
        return realStop(id);
      };
      const log = logged();
      let first;
      try { first = await call(w, "/api/cron/reap", { bearer: CRON }); } finally { log.restore(); }
      expect(first.status).toBe(502);
      expect(first.body.stopped).toEqual(["bx_stopb001"]);
      expect(first.body.deleted).toEqual(["bx_del00001"]);
      expect(first.body.snapshotsDropped).toBe(1);
      expect(first.body.failed).toEqual([{ step: "stop", sandboxId: "bx_stopa001", errorCode: "boat_down" }]);
      expect(log.lines.join("\n")).not.toContain("internal detail");
      expect((await w.registry.get("u-a"))!.status).toBe("running");
      failing = false;
      const second = await call(w, "/api/cron/reap", { bearer: CRON });
      expect(second.status).toBe(200);
      expect(second.body.stopped).toEqual(["bx_stopa001"]);
    });

    test("a failing sync.reap still reports the sandbox results, with a 502", async () => {
      const w = world(3, 50, { reap: async () => { throw Object.assign(new Error("select * from secrets"), { code: "57P01" }); } } as unknown as SyncStore);
      await expired(w, "u-del", "bx_del00002");
      await quiet(w, "u-q", "bx_quiet02");
      const log = logged();
      let result;
      try { result = await call(w, "/api/cron/reap", { bearer: CRON }); } finally { log.restore(); }
      expect(result.status).toBe(502);
      expect(result.body.deleted).toEqual(["bx_del00002"]);
      expect(result.body.stopped).toEqual(["bx_quiet02"]);
      expect(result.body.failed).toEqual([{ step: "sync-reap", errorCode: "57P01" }]);
      expect(result.body.errorCode).toBe("REAP_INCOMPLETE");
      expect(log.lines.join("\n")).not.toContain("secrets");
    });

    test("a failing listing does not skip the other step, and reap() still works for other callers", async () => {
      const w = world();
      await quiet(w, "u-q", "bx_quiet03");
      w.registry.listExpired = async () => { throw new Error("db down"); };
      const log = logged();
      let detailed;
      try { detailed = await w.launcher.reapDetailed(); } finally { log.restore(); }
      expect(detailed.stopped).toEqual(["bx_quiet03"]);
      expect(detailed.failed).toEqual([{ step: "list-expired", errorCode: "Error" }]);
      await quiet(w, "u-q2", "bx_quiet04");
      expect(await w.launcher.reap()).toEqual(["bx_quiet04"]);
    });

    test("a clean run answers 200 and keeps the old body", async () => {
      const w = world();
      await expired(w, "u-ok", "bx_ok000001");
      const result = await call(w, "/api/cron/reap", { bearer: CRON });
      expect(result.status).toBe(200);
      expect(result.body).toEqual({ stopped: [], deleted: ["bx_ok000001"] });
    });
  });

  test("a sandbox deleted outside the launcher is replaced with a new idempotency key", async () => {
    const w = world();
    const u = await signIn(w, "deleted@example.test");
    await w.registry.approve(u.userId, w.clock.now);
    const first = await startUntilRunning(w, u.token);
    w.boat.sandboxes.delete(first.sandboxId);
    w.healthy.clear();
    await w.registry.update(u.userId, { status: "stopped" });
    const second = await startUntilRunning(w, u.token);
    expect(second.sandboxId).not.toBe(first.sandboxId);
    expect(w.boat.creates.map((c) => c.idempotencyKey.endsWith("-1"))).toEqual([false, true]);
  });

  test("other paths fall through to the site", async () => {
    const w = world();
    expect(await w.handle(request("/features/"))).toBeUndefined();
    expect((await call(w, "/api/nothing")).status).toBe(404);
  });
});
