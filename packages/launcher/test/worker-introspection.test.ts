import { afterEach, describe, expect, test } from "bun:test";
import { memoryAdapter } from "better-auth/adapters/memory";
import {
  BetterAuthLoginProvider,
  createProductAuthRoutes,
  createProductBetterAuth,
  DEFAULT_LOOPBACK_REDIRECT,
  MemoryProductSessionStore
} from "@cloud-chrome/auth";
import { createStandaloneControlPlane } from "@cloud-chrome/control-plane";
import { WorkerActivity } from "../../../services/control-plane/src/activity";
import {
  LauncherSessionProvider, startLauncherHeartbeat
} from "../../../services/control-plane/src/auth/launcher-session-provider";
import {
  createLauncherHandler, installKey, Launcher, MemoryInstallRegistry, MemorySandboxRegistry, nativeBridgeToken, sandboxSecret,
  type BoatApi
} from "../src";

const LAUNCHER_SECRET = "launcher-secret-that-is-at-least-32-chars";
const SANDBOX = "bx_worker01";
const cleanups: Array<() => unknown> = [];
afterEach(async () => {
  for (const cleanup of cleanups.splice(0).reverse()) await cleanup();
});

/** A launcher on a real loopback port, with a sandbox already registered as running. */
async function launcherServer() {
  const listener = Bun.serve({ hostname: "127.0.0.1", port: 0, fetch: () => new Response("starting") });
  const origin = "http://127.0.0.1:" + listener.port;
  const auth = createProductBetterAuth({
    publicOrigin: origin, secret: "auth-secret-that-is-at-least-32-characters", signUpAllowlist: ["*"],
    database: memoryAdapter({ user: [], session: [], account: [], verification: [] })
  });
  const provider = new BetterAuthLoginProvider({ publicOrigin: origin, sessions: new MemoryProductSessionStore() });
  const registry = new MemorySandboxRegistry();
  const launcher = new Launcher({
    registry, boat: {} as BoatApi, launcherSecret: LAUNCHER_SECRET, launcherOrigin: origin, goldenSnapshot: "golden"
  });
  const installs = new MemoryInstallRegistry();
  const handle = createLauncherHandler({
    provider, launcher, installs, cronSecret: "cron-secret-0123456789",
    authRoutes: createProductAuthRoutes({ auth, provider, publicOrigin: origin, signUpOpen: true })
  });
  listener.reload({ fetch: async (request) => await handle(request) ?? new Response("nf", { status: 404 }) });
  cleanups.push(() => listener.stop(true));

  const post = (path: string, body: unknown, headers: Record<string, string> = {}) => fetch(origin + path, {
    method: "POST", headers: { "content-type": "application/json", origin, ...headers }, body: JSON.stringify(body)
  });
  async function signIn(email: string) {
    const signUp = await post("/auth/api/sign-up/email", { email, password: "correct horse battery", name: "T" });
    const cookie = signUp.headers.getSetCookie().map((c) => c.split(";")[0]).join("; ");
    const start = await (await post("/api/product/login/start", { redirectUri: DEFAULT_LOOPBACK_REDIRECT })).json() as any;
    const decision = await (await post("/auth/authorize", { flow: start.flowId, decision: "allow" }, { cookie })).json() as any;
    const code = new URL(decision.redirectTo).searchParams.get("code");
    const session = await (await post("/api/product/login/complete", {
      flowId: start.flowId, state: start.state, redirectUri: DEFAULT_LOOPBACK_REDIRECT, code
    })).json() as any;
    return { token: session.sessionId as string, subjectId: session.subjectId as string };
  }
  return { origin, registry, provider, installs, signIn, post };
}

