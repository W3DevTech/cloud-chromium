import { afterAll, beforeAll, describe, expect, test } from "bun:test";
import { memoryAdapter } from "better-auth/adapters/memory";
import { migrate } from "drizzle-orm/postgres-js/migrator";
import { eq, inArray } from "drizzle-orm";
import {
  accountProfile,
  BetterAuthLoginProvider,
  cloudInstall,
  createAuthDatabaseClient,
  createProductAuthRoutes,
  createProductBetterAuth,
  DEFAULT_LOOPBACK_REDIRECT,
  deviceSpaceSnapshot,
  MemoryProductSessionStore,
  user
} from "@cloud-chrome/auth";
import {
  createLauncherHandler,
  DrizzleInstallRegistry,
  DrizzleSyncStore,
  Launcher,
  MemoryInstallRegistry,
  MemorySandboxRegistry,
  MemorySyncStore,
  SYNC_SNAPSHOT_TTL_MS,
  SYNC_MAX_PROFILES,
  SyncProfileLimitError,
  SyncProfileTakenError,
  type BoatApi,
  type InstallRegistry,
  type SyncStore
} from "../src";

const ORIGIN = "https://launcher.example.test";
const SECRET = "auth-secret-that-is-at-least-32-characters";
const CRON = "cron-secret-0123456789";
const DAY = 24 * 3600_000;
let ip = 0;

const unusedBoat = new Proxy({}, { get: () => async () => { throw new Error("boat not used"); } }) as BoatApi;

function tab(url: string, title = "T", active = false) {
  return { title, url, active };
}

function build(installs: InstallRegistry, sync: SyncStore) {
  const launcher = new Launcher({
    registry: new MemorySandboxRegistry(), boat: unusedBoat, launcherSecret: "launcher-secret-that-is-at-least-32-chars",
    launcherOrigin: ORIGIN, goldenSnapshot: "golden", maxRunning: 10
  });
  const auth = createProductBetterAuth({
    publicOrigin: ORIGIN, secret: SECRET, signUpAllowlist: ["*"],
    database: memoryAdapter({ user: [], session: [], account: [], verification: [] })
  });
  const provider = new BetterAuthLoginProvider({ publicOrigin: ORIGIN, sessions: new MemoryProductSessionStore() });
  const handle = createLauncherHandler({
    provider, launcher, installs, sync, cronSecret: CRON,
    authRoutes: createProductAuthRoutes({ auth, provider, publicOrigin: ORIGIN, signUpOpen: true })
  });
  const call = async (path: string, init: { body?: unknown; bearer?: string; cookie?: string; method?: string; raw?: string } = {}) => {
    ip += 1;
    const headers: Record<string, string> = { origin: ORIGIN, "x-forwarded-for": "203.0.113." + (ip % 250) };
    if (init.body !== undefined || init.raw !== undefined) headers["content-type"] = "application/json";
    if (init.bearer) headers.authorization = "Bearer " + init.bearer;
    if (init.cookie) headers.cookie = init.cookie;
    const response = (await handle(new Request(ORIGIN + path, {
      method: init.method ?? (init.body === undefined && init.raw === undefined ? "GET" : "POST"), headers,
      ...(init.raw !== undefined ? { body: init.raw } : init.body === undefined ? {} : { body: JSON.stringify(init.body) })
    })))!;
    return { status: response.status, body: await response.json() as Record<string, any> };
  };
  async function signIn(email: string) {
    const signUp = (await handle(new Request(ORIGIN + "/auth/api/sign-up/email", {
      method: "POST",
      headers: { origin: ORIGIN, "content-type": "application/json", "x-forwarded-for": "203.0.113." + (++ip % 250) },
      body: JSON.stringify({ email, password: "correct horse battery", name: "T" })
    })))!;
    const cookie = signUp.headers.getSetCookie().map((c) => c.split(";")[0]).join("; ");
    const start = await call("/api/product/login/start", { body: { redirectUri: DEFAULT_LOOPBACK_REDIRECT } });
    const decision = await call("/auth/authorize", { body: { flow: start.body.flowId, decision: "allow" }, cookie });
    const code = new URL(decision.body.redirectTo).searchParams.get("code");
    const complete = await call("/api/product/login/complete", { body: {
      flowId: start.body.flowId, state: start.body.state, redirectUri: DEFAULT_LOOPBACK_REDIRECT, code
    } });
    return { token: complete.body.sessionId as string, userId: provider.userIdFor(complete.body.subjectId)! };
  }
  async function install(linkTo?: { token: string }) {
    const registered = (await call("/api/installs", { body: {} })).body as { installId: string; installToken: string };
    if (linkTo !== undefined) {
      expect((await call("/api/installs/link", { bearer: linkTo.token, body: { installToken: registered.installToken } })).status).toBe(200);
    }
    return registered;
  }
  return { call, signIn, install, installs, sync };
}

