import { afterAll, beforeAll, describe, expect, test } from "bun:test";
import { memoryAdapter } from "better-auth/adapters/memory";
import { migrate } from "drizzle-orm/postgres-js/migrator";
import { eq, inArray } from "drizzle-orm";
import {
  BetterAuthLoginProvider,
  cloudInstall,
  cloudSandbox,
  createAuthDatabaseClient,
  createProductAuthRoutes,
  createProductBetterAuth,
  DEFAULT_LOOPBACK_REDIRECT,
  MemoryProductSessionStore,
  user
} from "@cloud-chrome/auth";
import {
  createLauncherHandler,
  DrizzleInstallRegistry,
  DrizzleSandboxRegistry,
  INSTALL_SANDBOX_KEEP_MS,
  installKey,
  Launcher,
  MemoryInstallRegistry,
  MemorySandboxRegistry,
  principalProof,
  sandboxSecret,
  type BoatApi,
  type BoatCommand,
  type BoatSandbox,
  type InstallRegistry,
  type SandboxRegistry
} from "../src";

const ORIGIN = "https://launcher.example.test";
const LAUNCHER_SECRET = "launcher-secret-that-is-at-least-32-chars";
const DAY = 24 * 3600_000;

class FakeBoat implements BoatApi {
  readonly sandboxes = new Map<string, BoatSandbox>();
  readonly commands: Array<{ id: string; command: BoatCommand }> = [];
  readonly deleted: string[] = [];
  /** The owner each sandbox's running worker was started under; undefined until a start command ran. */
  readonly workers = new Map<string, string>();
  async create() {
    // Unique across stacks: Postgres keeps sandbox ids unique across the whole table.
    const sandbox = { id: "bx_" + crypto.randomUUID().replaceAll("-", "").slice(0, 16), state: "idle" };
    this.sandboxes.set(sandbox.id, sandbox);
    return { ...sandbox };
  }
  async get(id: string) { const s = this.sandboxes.get(id); return s === undefined ? undefined : { ...s }; }
  async resume(id: string) { this.sandboxes.get(id)!.state = "idle"; }
  async stop(id: string) { this.sandboxes.get(id)!.state = "archived"; }
  async run(id: string, command: BoatCommand) {
    this.commands.push({ id, command });
    // start-worker.sh replaces a worker that runs under another owner.
    this.workers.set(id, command.env!.CLOUD_CHROME_PRINCIPAL_ID!);
  }
  async delete(id: string) { this.deleted.push(id); this.sandboxes.delete(id); }
  async host(id: string) { return "https://" + id.replace("_", "-") + "-8787.on.boat.dev"; }
}

interface Stack {
  boat: FakeBoat;
  registry: SandboxRegistry;
  installs: InstallRegistry;
  launcher: Launcher;
  clock: { now: number };
}

function stack(registry: SandboxRegistry, installs: InstallRegistry): Stack {
  const boat = new FakeBoat();
  const clock = { now: Date.parse("2026-12-10T12:00:00Z") };
  // A worker answers its health check, naming its owner, once a start command
  // ran for its sandbox or when a test planted one that survived a resume.
  const fakeFetch = (async (input: string | URL | Request) => {
    const host = new URL(input instanceof Request ? input.url : input).hostname;
    for (const [id, principal] of boat.workers) {
      if (host.startsWith(id.replace("_", "-"))) {
        return new Response(null, { status: 200, headers: { "x-cloud-chrome-principal": await principalProof(principal) } });
      }
    }
    return new Response(null, { status: 502 });
  }) as typeof fetch;
  const launcher = new Launcher({
    registry, boat, launcherSecret: LAUNCHER_SECRET, launcherOrigin: ORIGIN, goldenSnapshot: "golden",
    maxRunning: 100_000, fetch: fakeFetch, now: () => clock.now
  });
  return { boat, registry, installs, launcher, clock };
}

const subject = (key: string) => ORIGIN + "/auth#" + encodeURIComponent(key);