describe("worker sessions through the launcher", () => {
  test("the owner reaches their worker, others do not, and logout reaches the launcher", async () => {
    const l = await launcherServer();
    const owner = await l.signIn("owner@example.test");
    const other = await l.signIn("other@example.test");
    const ownerId = l.provider.userIdFor(owner.subjectId)!;
    await l.registry.approve(ownerId, Date.now());
    await l.registry.update(ownerId, { sandboxId: SANDBOX, status: "running" });

    const activity = new WorkerActivity();
    const worker = createStandaloneControlPlane({
      authToken: "operator-token-for-tests",
      hostname: "127.0.0.1",
      port: 0,
      principalId: owner.subjectId,
      activity,
      productIdentityProvider: new LauncherSessionProvider({
        launcherOrigin: l.origin, sandboxId: SANDBOX, sandboxSecret: await sandboxSecret(LAUNCHER_SECRET, SANDBOX), cacheMs: 0
      })
    });
    cleanups.push(() => worker.stop());
    const spaces = (token: string) => fetch(new URL("/product/spaces", worker.commandUrl), {
      headers: { authorization: "Bearer " + token }
    });

    const mine = await spaces(owner.token);
    expect(mine.status).toBe(200);
    const listed = await mine.json() as any;
    expect(JSON.stringify(listed)).toContain(worker.spaceId);
    expect((await spaces(other.token)).status).toBe(403);
    expect((await spaces("not-a-real-session-token-000000")).status).toBe(403);
    expect(activity.idleForMs()).toBeLessThan(1_000);

    const logout = await fetch(new URL("/product/logout", worker.commandUrl), {
      method: "POST", headers: { authorization: "Bearer " + owner.token }
    });
    expect(logout.status).toBe(200);
    expect(await l.provider.getSession(owner.token)).toBeUndefined();
    expect((await spaces(owner.token)).status).toBe(403);
  });

  test("an install token reaches its own worker and no other", async () => {
    const l = await launcherServer();
    const mine = await (await l.post("/api/installs", {})).json() as { installId: string; installToken: string };
    const theirs = await (await l.post("/api/installs", {})).json() as { installId: string; installToken: string };
    const key = installKey(mine.installId);
    await l.registry.approve(key, Date.now());
    await l.registry.update(key, { sandboxId: SANDBOX, status: "running" });

    const worker = createStandaloneControlPlane({
      authToken: "operator-token-for-tests",
      hostname: "127.0.0.1",
      port: 0,
      principalId: l.provider.subjectFor(key),
      activity: new WorkerActivity(),
      productIdentityProvider: new LauncherSessionProvider({
        launcherOrigin: l.origin, sandboxId: SANDBOX, sandboxSecret: await sandboxSecret(LAUNCHER_SECRET, SANDBOX), cacheMs: 0
      })
    });
    cleanups.push(() => worker.stop());
    const spaces = (token: string) => fetch(new URL("/product/spaces", worker.commandUrl), {
      headers: { authorization: "Bearer " + token }
    });

    const allowed = await spaces(mine.installToken);
    expect(allowed.status).toBe(200);
    expect(JSON.stringify(await allowed.json())).toContain(worker.spaceId);
    expect((await spaces(theirs.installToken)).status).toBe(403);
  });

  test("the owner pairs a native Space with the launcher-derived bridge token", async () => {
    const l = await launcherServer();
    const owner = await l.signIn("owner@example.test");
    const ownerId = l.provider.userIdFor(owner.subjectId)!;
    await l.registry.approve(ownerId, Date.now());
    await l.registry.update(ownerId, { sandboxId: SANDBOX, status: "running", workerOrigin: "https://worker.example.test" });

    // The running reply carries the token for the signed-in caller only.
    const reply = await fetch(l.origin + "/api/sandbox", { headers: { authorization: "Bearer " + owner.token } });
    const running = await reply.json() as { state: string; nativeBridgeToken?: string };
    expect(running.state).toBe("running");
    const token = await nativeBridgeToken(LAUNCHER_SECRET, SANDBOX);
    expect(running.nativeBridgeToken).toBe(token);
    expect(JSON.stringify(await (await fetch(l.origin + "/api/sandbox")).json())).not.toContain(token);

    const worker = createStandaloneControlPlane({
      authToken: "operator-token-for-tests",
      hostname: "127.0.0.1",
      port: 0,
      principalId: owner.subjectId,
      activity: new WorkerActivity(),
      nativeBridgeToken: token,
      productIdentityProvider: new LauncherSessionProvider({
        launcherOrigin: l.origin, sandboxId: SANDBOX, sandboxSecret: await sandboxSecret(LAUNCHER_SECRET, SANDBOX), cacheMs: 0
      })
    });
    cleanups.push(() => worker.stop());
    const bind = (bridge: string | undefined) => fetch(new URL("/product/native-spaces/bind", worker.commandUrl), {
      method: "POST",
      headers: {
        authorization: "Bearer " + owner.token, "content-type": "application/json",
        ...(bridge === undefined ? {} : { "x-cloud-chrome-native-bridge": bridge })
      },
      body: JSON.stringify({
        spaceId: worker.spaceId, runtimeGeneration: worker.runtimeGeneration,
        localSpaceId: "local-1", profileRef: "native-profile-1", nativeInstanceId: "install-1"
      })
    });
    expect((await bind(undefined)).status).toBe(403);
    expect((await bind(await nativeBridgeToken(LAUNCHER_SECRET, "bx_other"))).status).toBe(403);
    const paired = await bind(token);
    expect(paired.status).toBeLessThan(300);
    expect(await paired.json()).toMatchObject({ spaceId: worker.spaceId, localSpaceId: "local-1" });
  });

  test("a wrong sandbox secret is refused by the launcher", async () => {
    const l = await launcherServer();
    const owner = await l.signIn("owner2@example.test");
    const ownerId = l.provider.userIdFor(owner.subjectId)!;
    await l.registry.approve(ownerId, Date.now());
    await l.registry.update(ownerId, { sandboxId: SANDBOX, status: "running" });
    const forged = new LauncherSessionProvider({
      launcherOrigin: l.origin, sandboxId: SANDBOX, sandboxSecret: "f".repeat(43)
    });
    await expect(forged.getSession(owner.token)).rejects.toThrow("launcher_introspection_failed_401");
  });

  test("heartbeats record idle time and stop the sandbox after the window", async () => {
    const l = await launcherServer();
    const owner = await l.signIn("idle@example.test");
    const ownerId = l.provider.userIdFor(owner.subjectId)!;
    await l.registry.approve(ownerId, Date.now());
    await l.registry.update(ownerId, { sandboxId: SANDBOX, status: "running", lastActiveAtMs: Date.now() });
    const secret = await sandboxSecret(LAUNCHER_SECRET, SANDBOX);
    const logs: unknown[] = [];
    const stop = startLauncherHeartbeat({
      launcherOrigin: l.origin, sandboxId: SANDBOX, sandboxSecret: secret,
      idleForMs: () => 5 * 60_000, intervalMs: 60_000, log: (entry) => logs.push(entry)
    });
    cleanups.push(stop);
    for (let i = 0; i < 50 && ((await l.registry.get(ownerId))!.lastActiveAtMs ?? 0) > Date.now() - 4 * 60_000; i += 1) {
      await Bun.sleep(20);
    }
    const record = (await l.registry.get(ownerId))!;
    expect(Date.now() - record.lastActiveAtMs!).toBeGreaterThanOrEqual(5 * 60_000 - 1_000);
    expect(record.status).toBe("running");
    expect(logs).toEqual([]);
  });
});