type Harness = ReturnType<typeof build>;

function syncScenarios(label: string, make: () => Promise<{ t: Harness; reapAll?: () => Promise<void> }>) {
  describe("synced spaces and profiles, " + label, () => {
    test("an install uploads its Spaces and the account's other installs read them, not its own", async () => {
      const { t } = await make();
      const alice = await t.signIn("alice-" + crypto.randomUUID() + "@example.test");
      const laptop = await t.install(alice);
      const desktop = await t.install(alice);
      const put = (who: typeof laptop, name: string, url: string) => t.call("/api/sync/spaces", {
        method: "PUT", bearer: who.installToken,
        body: { installId: who.installId, deviceName: name, spaces: [{ spaceId: "s1", name: "Work", tabs: [tab(url, "Docs", true)] }] }
      });
      expect((await put(laptop, "Laptop", "https://example.test/laptop#section-2")).body).toEqual({ status: "stored", spaces: 1 });
      expect((await put(desktop, "Desktop", "http://example.test/desktop")).status).toBe(200);

      const fromLaptop = await t.call("/api/sync/spaces", { bearer: laptop.installToken });
      expect(fromLaptop.status).toBe(200);
      expect(fromLaptop.body.devices).toHaveLength(1);
      expect(fromLaptop.body.devices[0]).toMatchObject({
        installId: desktop.installId, deviceName: "Desktop",
        spaces: [{ spaceId: "s1", name: "Work", tabs: [{ title: "Docs", url: "http://example.test/desktop", active: true }] }]
      });
      const fromDesktop = await t.call("/api/sync/spaces", { bearer: desktop.installToken });
      expect(fromDesktop.body.devices.map((d: any) => d.installId)).toEqual([laptop.installId]);
      // Fragments are stripped before storing.
      expect(fromDesktop.body.devices[0].spaces[0].tabs[0].url).toBe("https://example.test/laptop");

      // A session sees every install, or the others when it names one.
      const all = await t.call("/api/sync/spaces", { bearer: alice.token });
      expect(all.body.devices.map((d: any) => d.installId).sort()).toEqual([desktop.installId, laptop.installId].sort());
      const others = await t.call("/api/sync/spaces?installId=" + laptop.installId, { bearer: alice.token });
      expect(others.body.devices.map((d: any) => d.installId)).toEqual([desktop.installId]);

      // Uploading again replaces the snapshot.
      await put(laptop, "Laptop 2", "https://example.test/second");
      const again = await t.call("/api/sync/spaces", { bearer: desktop.installToken });
      expect(again.body.devices).toHaveLength(1);
      expect(again.body.devices[0]).toMatchObject({ deviceName: "Laptop 2" });
    });

    test("unlinked installs get 403; unknown credentials get 401", async () => {
      const { t } = await make();
      const device = await t.install();
      const body = { installId: device.installId, deviceName: "D", spaces: [] };
      const put = await t.call("/api/sync/spaces", { method: "PUT", bearer: device.installToken, body });
      expect(put.status).toBe(403);
      expect(put.body.errorCode).toBe("INSTALL_NOT_LINKED");
      expect((await t.call("/api/sync/spaces", { bearer: device.installToken })).status).toBe(403);
      expect((await t.call("/api/sync/profiles", { bearer: device.installToken })).status).toBe(403);
      expect((await t.call("/api/sync/profiles", { method: "PUT", bearer: device.installToken, body: { profiles: [] } })).status).toBe(403);
      expect((await t.call("/api/sync/spaces", { bearer: "x".repeat(43) })).status).toBe(401);
      expect((await t.call("/api/sync/spaces")).status).toBe(401);
      expect((await t.call("/api/sync/spaces", { method: "DELETE", bearer: device.installToken })).status).toBe(405);
    });

    test("accounts never see each other's snapshots or profiles", async () => {
      const { t } = await make();
      const alice = await t.signIn("a-" + crypto.randomUUID() + "@example.test");
      const bob = await t.signIn("b-" + crypto.randomUUID() + "@example.test");
      const aliceDevice = await t.install(alice);
      const aliceOther = await t.install(alice);
      const bobDevice = await t.install(bob);
      const space = [{ spaceId: "s", name: "Private", tabs: [tab("https://alice.example.test/secret")] }];
      await t.call("/api/sync/spaces", { method: "PUT", bearer: aliceDevice.installToken,
        body: { installId: aliceDevice.installId, deviceName: "A", spaces: space } });
      const profileId = crypto.randomUUID();
      await t.call("/api/sync/profiles", { method: "PUT", bearer: alice.token,
        body: { profiles: [{ profileSyncId: profileId, name: "Alice work", avatarIndex: 3 }] } });

      expect((await t.call("/api/sync/spaces", { bearer: bobDevice.installToken })).body.devices).toEqual([]);
      expect((await t.call("/api/sync/spaces", { bearer: bob.token })).body.devices).toEqual([]);
      expect((await t.call("/api/sync/profiles", { bearer: bobDevice.installToken })).body.profiles).toEqual([]);
      expect((await t.call("/api/sync/profiles", { bearer: bob.token })).body.profiles).toEqual([]);
      expect((await t.call("/api/sync/spaces", { bearer: aliceOther.installToken })).body.devices).toHaveLength(1);

      // Bob cannot upload as Alice's install, nor read as it.
      const spoof = await t.call("/api/sync/spaces", { method: "PUT", bearer: bob.token,
        body: { installId: aliceDevice.installId, deviceName: "X", spaces: [] } });
      expect(spoof.status).toBe(403);
      expect((await t.call("/api/sync/spaces?installId=" + aliceDevice.installId, { bearer: bob.token })).status).toBe(403);
      // An install token cannot speak for another install, even of the same account.
      expect((await t.call("/api/sync/spaces", { method: "PUT", bearer: bobDevice.installToken,
        body: { installId: aliceDevice.installId, deviceName: "X", spaces: [] } })).status).toBe(403);
      expect((await t.call("/api/sync/spaces", { method: "PUT", bearer: aliceOther.installToken,
        body: { installId: aliceDevice.installId, deviceName: "X", spaces: [] } })).status).toBe(403);
      // Bob cannot register Alice's profile ID: it names her sync data. (This
      // used to succeed, which handed Bob her bookmarks, history and the rest.)
      const taken = await t.call("/api/sync/profiles", { method: "PUT", bearer: bob.token,
        body: { profiles: [{ profileSyncId: profileId, name: "Bob's", avatarIndex: 1 }] } });
      expect(taken.status).toBe(409);
      expect(taken.body.errorCode).toBe("PROFILE_ID_TAKEN");
      // The case of a UUID does not make it another ID, and one clash rejects the whole request.
      const mixed = await t.call("/api/sync/profiles", { method: "PUT", bearer: bobDevice.installToken,
        body: { profiles: [{ profileSyncId: crypto.randomUUID(), name: "Fresh", avatarIndex: 0 },
          { profileSyncId: profileId.toUpperCase(), name: "Bob's", avatarIndex: 1 }] } });
      expect(mixed.status).toBe(409);
      const aliceProfiles = (await t.call("/api/sync/profiles", { bearer: alice.token })).body.profiles;
      expect(aliceProfiles).toHaveLength(1);
      expect(aliceProfiles[0]).toMatchObject({ profileSyncId: profileId, name: "Alice work", avatarIndex: 3, deleted: false });
      expect((await t.call("/api/sync/profiles", { bearer: bob.token })).body.profiles).toEqual([]);
      // Alice can still update her own profile.
      expect((await t.call("/api/sync/profiles", { method: "PUT", bearer: aliceOther.installToken,
        body: { profiles: [{ profileSyncId: profileId, name: "Alice work 2", avatarIndex: 3 }] } })).status).toBe(200);
    });

    test("unlinking an install takes its tabs and Spaces off the account's other devices", async () => {
      const { t } = await make();
      const alice = await t.signIn("u-" + crypto.randomUUID() + "@example.test");
      const laptop = await t.install(alice);
      const desktop = await t.install(alice);
      const phone = await t.install(alice);
      const put = (who: typeof laptop, name: string) => t.call("/api/sync/spaces", {
        method: "PUT", bearer: who.installToken,
        body: { installId: who.installId, deviceName: name, spaces: [{ spaceId: "s", name: "W", tabs: [tab("https://example.test/" + name)] }] }
      });
      for (const [who, name] of [[laptop, "Laptop"], [desktop, "Desktop"], [phone, "Phone"]] as const) {
        expect((await put(who, name)).status).toBe(200);
      }
      const ids = async (bearer: string, query = "") =>
        ((await t.call("/api/sync/spaces" + query, { bearer })).body.devices as any[]).map((d) => d.installId).sort();
      expect(await ids(desktop.installToken)).toEqual([laptop.installId, phone.installId].sort());

      // Signed out with its own token.
      expect((await t.call("/api/installs/unlink", { bearer: laptop.installToken, body: {} })).status).toBe(200);
      expect(await ids(desktop.installToken)).toEqual([phone.installId]);
      expect(await ids(alice.token)).toEqual([desktop.installId, phone.installId].sort());
      // Removed from the account by its session.
      expect((await t.call("/api/installs/unlink", { bearer: alice.token, body: { installId: phone.installId } })).status).toBe(200);
      expect(await ids(desktop.installToken)).toEqual([]);
      expect(await ids(alice.token)).toEqual([desktop.installId]);
      // An unlinked install no longer reaches sync, so it cannot put the snapshot back.
      expect((await put(laptop, "Laptop")).status).toBe(403);
      expect(await ids(alice.token)).toEqual([desktop.installId]);
    });

    test("profile avatars are limited to Chromium's default icons", async () => {
      const { t } = await make();
      const alice = await t.signIn("a-" + crypto.randomUUID() + "@example.test");
      const device = await t.install(alice);
      const put = (avatarIndex: number) => t.call("/api/sync/profiles", {
        method: "PUT", bearer: device.installToken,
        body: { profiles: [{ profileSyncId: crypto.randomUUID(), name: "P", avatarIndex }] }
      });
      expect((await put(55)).status).toBe(200);
      expect((await put(56)).status).toBe(400);
      expect((await put(1000)).status).toBe(400);
    });

    test("uploads are validated", async () => {
      const { t } = await make();
      const alice = await t.signIn("v-" + crypto.randomUUID() + "@example.test");
      const device = await t.install(alice);
      const put = (spaces: unknown, extra: Record<string, unknown> = {}) => t.call("/api/sync/spaces", {
        method: "PUT", bearer: device.installToken, body: { installId: device.installId, deviceName: "D", spaces, ...extra }
      });
      const space = (tabs: unknown[], spaceId = "s") => ({ spaceId, name: "N", tabs });
      expect((await put([space([tab("https://ok.example.test/a")])])).status).toBe(200);
      for (const url of ["chrome://settings", "file:///etc/passwd", "javascript:alert(1)", "devtools://x", "data:text/html,hi", "not a url", ""]) {
        expect((await put([space([tab(url)])])).status).toBe(400);
      }
      // 64 spaces are fine, 65 are not.
      const many = (n: number) => Array.from({ length: n }, (_, i) => space([], "s" + i));
      expect((await put(many(64))).status).toBe(200);
      expect((await put(many(65))).status).toBe(400);
      // 200 tabs are fine, 201 are not.
      const tabs = (n: number) => Array.from({ length: n }, (_, i) => tab("https://example.test/" + i));
      expect((await put([space(tabs(200))])).status).toBe(200);
      expect((await put([space(tabs(201))])).status).toBe(400);
      // Shapes.
      expect((await put([space([tab("https://a.test")], "same"), space([], "same")])).status).toBe(400);
      expect((await put("nope")).status).toBe(400);
      expect((await put([{ spaceId: "s", name: "N" }])).status).toBe(400);
      expect((await put([space([{ title: "t", url: "https://a.test" }])])).status).toBe(400);
      expect((await put([space([])], { deviceName: "" })).status).toBe(400);
      expect((await t.call("/api/sync/spaces", { method: "PUT", bearer: device.installToken, raw: "{" })).status).toBe(400);
      // 256 KB per install.
      const big = Array.from({ length: 64 }, (_, i) => space(Array.from({ length: 30 }, (__, j) =>
        tab("https://example.test/" + i + "/" + j + "/" + "p".repeat(300), "t".repeat(300))), "big" + i));
      const tooBig = await put(big);
      expect(tooBig.status).toBe(413);
      // The last accepted upload is intact.
      const view = await t.call("/api/sync/spaces", { bearer: alice.token });
      expect(view.body.devices[0].spaces).toHaveLength(1);
      expect(view.body.devices[0].spaces[0].tabs).toHaveLength(200);
    });

    test("profiles: upsert, tombstone and validation", async () => {
      const { t } = await make();
      const alice = await t.signIn("p-" + crypto.randomUUID() + "@example.test");
      const device = await t.install(alice);
      const other = await t.install(alice);
      const one = crypto.randomUUID();
      const two = crypto.randomUUID().toUpperCase();
      const put = (profiles: unknown, who: string = device.installToken) =>
        t.call("/api/sync/profiles", { method: "PUT", bearer: who, body: { profiles } });
      expect((await put([{ profileSyncId: one, name: "Home", avatarIndex: 1 }, { profileSyncId: two, name: "Work", avatarIndex: 2 }])).status).toBe(200);
      const listed = (await t.call("/api/sync/profiles", { bearer: other.installToken })).body.profiles as any[];
      expect(listed.map((p) => p.name).sort()).toEqual(["Home", "Work"]);
      expect(listed.find((p) => p.name === "Work").profileSyncId).toBe(two.toLowerCase());
      // Rename and delete from another install.
      await put([{ profileSyncId: one, name: "Home 2", avatarIndex: 4 }, { profileSyncId: two, name: "Work", avatarIndex: 2, deleted: true }], other.installToken);
      const after = (await t.call("/api/sync/profiles", { bearer: alice.token })).body.profiles as any[];
      expect(after.find((p) => p.profileSyncId === one)).toMatchObject({ name: "Home 2", avatarIndex: 4, deleted: false });
      expect(after.find((p) => p.profileSyncId === two.toLowerCase())).toMatchObject({ deleted: true });
      for (const bad of [
        [{ profileSyncId: "not-a-uuid", name: "x", avatarIndex: 0 }],
        [{ profileSyncId: one, name: "", avatarIndex: 0 }],
        [{ profileSyncId: one, name: "x", avatarIndex: -1 }],
        [{ profileSyncId: one, name: "x", avatarIndex: 1.5 }],
        [{ profileSyncId: one, name: "x", avatarIndex: 0, deleted: "yes" }],
        [{ profileSyncId: one, name: "x", avatarIndex: 0 }, { profileSyncId: one, name: "y", avatarIndex: 0 }],
        "nope"
      ]) {
        expect((await put(bad)).status).toBe(400);
      }
    });
  });
}