/** Polls `ensure` until the sandbox runs, as the browser does. */
async function runUntilHealthy(s: Stack, key: string): Promise<string> {
  for (let poll = 0; poll < 10; poll += 1) {
    const status = await s.launcher.ensure(key, subject(key));
    if (status.state === "running") {
      return (await s.registry.get(key))!.sandboxId!;
    }
    s.clock.now += 100_000;
  }
  throw new Error("never running");
}

async function newInstall(s: Stack, approved: boolean): Promise<string> {
  const registration = await s.installs.register(s.clock.now, 1000);
  if (registration === "cap_reached") throw new Error("cap");
  if (approved) await s.registry.approve(installKey(registration.installId), s.clock.now);
  return registration.installId;
}

/** The branches of Launcher.linkInstall, on whichever registries are given. */
function linkScenarios(label: string, make: () => Promise<{ s: Stack; newUser: () => Promise<string> }>) {
  describe("link install, " + label, () => {
    test("the account has no sandbox: the install's sandbox becomes the account's", async () => {
      const { s, newUser } = await make();
      const userId = await newUser();
      const installId = await newInstall(s, true);
      const sandboxId = await runUntilHealthy(s, installKey(installId));
      expect(s.boat.commands).toHaveLength(1);
      expect(s.boat.commands[0]!.command.env!.CLOUD_CHROME_PREVIOUS_PRINCIPAL_ID).toBeUndefined();

      expect(await s.installs.link(installId, userId, s.clock.now)).toBe("linked");
      expect(await s.launcher.linkInstall(installId, userId, subject(installKey(installId)))).toBe("adopted");
      // Stopped before the move, so the account's next start is a clean one.
      expect(s.boat.sandboxes.get(sandboxId)!.state).toBe("archived");
      expect(await s.registry.get(installKey(installId))).toBeUndefined();
      const moved = (await s.registry.get(userId))!;
      expect(moved).toMatchObject({ sandboxId, status: "stopped", previousPrincipal: subject(installKey(installId)) });
      expect(moved.approvedAtMs).toBeGreaterThan(0);
      expect(moved.deleteAfterMs).toBeUndefined();
      expect((await s.registry.getBySandbox(sandboxId))!.userId).toBe(userId);

      // The next start names both owners; once the worker is up the hint is dropped.
      s.boat.commands.length = 0;
      await runUntilHealthy(s, userId);
      const env = s.boat.commands[0]!.command.env!;
      expect(env.CLOUD_CHROME_PRINCIPAL_ID).toBe(subject(userId));
      expect(env.CLOUD_CHROME_PREVIOUS_PRINCIPAL_ID).toBe(subject(installKey(installId)));
      expect(s.boat.sandboxes.size).toBe(1);
      expect((await s.registry.get(userId))!.previousPrincipal).toBeUndefined();
    });

    test("a worker that survived the stop and resume under the old owner is replaced, not trusted", async () => {
      const { s, newUser } = await make();
      const userId = await newUser();
      const installId = await newInstall(s, true);
      const sandboxId = await runUntilHealthy(s, installKey(installId));
      await s.installs.link(installId, userId, s.clock.now);
      await s.launcher.linkInstall(installId, userId, subject(installKey(installId)));
      // Boat's quick resume keeps the old process, still owned by the install's subject.
      expect((await s.registry.get(userId))!.workerStartedAtMs).toBeUndefined();
      expect((await s.registry.get(userId))!.workerOrigin).toBeUndefined();
      s.boat.commands.length = 0;
      expect(s.boat.workers.get(sandboxId)).toBe(subject(installKey(installId)));

      // The old worker answers /healthz with 200, but the start command must still run
      // with the previous owner named, and the hint stays until the new owner answers.
      expect((await s.launcher.ensure(userId, subject(userId))).state).toBe("starting"); // resumes the sandbox
      expect(s.boat.commands).toHaveLength(0);
      expect((await s.launcher.ensure(userId, subject(userId))).state).toBe("starting");
      expect(s.boat.commands).toHaveLength(1);
      expect(s.boat.commands[0]!.command.env!.CLOUD_CHROME_PREVIOUS_PRINCIPAL_ID).toBe(subject(installKey(installId)));
      expect(s.boat.workers.get(sandboxId)).toBe(subject(userId));
      expect((await s.registry.get(userId))!.previousPrincipal).toBe(subject(installKey(installId)));
      expect((await s.launcher.ensure(userId, subject(userId))).state).toBe("running");
      expect((await s.registry.get(userId))!.previousPrincipal).toBeUndefined();
    });

    test("during a handover, a worker still answering under the old owner is not accepted", async () => {
      const { s, newUser } = await make();
      const userId = await newUser();
      const installId = await newInstall(s, true);
      const sandboxId = await runUntilHealthy(s, installKey(installId));
      await s.installs.link(installId, userId, s.clock.now);
      await s.launcher.linkInstall(installId, userId, subject(installKey(installId)));
      // The start command ran, but the old worker has not gone yet.
      const run = s.boat.run.bind(s.boat);
      s.boat.run = async (id, command) => { s.boat.commands.push({ id, command }); };
      s.boat.workers.set(sandboxId, subject(installKey(installId)));
      s.boat.commands.length = 0;
      for (let poll = 0; poll < 3; poll += 1) {
        expect((await s.launcher.ensure(userId, subject(userId))).state).toBe("starting");
      }
      expect(s.boat.commands).toHaveLength(1);
      expect((await s.registry.get(userId))!.previousPrincipal).toBe(subject(installKey(installId)));
      // After the restart window the start command runs again and the new owner takes over.
      s.boat.run = run;
      s.clock.now += 100_000;
      expect((await s.launcher.ensure(userId, subject(userId))).state).toBe("starting");
      expect((await s.launcher.ensure(userId, subject(userId))).state).toBe("running");
      expect((await s.registry.get(userId))!.previousPrincipal).toBeUndefined();
    });

    test("an approved install without a sandbox hands its approval to the account", async () => {
      const { s, newUser } = await make();
      const userId = await newUser();
      const installId = await newInstall(s, true);
      expect(await s.launcher.linkInstall(installId, userId, subject(installKey(installId)))).toBe("approval_only");
      expect(await s.registry.get(installKey(installId))).toBeUndefined();
      expect(await s.registry.get(userId)).toMatchObject({ status: "stopped" });
      expect((await s.registry.get(userId))!.previousPrincipal).toBeUndefined();
    });

    test("an approved account without a sandbox yet takes the install's sandbox", async () => {
      const { s, newUser } = await make();
      const userId = await newUser();
      await s.registry.approve(userId, s.clock.now);
      const installId = await newInstall(s, true);
      const sandboxId = await runUntilHealthy(s, installKey(installId));
      expect(await s.launcher.linkInstall(installId, userId, subject(installKey(installId)))).toBe("adopted");
      expect((await s.registry.get(userId))!.sandboxId).toBe(sandboxId);
    });

    test("an install that was never approved changes nothing", async () => {
      const { s, newUser } = await make();
      const userId = await newUser();
      const installId = await newInstall(s, false);
      expect(await s.launcher.linkInstall(installId, userId, subject(installKey(installId)))).toBe("none");
      expect(await s.registry.get(userId)).toBeUndefined();
    });

    test("the account already has a sandbox: the install's is stopped and deleted after 7 days", async () => {
      const { s, newUser } = await make();
      const userId = await newUser();
      await s.registry.approve(userId, s.clock.now);
      const accountSandbox = await runUntilHealthy(s, userId);
      const installId = await newInstall(s, true);
      const installSandbox = await runUntilHealthy(s, installKey(installId));
      expect(installSandbox).not.toBe(accountSandbox);

      expect(await s.launcher.linkInstall(installId, userId, subject(installKey(installId)))).toBe("kept_account");
      expect(s.boat.sandboxes.get(installSandbox)!.state).toBe("archived");
      expect(s.boat.sandboxes.get(accountSandbox)!.state).toBe("idle");
      const account = (await s.registry.get(userId))!;
      expect(account).toMatchObject({ sandboxId: accountSandbox, status: "running" });
      expect(account.previousPrincipal).toBeUndefined();
      const kept = (await s.registry.get(installKey(installId)))!;
      expect(kept).toMatchObject({ sandboxId: installSandbox, status: "stopped" });
      expect(kept.deleteAfterMs).toBe(s.clock.now + INSTALL_SANDBOX_KEEP_MS);

      // Repeating the link, even days later, does not push the deletion back, so the
      // reaper still waits out the original 7 days and no longer.
      const deadline = kept.deleteAfterMs;
      expect(await s.launcher.reapDetailed()).toEqual({ stopped: [], deleted: [] });
      s.clock.now += 3 * DAY;
      expect(await s.launcher.linkInstall(installId, userId, subject(installKey(installId)))).toBe("kept_account");
      expect((await s.registry.get(installKey(installId)))!.deleteAfterMs).toBe(deadline);
      s.clock.now += 3 * DAY;
      expect((await s.launcher.reapDetailed()).deleted).toEqual([]);
      expect(s.boat.deleted).toEqual([]);
      s.clock.now += 2 * DAY;
      // Keep the account's own sandbox from looking idle for this long.
      await s.registry.update(userId, { lastActiveAtMs: s.clock.now });
      const reaped = await s.launcher.reapDetailed();
      expect(reaped.deleted).toEqual([installSandbox]);
      expect(s.boat.deleted).toEqual([installSandbox]);
      expect(await s.registry.get(installKey(installId))).toBeUndefined();
      expect((await s.registry.get(userId))!.sandboxId).toBe(accountSandbox);
    });

    test("an install without a sandbox is dropped when the account already has one", async () => {
      const { s, newUser } = await make();
      const userId = await newUser();
      await s.registry.approve(userId, s.clock.now);
      await runUntilHealthy(s, userId);
      const installId = await newInstall(s, true);
      expect(await s.launcher.linkInstall(installId, userId, subject(installKey(installId)))).toBe("kept_account");
      expect(await s.registry.get(installKey(installId))).toBeUndefined();
    });

    test("unlinking before the 7 days end cancels the deletion", async () => {
      const { s, newUser } = await make();
      const userId = await newUser();
      await s.registry.approve(userId, s.clock.now);
      await runUntilHealthy(s, userId);
      const installId = await newInstall(s, true);
      await runUntilHealthy(s, installKey(installId));
      await s.installs.link(installId, userId, s.clock.now);
      await s.launcher.linkInstall(installId, userId, subject(installKey(installId)));
      expect(await s.installs.unlink(installId, userId)).toBe(userId);
      await s.launcher.unlinkInstall(installId);
      expect((await s.registry.get(installKey(installId)))!.deleteAfterMs).toBeUndefined();
      s.clock.now += 9 * DAY;
      await s.registry.update(userId, { lastActiveAtMs: s.clock.now });
      expect((await s.launcher.reapDetailed()).deleted).toEqual([]);
      expect(s.boat.deleted).toEqual([]);
    });

    test("install registry: link, repeat, conflict, unlink and the account on resolve", async () => {
      const { s, newUser } = await make();
      const a = await newUser();
      const b = await newUser();
      const registration = await s.installs.register(s.clock.now, 1000);
      if (registration === "cap_reached") throw new Error("cap");
      const { installId, installToken } = registration;
      expect((await s.installs.resolve(installToken, s.clock.now))!.userId).toBeUndefined();
      expect(await s.installs.link("no-such-install", a, s.clock.now)).toBe("unknown");
      expect(await s.installs.link(installId, a, s.clock.now)).toBe("linked");
      expect(await s.installs.link(installId, a, s.clock.now)).toBe("unchanged");
      expect(await s.installs.link(installId, b, s.clock.now)).toBe("conflict");
      expect((await s.installs.resolve(installToken, s.clock.now))!.userId).toBe(a);
      expect(await s.installs.unlink(installId, b)).toBeUndefined();
      expect((await s.installs.resolve(installToken, s.clock.now))!.userId).toBe(a);
      expect(await s.installs.unlink(installId, a)).toBe(a);
      expect(await s.installs.unlink(installId)).toBeUndefined();
      expect((await s.installs.resolve(installToken, s.clock.now))!.userId).toBeUndefined();
      // Unconditional unlink, as when the install token itself is the credential.
      await s.installs.link(installId, b, s.clock.now);
      expect(await s.installs.unlink(installId)).toBe(b);
    });

    test("rekey moves approval and sandbox in one step and refuses an occupied target", async () => {
      const { s, newUser } = await make();
      const a = await newUser();
      const b = await newUser();
      await s.registry.approve(a, 1000);
      await s.registry.update(a, { sandboxId: "bx_rekey001", status: "stopped", generation: 2 });
      await s.registry.approve(b, 2000);
      await s.registry.update(b, { sandboxId: "bx_rekey002" });
      expect(await s.registry.rekey(a, b, "p")).toBe("target_has_sandbox");
      expect((await s.registry.get(a))!.sandboxId).toBe("bx_rekey001");
      expect(await s.registry.rekey("install:missing", b)).toBe("missing");
      await s.registry.update(b, { sandboxId: null });
      expect(await s.registry.rekey(a, b, "previous")).toBe("rekeyed");
      expect(await s.registry.get(a)).toBeUndefined();
      expect(await s.registry.get(b)).toMatchObject({
        sandboxId: "bx_rekey001", approvedAtMs: 1000, generation: 2, previousPrincipal: "previous"
      });
      expect((await s.registry.getBySandbox("bx_rekey001"))!.userId).toBe(b);
      await s.registry.revokeApproval(b);
    });
  });
}