syncScenarios("memory", async () => ({ t: build(new MemoryInstallRegistry(), new MemorySyncStore()) }));

describe("the profile limit per account", () => {
  const profile = (id: string, extra: Record<string, unknown> = {}) => ({ profileSyncId: id, name: "P", avatarIndex: 0, deleted: false, ...extra });

  test("claims and uploads stop at SYNC_MAX_PROFILES, tombstones included; known IDs still update", async () => {
    const store = new MemorySyncStore();
    const ids = Array.from({ length: SYNC_MAX_PROFILES }, () => crypto.randomUUID());
    for (const id of ids) expect(await store.claimProfile("alice", id, 1)).toBe("claimed");
    expect(await store.claimProfile("alice", crypto.randomUUID(), 1)).toBe("limit");
    await expect(store.upsertProfiles("alice", [profile(crypto.randomUUID())], 1)).rejects.toBeInstanceOf(SyncProfileLimitError);
    // A tombstone still counts; an update of a known ID is not new.
    await store.upsertProfiles("alice", [profile(ids[0]!, { deleted: true })], 1);
    expect(await store.claimProfile("alice", crypto.randomUUID(), 1)).toBe("limit");
    await store.upsertProfiles("alice", [profile(ids[1]!, { name: "Renamed" })], 1);
    // Another account has its own allowance.
    expect(await store.claimProfile("bob", crypto.randomUUID(), 1)).toBe("claimed");
  });

  test("hidden profiles are listed as hidden and stay owned", async () => {
    const store = new MemorySyncStore();
    const id = crypto.randomUUID();
    await store.upsertProfiles("alice", [profile(id, { hidden: true })], 1);
    expect((await store.listProfiles("alice"))[0]).toMatchObject({ hidden: true, deleted: false });
    expect(await store.claimProfile("alice", id, 2)).toBe("owned");
    await store.upsertProfiles("alice", [profile(id)], 3);
    expect((await store.listProfiles("alice"))[0]).toMatchObject({ hidden: false });
  });
});