linkScenarios("memory", async () => ({
  s: stack(new MemorySandboxRegistry(), new MemoryInstallRegistry()),
  newUser: async () => "user-" + crypto.randomUUID()
}));

const databaseUrl = process.env.CLOUD_CHROME_AUTH_TEST_DATABASE_URL;
// On CI a missing database must fail the run: a silently skipped suite would leave the code production runs untested.
test("CI provides a test database, so the Postgres suites run instead of being skipped", () => {
  if (process.env.CI !== undefined) {
    expect(databaseUrl).toBeDefined();
  }
});
describe.skipIf(databaseUrl === undefined && process.env.CI === undefined)("link install, postgres setup", () => {
  let client: ReturnType<typeof createAuthDatabaseClient>;
  const userIds: string[] = [];
  const installIds: string[] = [];
  beforeAll(async () => {
    client = createAuthDatabaseClient(databaseUrl!, { maxConnections: 4 });
    await migrate(client.db, { migrationsFolder: new URL("../../auth/drizzle", import.meta.url).pathname });
  });
  afterAll(async () => {
    await client?.db.delete(cloudSandbox).where(inArray(cloudSandbox.userId, [...userIds, ...installIds.map(installKey)]));
    await client?.db.delete(cloudInstall).where(inArray(cloudInstall.installId, installIds));
    await client?.db.delete(user).where(inArray(user.id, userIds));
    await client?.close();
  });

  linkScenarios("postgres", async () => {
    const registry = new DrizzleSandboxRegistry(client.db);
    const installs = new DrizzleInstallRegistry(client.db);
    const original = installs.register.bind(installs);
    installs.register = async (nowMs, cap) => {
      const result = await original(nowMs, cap);
      if (result !== "cap_reached") installIds.push(result.installId);
      return result;
    };
    return {
      s: stack(registry, installs),
      newUser: async () => {
        const id = "link-" + crypto.randomUUID();
        userIds.push(id);
        await client.db.insert(user).values({ id, name: "L", email: id + "@example.test" });
        return id;
      }
    };
  });

  test("deleting the account unlinks its installs and drops nothing else", async () => {
    const installs = new DrizzleInstallRegistry(client.db);
    const id = "link-" + crypto.randomUUID();
    userIds.push(id);
    await client.db.insert(user).values({ id, name: "L", email: id + "@example.test" });
    const registration = await installs.register(Date.now(), 100000);
    if (registration === "cap_reached") throw new Error("cap");
    installIds.push(registration.installId);
    await installs.link(registration.installId, id, Date.now());
    await client.db.delete(user).where(eq(user.id, id));
    expect(await installs.exists(registration.installId)).toBe(true);
    expect((await installs.resolve(registration.installToken, Date.now()))!.userId).toBeUndefined();
  }, 30_000);
});

// The HTTP routes, on the in-memory stack.
describe("link and unlink routes", () => {
  const SECRET = "auth-secret-that-is-at-least-32-characters";
  const CRON = "cron-secret-0123456789";
  let ip = 0;

  function server() {
    const s = stack(new MemorySandboxRegistry(), new MemoryInstallRegistry());
    const auth = createProductBetterAuth({
      publicOrigin: ORIGIN, secret: SECRET, signUpAllowlist: ["*"],
      database: memoryAdapter({ user: [], session: [], account: [], verification: [] })
    });
    const provider = new BetterAuthLoginProvider({ publicOrigin: ORIGIN, sessions: new MemoryProductSessionStore() });
    const handle = createLauncherHandler({
      provider, launcher: s.launcher, installs: s.installs, cronSecret: CRON,
      authRoutes: createProductAuthRoutes({ auth, provider, publicOrigin: ORIGIN, signUpOpen: true })
    });
    const req = (path: string, init: { body?: unknown; bearer?: string; cookie?: string; method?: string } = {}) => {
      ip += 1;
      const headers: Record<string, string> = { origin: ORIGIN, "x-forwarded-for": "203.0.113." + (ip % 250) };
      if (init.body !== undefined) headers["content-type"] = "application/json";
      if (init.bearer) headers.authorization = "Bearer " + init.bearer;
      if (init.cookie) headers.cookie = init.cookie;
      return new Request(ORIGIN + path, {
        method: init.method ?? (init.body === undefined ? "GET" : "POST"), headers,
        ...(init.body === undefined ? {} : { body: JSON.stringify(init.body) })
      });
    };
    const call = async (path: string, init: Parameters<typeof req>[1] = {}) => {
      const response = (await handle(req(path, init)))!;
      return { status: response.status, body: await response.json() as Record<string, any> };
    };
    async function signIn(email: string) {
      const signUp = (await handle(req("/auth/api/sign-up/email",
        { body: { email, password: "correct horse battery", name: "T" } })))!;
      const cookie = signUp.headers.getSetCookie().map((c) => c.split(";")[0]).join("; ");
      const start = await call("/api/product/login/start", { body: { redirectUri: DEFAULT_LOOPBACK_REDIRECT } });
      const decision = await call("/auth/authorize", { body: { flow: start.body.flowId, decision: "allow" }, cookie });
      const code = new URL(decision.body.redirectTo).searchParams.get("code");
      const complete = await call("/api/product/login/complete", { body: {
        flowId: start.body.flowId, state: start.body.state, redirectUri: DEFAULT_LOOPBACK_REDIRECT, code
      } });
      const subjectId = complete.body.subjectId as string;
      return { token: complete.body.sessionId as string, subjectId, userId: provider.userIdFor(subjectId)! };
    }
    async function install() {
      const registered = await call("/api/installs", { body: {} });
      return registered.body as { installId: string; installToken: string };
    }
    return { s, provider, call, signIn, install };
  }

  test("two installs linked to one account reach one worker key", async () => {
    const t = server();
    const alice = await t.signIn("alice@example.test");
    const one = await t.install();
    const two = await t.install();
    await t.s.registry.approve(alice.userId, t.s.clock.now);

    const linked = await t.call("/api/installs/link", { bearer: alice.token, body: { installToken: one.installToken } });
    expect(linked).toEqual({ status: 200, body: { status: "linked", installId: one.installId, subjectId: alice.subjectId } });
    expect((await t.call("/api/installs/link", { bearer: alice.token, body: { installToken: two.installToken } })).status).toBe(200);
    // Linking twice is not an error.
    expect((await t.call("/api/installs/link", { bearer: alice.token, body: { installToken: two.installToken } })).status).toBe(200);

    // Both installs and the session start and describe the same sandbox.
    let running: Record<string, any> = {};
    for (let poll = 0; poll < 10 && running.state !== "running"; poll += 1) {
      running = (await t.call("/api/sandbox", { bearer: one.installToken, method: "POST" })).body;
      t.s.clock.now += 100_000;
    }
    expect(running).toMatchObject({ state: "running", subjectId: alice.subjectId });
    expect(t.s.boat.sandboxes.size).toBe(1);
    expect(t.s.boat.commands[0]!.command.env!.CLOUD_CHROME_PRINCIPAL_ID).toBe(alice.subjectId);
    const viaTwo = (await t.call("/api/sandbox", { bearer: two.installToken })).body;
    const viaSession = (await t.call("/api/sandbox", { bearer: alice.token })).body;
    expect(viaTwo).toEqual(running);
    expect(viaSession).toEqual(running);
    expect((await t.call("/api/sandbox", { bearer: two.installToken, method: "POST" })).body.workerOrigin).toBe(running.workerOrigin);
    expect(t.s.boat.commands).toHaveLength(1);
    expect(t.s.boat.sandboxes.size).toBe(1);

    // The worker accepts the account's session and both install tokens, and no unrelated one.
    const sandboxId = (await t.s.registry.get(alice.userId))!.sandboxId!;
    const secret = await sandboxSecret(LAUNCHER_SECRET, sandboxId);
    for (const token of [alice.token, one.installToken, two.installToken]) {
      const answer = await t.call("/api/sessions/introspect", { bearer: secret, body: { sandboxId, token } });
      expect(answer.body).toMatchObject({ active: true, subjectId: alice.subjectId });
    }
    const stranger = await t.install();
    expect((await t.call("/api/sessions/introspect", { bearer: secret, body: { sandboxId, token: stranger.installToken } })).body)
      .toEqual({ active: false });
  });

  test("an install's sandbox becomes the account's through the routes, and unlink restores install:<id>", async () => {
    const t = server();
    const bob = await t.signIn("bob@example.test");
    const device = await t.install();
    await t.s.registry.approve(installKey(device.installId), t.s.clock.now);
    let before: Record<string, any> = {};
    for (let poll = 0; poll < 10 && before.state !== "running"; poll += 1) {
      before = (await t.call("/api/sandbox", { bearer: device.installToken, method: "POST" })).body;
      t.s.clock.now += 100_000;
    }
    expect(before.subjectId).toBe(subject(installKey(device.installId)));
    const sandboxId = (await t.s.registry.get(installKey(device.installId)))!.sandboxId!;

    expect((await t.call("/api/installs/link", { bearer: bob.token, body: { installToken: device.installToken } })).status).toBe(200);
    expect((await t.s.registry.get(bob.userId))!.sandboxId).toBe(sandboxId);
    expect(await t.s.registry.get(installKey(device.installId))).toBeUndefined();
    const linkedStatus = await t.call("/api/sandbox", { bearer: device.installToken });
    expect(linkedStatus.body.state).toBe("stopped");

    // Unlinking with the install's own token puts it back on install:<id>.
    const unlinked = await t.call("/api/installs/unlink", { bearer: device.installToken, body: {} });
    expect(unlinked).toEqual({
      status: 200, body: { status: "unlinked", installId: device.installId, subjectId: subject(installKey(device.installId)) }
    });
    expect((await t.call("/api/sandbox", { bearer: device.installToken })).body).toEqual({ state: "waitlist" });
    expect((await t.call("/api/sandbox", { bearer: bob.token })).body.state).toBe("stopped");
    // Not linked any more: a second unlink says so.
    expect((await t.call("/api/installs/unlink", { bearer: device.installToken, body: {} })).status).toBe(404);
    // The install's token no longer reaches the account's worker.
    const secret = await sandboxSecret(LAUNCHER_SECRET, sandboxId);
    expect((await t.call("/api/sessions/introspect", { bearer: secret, body: { sandboxId, token: device.installToken } })).body)
      .toEqual({ active: false });
  });

  test("linking again later does not push back the deletion of a kept install sandbox", async () => {
    const t = server();
    const erin = await t.signIn("erin@example.test");
    const device = await t.install();
    await t.s.registry.approve(erin.userId, t.s.clock.now);
    await runUntilHealthy(t.s, erin.userId);
    await t.s.registry.approve(installKey(device.installId), t.s.clock.now);
    await runUntilHealthy(t.s, installKey(device.installId));
    const link = () => t.call("/api/installs/link", { bearer: erin.token, body: { installToken: device.installToken } });
    expect((await link()).status).toBe(200);
    const deadline = (await t.s.registry.get(installKey(device.installId)))!.deleteAfterMs!;
    t.s.clock.now += 3 * DAY;
    expect((await link()).status).toBe(200);
    expect((await t.s.registry.get(installKey(device.installId)))!.deleteAfterMs).toBe(deadline);
  });

  test("unlink with a session needs the install to be that account's", async () => {
    const t = server();
    const carol = await t.signIn("carol@example.test");
    const dave = await t.signIn("dave@example.test");
    const device = await t.install();
    await t.call("/api/installs/link", { bearer: carol.token, body: { installToken: device.installToken } });
    expect((await t.call("/api/installs/unlink", { bearer: dave.token, body: { installId: device.installId } })).status).toBe(404);
    expect((await t.call("/api/installs/unlink", { bearer: dave.token, body: {} })).status).toBe(400);
    expect((await t.s.installs.resolve(device.installToken, Date.now()))!.userId).toBe(carol.userId);
    expect((await t.call("/api/installs/unlink", { bearer: carol.token, body: { installId: device.installId } })).status).toBe(200);
    expect((await t.s.installs.resolve(device.installToken, Date.now()))!.userId).toBeUndefined();
    expect((await t.call("/api/installs/unlink", { bearer: "x".repeat(43), body: {} })).status).toBe(401);
  });

  test("a stranger's session cannot link someone else's install token", async () => {
    const t = server();
    const owner = await t.signIn("owner@example.test");
    const stranger = await t.signIn("stranger@example.test");
    const device = await t.install();
    await t.call("/api/installs/link", { bearer: owner.token, body: { installToken: device.installToken } });

    const attempt = await t.call("/api/installs/link", { bearer: stranger.token, body: { installToken: device.installToken } });
    expect(attempt.status).toBe(409);
    expect(attempt.body.errorCode).toBe("INSTALL_LINKED_TO_OTHER_ACCOUNT");
    expect((await t.s.installs.resolve(device.installToken, Date.now()))!.userId).toBe(owner.userId);
    // The stranger's account never saw the install's sandbox state.
    expect(await t.s.registry.get(stranger.userId)).toBeUndefined();

    // Without a product session, or with a made-up token, nothing links.
    expect((await t.call("/api/installs/link", { body: { installToken: device.installToken } })).status).toBe(401);
    expect((await t.call("/api/installs/link", { bearer: device.installToken, body: { installToken: device.installToken } })).status).toBe(401);
    expect((await t.call("/api/installs/link", { bearer: stranger.token, body: { installToken: "cci_" + "A".repeat(43) } })).status).toBe(404);
    expect((await t.call("/api/installs/link", { bearer: stranger.token, body: {} })).status).toBe(400);
  });
});