describe("sync reap on the memory store", () => {
  test("the reaper route drops snapshots older than 30 days and reports how many", async () => {
    const sync = new MemorySyncStore();
    const t = build(new MemoryInstallRegistry(), sync);
    const alice = await t.signIn("reap-" + crypto.randomUUID() + "@example.test");
    const stale = await t.install(alice);
    const fresh = await t.install(alice);
    const body = (who: typeof stale) => ({ installId: who.installId, deviceName: "D", spaces: [] });
    const realNow = Date.now;
    try {
      Date.now = () => realNow() - (SYNC_SNAPSHOT_TTL_MS + DAY);
      await t.call("/api/sync/spaces", { method: "PUT", bearer: stale.installToken, body: body(stale) });
    } finally {
      Date.now = realNow;
    }
    await t.call("/api/sync/spaces", { method: "PUT", bearer: fresh.installToken, body: body(fresh) });
    expect((await t.call("/api/cron/reap", { bearer: "wrong-secret-0123456789" })).status).toBe(401);
    const reaped = await t.call("/api/cron/reap", { bearer: CRON });
    expect(reaped.body).toMatchObject({ snapshotsDropped: 1 });
    expect((await sync.listSnapshots(alice.userId)).map((s) => s.installId)).toEqual([fresh.installId]);
  });

  test("without a sync store the sync routes are not found", async () => {
    const launcher = new Launcher({
      registry: new MemorySandboxRegistry(), boat: unusedBoat, launcherSecret: "launcher-secret-that-is-at-least-32-chars",
      launcherOrigin: ORIGIN, goldenSnapshot: "golden", maxRunning: 10
    });
    const auth = createProductBetterAuth({
      publicOrigin: ORIGIN, secret: SECRET, signUpAllowlist: [],
      database: memoryAdapter({ user: [], session: [], account: [], verification: [] })
    });
    const provider = new BetterAuthLoginProvider({ publicOrigin: ORIGIN, sessions: new MemoryProductSessionStore() });
    const handle = createLauncherHandler({
      provider, launcher, installs: new MemoryInstallRegistry(), cronSecret: CRON,
      authRoutes: createProductAuthRoutes({ auth, provider, publicOrigin: ORIGIN, signUpOpen: false })
    });
    expect((await handle(new Request(ORIGIN + "/api/sync/spaces")))!.status).toBe(404);
  });
});

const databaseUrl = process.env.CLOUD_CHROME_AUTH_TEST_DATABASE_URL;
// On CI a missing database must fail the run: a silently skipped suite would leave the code production runs untested.
test("CI provides a test database, so the Postgres suites run instead of being skipped", () => {
  if (process.env.CI !== undefined) {
    expect(databaseUrl).toBeDefined();
  }
});
describe.skipIf(databaseUrl === undefined && process.env.CI === undefined)("synced spaces and profiles on Postgres", () => {
  let client: ReturnType<typeof createAuthDatabaseClient>;
  const emails: string[] = [];
  const installIds: string[] = [];
  beforeAll(async () => {
    client = createAuthDatabaseClient(databaseUrl!, { maxConnections: 4 });
    await migrate(client.db, { migrationsFolder: new URL("../../auth/drizzle", import.meta.url).pathname });
  });
  afterAll(async () => {
    // Deleting the accounts cascades to their snapshots and profiles.
    await client.db.delete(cloudInstall).where(inArray(cloudInstall.installId, installIds));
    await client.db.delete(user).where(inArray(user.id, emails));
    await client?.close();
  });

  function postgresHarness() {
    const installs = new DrizzleInstallRegistry(client.db);
    const original = installs.register.bind(installs);
    installs.register = async (nowMs, cap) => {
      const result = await original(nowMs, cap);
      if (result !== "cap_reached") installIds.push(result.installId);
      return result;
    };
    return build(installs, new DrizzleSyncStore(client.db));
  }

  // Sessions come from the in-memory Better Auth, so Postgres needs the user rows its foreign keys point at.
  syncScenarios("postgres", async () => {
    const t = postgresHarness();
    const signIn = t.signIn;
    const ensureUser = async (userId: string) => {
      await client.db.insert(user).values({ id: userId, name: "S", email: userId + "@sync.example.test" }).onConflictDoNothing();
      emails.push(userId);
    };
    const wrapped: Harness = {
      ...t,
      signIn: async (email: string) => {
        const result = await signIn(email);
        await ensureUser(result.userId);
        return result;
      }
    };
    return { t: wrapped };
  });

  test("reap drops snapshots of installs unseen for 30 days, keeps installs seen since, and deletes old tombstones", async () => {
    const t = postgresHarness();
    const alice = await t.signIn("reap-" + crypto.randomUUID() + "@example.test");
    await client.db.insert(user).values({ id: alice.userId, name: "S", email: alice.userId + "@sync.example.test" }).onConflictDoNothing();
    emails.push(alice.userId);
    const unseen = await t.install(alice);
    const seen = await t.install(alice);
    const recent = await t.install(alice);
    const store = new DrizzleSyncStore(client.db);
    const old = new Date(Date.now() - 40 * DAY);
    for (const install of [unseen, seen, recent]) {
      await store.putSnapshot(alice.userId, install.installId, "D", [], install === recent ? Date.now() : old.getTime());
    }
    await client.db.update(cloudInstall).set({ lastSeenAt: old }).where(eq(cloudInstall.installId, unseen.installId));
    await client.db.update(cloudInstall).set({ lastSeenAt: new Date() }).where(eq(cloudInstall.installId, seen.installId));
    const goneProfile = crypto.randomUUID();
    const liveProfile = crypto.randomUUID();
    await store.upsertProfiles(alice.userId, [
      { profileSyncId: goneProfile, name: "Gone", avatarIndex: 0, deleted: true },
      { profileSyncId: liveProfile, name: "Live", avatarIndex: 0, deleted: false }
    ], old.getTime());

    expect(await store.reap(Date.now() - SYNC_SNAPSHOT_TTL_MS)).toBe(1);
    const left = (await store.listSnapshots(alice.userId)).map((s) => s.installId).sort();
    expect(left).toEqual([recent.installId, seen.installId].sort());
    expect((await store.listProfiles(alice.userId)).map((p) => p.profileSyncId)).toEqual([liveProfile]);
  });

  test("reap also drops the snapshot of an install that is no longer linked, however fresh", async () => {
    const t = postgresHarness();
    const alice = await t.signIn("unl-" + crypto.randomUUID() + "@example.test");
    await client.db.insert(user).values({ id: alice.userId, name: "S", email: alice.userId + "@sync.example.test" }).onConflictDoNothing();
    emails.push(alice.userId);
    const linked = await t.install(alice);
    const gone = await t.install(alice);
    const store = new DrizzleSyncStore(client.db);
    for (const install of [linked, gone]) {
      await store.putSnapshot(alice.userId, install.installId, "D", [], Date.now());
    }
    await new DrizzleInstallRegistry(client.db).unlink(gone.installId);
    expect(await store.reap(Date.now() - SYNC_SNAPSHOT_TTL_MS)).toBe(1);
    expect((await store.listSnapshots(alice.userId)).map((s) => s.installId)).toEqual([linked.installId]);
  });

  test("one account owns a profile ID: claims, clashes and concurrent claims on Postgres", async () => {
    const t = postgresHarness();
    const alice = await t.signIn("own-a-" + crypto.randomUUID() + "@example.test");
    const bob = await t.signIn("own-b-" + crypto.randomUUID() + "@example.test");
    for (const who of [alice, bob]) {
      await client.db.insert(user).values({ id: who.userId, name: "S", email: who.userId + "@sync.example.test" }).onConflictDoNothing();
      emails.push(who.userId);
    }
    const store = new DrizzleSyncStore(client.db);
    const id = crypto.randomUUID();
    expect(await store.claimProfile(alice.userId, id, Date.now())).toBe("claimed");
    expect(await store.claimProfile(alice.userId, id.toUpperCase(), Date.now())).toBe("owned");
    expect(await store.claimProfile(bob.userId, id, Date.now())).toBe("taken");
    await expect(store.upsertProfiles(bob.userId, [{ profileSyncId: id, name: "Mine", avatarIndex: 0, deleted: false }], Date.now()))
      .rejects.toBeInstanceOf(SyncProfileTakenError);
    expect((await store.listProfiles(bob.userId))).toEqual([]);
    await store.upsertProfiles(alice.userId, [{ profileSyncId: id, name: "Work", avatarIndex: 2, deleted: true }], Date.now());
    expect(await store.claimProfile(alice.userId, id, Date.now())).toBe("deleted");
    // Two accounts claiming one new ID at once: exactly one wins.
    const raced = crypto.randomUUID();
    const results = await Promise.all([alice, bob, alice, bob].map((who) => store.claimProfile(who.userId, raced, Date.now())));
    expect(results.filter((result) => result === "claimed")).toHaveLength(1);
    const owner = (await client.db.select().from(accountProfile).where(eq(accountProfile.profileSyncId, raced)));
    expect(owner).toHaveLength(1);
    // A racing upload for the same new ID from two accounts: one is refused, nothing throws otherwise.
    const uploaded = crypto.randomUUID();
    const uploads = await Promise.allSettled([alice, bob].map((who) =>
      store.upsertProfiles(who.userId, [{ profileSyncId: uploaded, name: "N", avatarIndex: 0, deleted: false }], Date.now())));
    expect(uploads.filter((result) => result.status === "fulfilled")).toHaveLength(1);
    expect((uploads.find((result) => result.status === "rejected") as PromiseRejectedResult).reason).toBeInstanceOf(SyncProfileTakenError);
  });

  test("the profile limit holds under concurrent first requests and uploads for one account", async () => {
    const t = postgresHarness();
    const alice = await t.signIn("cap-" + crypto.randomUUID() + "@example.test");
    await client.db.insert(user).values({ id: alice.userId, name: "S", email: alice.userId + "@sync.example.test" }).onConflictDoNothing();
    emails.push(alice.userId);
    const store = new DrizzleSyncStore(client.db);
    const claims = await Promise.all(Array.from({ length: SYNC_MAX_PROFILES + 50 }, () => store.claimProfile(alice.userId, crypto.randomUUID(), Date.now())));
    expect(claims.filter((result) => result === "claimed")).toHaveLength(SYNC_MAX_PROFILES);
    expect(claims.filter((result) => result === "limit")).toHaveLength(50);
    expect(await client.db.select().from(accountProfile).where(eq(accountProfile.userId, alice.userId))).toHaveLength(SYNC_MAX_PROFILES);
    expect((await store.listProfiles(alice.userId))).toHaveLength(SYNC_MAX_PROFILES);
    await expect(store.upsertProfiles(alice.userId, [{ profileSyncId: crypto.randomUUID(), name: "N", avatarIndex: 0, deleted: false }], Date.now()))
      .rejects.toBeInstanceOf(SyncProfileLimitError);
    // An upload that mixes known and new IDs is refused whole, and storing nothing.
    const known = (await store.listProfiles(alice.userId))[0]!.profileSyncId;
    await expect(store.upsertProfiles(alice.userId, [
      { profileSyncId: known, name: "Changed", avatarIndex: 0, deleted: false }, { profileSyncId: crypto.randomUUID(), name: "N", avatarIndex: 0, deleted: false }
    ], Date.now())).rejects.toBeInstanceOf(SyncProfileLimitError);
    expect((await store.listProfiles(alice.userId)).find((p) => p.profileSyncId === known)!.name).not.toBe("Changed");
    // Concurrent uploads of new IDs cannot slip past the count either.
    const bob = await t.signIn("cap-b-" + crypto.randomUUID() + "@example.test");
    await client.db.insert(user).values({ id: bob.userId, name: "S", email: bob.userId + "@sync.example.test" }).onConflictDoNothing();
    emails.push(bob.userId);
    const raced = await Promise.allSettled(Array.from({ length: 8 }, () => store.upsertProfiles(bob.userId,
      Array.from({ length: 20 }, () => ({ profileSyncId: crypto.randomUUID(), name: "N", avatarIndex: 0, deleted: false })), Date.now())));
    expect(raced.filter((r) => r.status === "fulfilled")).toHaveLength(5);
    expect((await store.listProfiles(bob.userId))).toHaveLength(100);
  });

  test("deleting the account removes its snapshots and profiles", async () => {
    const t = postgresHarness();
    const alice = await t.signIn("gone-" + crypto.randomUUID() + "@example.test");
    await client.db.insert(user).values({ id: alice.userId, name: "S", email: alice.userId + "@sync.example.test" }).onConflictDoNothing();
    const device = await t.install(alice);
    const store = new DrizzleSyncStore(client.db);
    await store.putSnapshot(alice.userId, device.installId, "D", [], Date.now());
    await store.upsertProfiles(alice.userId, [{ profileSyncId: crypto.randomUUID(), name: "P", avatarIndex: 0, deleted: false }], Date.now());
    await client.db.delete(user).where(eq(user.id, alice.userId));
    expect(await client.db.select().from(deviceSpaceSnapshot).where(eq(deviceSpaceSnapshot.userId, alice.userId))).toEqual([]);
    expect(await client.db.select().from(accountProfile).where(eq(accountProfile.userId, alice.userId))).toEqual([]);
  });
});
