import { afterAll, beforeAll, describe, expect, test } from "bun:test";
import { memoryAdapter } from "better-auth/adapters/memory";
import { drizzleAdapter } from "better-auth/adapters/drizzle";
import { migrate } from "drizzle-orm/postgres-js/migrator";
import { IdentityProviderError } from "@cloud-chrome/identity";
import {
  authSchema,
  BetterAuthLoginProvider,
  createAuthDatabaseClient,
  createProductAuthRoutes,
  createProductBetterAuth,
  DEFAULT_LOOPBACK_REDIRECT,
  DrizzleLoginFlowStore,
  DrizzleProductSessionStore,
  isAllowedEmail,
  MemoryProductSessionStore,
  type LoginFlowStore,
  type ProductAuthDatabase,
  type ProductSessionStore
} from "../src";

const ORIGIN = "https://cloud.example.test";
const SECRET = "test-secret-that-is-at-least-32-characters-long";

interface Harness {
  provider: BetterAuthLoginProvider;
  routes: ReturnType<typeof createProductAuthRoutes>;
}

function harness(
  database: ProductAuthDatabase, sessions: ProductSessionStore, allowlist = ["@example.test"], flows?: LoginFlowStore
): Harness {
  const auth = createProductBetterAuth({ publicOrigin: ORIGIN, secret: SECRET, database, signUpAllowlist: allowlist });
  const provider = new BetterAuthLoginProvider({ publicOrigin: ORIGIN, sessions, ...(flows ? { flows } : {}) });
  return { provider, routes: createProductAuthRoutes({ auth, provider, publicOrigin: ORIGIN, signUpOpen: allowlist.length > 0 }) };
}

function memoryHarness(allowlist?: string[]): Harness {
  return harness(memoryAdapter({ user: [], session: [], account: [], verification: [] }), new MemoryProductSessionStore(), allowlist);
}

let ip = 0;
function post(path: string, body: unknown, headers: Record<string, string> = {}): Request {
  ip += 1;
  return new Request("http://127.0.0.1:8787" + path, {
    method: "POST",
    headers: { "content-type": "application/json", origin: ORIGIN, "x-forwarded-for": "198.51.100." + (ip % 250), ...headers },
    body: JSON.stringify(body)
  });
}

function cookieFrom(response: Response): string {
  return response.headers.getSetCookie().map((cookie) => cookie.split(";")[0]).join("; ");
}

async function signUp(h: Harness, email: string, password = "correct horse battery"): Promise<string> {
  const response = await h.routes.handle(post("/auth/api/sign-up/email", { email, password, name: "Test" }));
  expect(response.status).toBe(200);
  const cookie = cookieFrom(response);
  expect(cookie).toContain("__Secure-better-auth.session_token=");
  return cookie;
}

async function approve(h: Harness, flowId: string, cookie: string): Promise<URL> {
  const response = await h.routes.handle(post("/auth/authorize", { flow: flowId, decision: "allow" }, { cookie }));
  expect(response.status).toBe(200);
  return new URL((await response.json() as { redirectTo: string }).redirectTo);
}

async function fullSignIn(h: Harness, email: string): Promise<{ sessionId: string; subjectId: string }> {
  const cookie = await signUp(h, email);
  const start = await h.provider.beginLogin({ redirectUri: DEFAULT_LOOPBACK_REDIRECT });
  const callback = await approve(h, start.flowId, cookie);
  expect(callback.origin + callback.pathname).toBe(DEFAULT_LOOPBACK_REDIRECT);
  expect(callback.searchParams.get("state")).toBe(start.state);
  return h.provider.completeLogin({
    flowId: start.flowId,
    redirectUri: DEFAULT_LOOPBACK_REDIRECT,
    state: start.state,
    code: callback.searchParams.get("code")!
  });
}

describe("product email/password sign-in", () => {
  test("authorization URL stays under the issuer path the native browser checks", async () => {
    const h = memoryHarness();
    const start = await h.provider.beginLogin({ redirectUri: DEFAULT_LOOPBACK_REDIRECT });
    const url = new URL(start.authorizationUrl);
    expect(h.provider.issuer).toBe(ORIGIN + "/auth");
    expect(url.origin).toBe(ORIGIN);
    expect(url.pathname.startsWith("/auth/")).toBe(true);
    expect(url.search.length).toBeGreaterThan(0);
  });

  test("sign-up, approval and code exchange yield a revocable product session", async () => {
    const h = memoryHarness();
    const session = await fullSignIn(h, "owner@example.test");
    expect(session.subjectId.startsWith(ORIGIN + "/auth#")).toBe(true);
    const found = await h.provider.getSession(session.sessionId);
    expect(found?.subjectId).toBe(session.subjectId);
    expect(found!.expiresAtMs - found!.issuedAtMs).toBe(15 * 60_000);
    await h.provider.revokeSession(session.sessionId);
    expect(await h.provider.getSession(session.sessionId)).toBeUndefined();
  });

  test("a returning signed-in user sees Continue and can approve without a password", async () => {
    const h = memoryHarness();
    const cookie = await signUp(h, "again@example.test");
    const start = await h.provider.beginLogin({ redirectUri: DEFAULT_LOOPBACK_REDIRECT });
    const page = await h.routes.handle(new Request(start.authorizationUrl.replace(ORIGIN, "http://127.0.0.1:8787"), {
      headers: { cookie }
    }));
    expect(page.status).toBe(200);
    const text = await page.text();
    expect(text).toContain("again@example.test");
    expect(text).toContain("Continue");
    expect(page.headers.get("content-security-policy")).toContain("frame-ancestors 'none'");
  });

  test("codes are single use and bound to state and redirect", async () => {
    const h = memoryHarness();
    const cookie = await signUp(h, "replay@example.test");
    const start = await h.provider.beginLogin({ redirectUri: DEFAULT_LOOPBACK_REDIRECT });
    const code = (await approve(h, start.flowId, cookie)).searchParams.get("code")!;
    const reapprove = await h.routes.handle(post("/auth/authorize", { flow: start.flowId, decision: "allow" }, { cookie }));
    expect(reapprove.status).toBe(410);
    await expect(h.provider.completeLogin({
      flowId: start.flowId, redirectUri: DEFAULT_LOOPBACK_REDIRECT, state: "x".repeat(32), code
    })).rejects.toMatchObject({ code: "LOGIN_STATE_MISMATCH" });
    await h.provider.completeLogin({ flowId: start.flowId, redirectUri: DEFAULT_LOOPBACK_REDIRECT, state: start.state, code });
    await expect(h.provider.completeLogin({
      flowId: start.flowId, redirectUri: DEFAULT_LOOPBACK_REDIRECT, state: start.state, code
    })).rejects.toMatchObject({ code: "LOGIN_FLOW_NOT_FOUND" });
  });

  test("a wrong code consumes the flow", async () => {
    const h = memoryHarness();
    const cookie = await signUp(h, "guess@example.test");
    const start = await h.provider.beginLogin({ redirectUri: DEFAULT_LOOPBACK_REDIRECT });
    const code = (await approve(h, start.flowId, cookie)).searchParams.get("code")!;
    await expect(h.provider.completeLogin({
      flowId: start.flowId, redirectUri: DEFAULT_LOOPBACK_REDIRECT, state: start.state, code: code + "x"
    })).rejects.toMatchObject({ code: "LOGIN_CODE_INVALID" });
    await expect(h.provider.completeLogin({
      flowId: start.flowId, redirectUri: DEFAULT_LOOPBACK_REDIRECT, state: start.state, code
    })).rejects.toMatchObject({ code: "LOGIN_FLOW_NOT_FOUND" });
  });

  test("an unapproved flow cannot be exchanged", async () => {
    const h = memoryHarness();
    const start = await h.provider.beginLogin({ redirectUri: DEFAULT_LOOPBACK_REDIRECT });
    await expect(h.provider.completeLogin({
      flowId: start.flowId, redirectUri: DEFAULT_LOOPBACK_REDIRECT, state: start.state, code: "anything"
    })).rejects.toBeInstanceOf(IdentityProviderError);
  });

  test("approval rejects cross-origin requests and anonymous callers", async () => {
    const h = memoryHarness();
    const cookie = await signUp(h, "csrf@example.test");
    const start = await h.provider.beginLogin({ redirectUri: DEFAULT_LOOPBACK_REDIRECT });
    const crossOrigin = await h.routes.handle(post("/auth/authorize", { flow: start.flowId, decision: "allow" },
      { cookie, origin: "https://attacker.example" }));
    expect(crossOrigin.status).toBe(403);
    const anonymous = await h.routes.handle(post("/auth/authorize", { flow: start.flowId, decision: "allow" }));
    expect(anonymous.status).toBe(401);
  });

  test("deny reports access_denied to the loopback callback", async () => {
    const h = memoryHarness();
    const start = await h.provider.beginLogin({ redirectUri: DEFAULT_LOOPBACK_REDIRECT });
    const response = await h.routes.handle(post("/auth/authorize", { flow: start.flowId, decision: "deny" }));
    const url = new URL((await response.json() as { redirectTo: string }).redirectTo);
    expect(url.searchParams.get("error")).toBe("access_denied");
    expect(await h.provider.describeFlow(start.flowId)).toBeUndefined();
  });

  test("unregistered redirects are refused", async () => {
    const h = memoryHarness();
    await expect(h.provider.beginLogin({ redirectUri: "http://127.0.0.1:1/callback" }))
      .rejects.toThrow(IdentityProviderError);
  });

  test("sign-up honours the allowlist and is closed when it is empty", async () => {
    const h = memoryHarness(["invited@other.test"]);
    const denied = await h.routes.handle(post("/auth/api/sign-up/email",
      { email: "stranger@other.test", password: "correct horse battery", name: "S" }));
    expect(denied.status).toBeGreaterThanOrEqual(400);
    const allowed = await h.routes.handle(post("/auth/api/sign-up/email",
      { email: "invited@other.test", password: "correct horse battery", name: "I" }));
    expect(allowed.status).toBe(200);
    const closed = memoryHarness([]);
    const none = await closed.routes.handle(post("/auth/api/sign-up/email",
      { email: "anyone@example.test", password: "correct horse battery", name: "A" }));
    expect(none.status).toBeGreaterThanOrEqual(400);
    expect(isAllowedEmail("A@Example.Test", ["@example.test"])).toBe(true);
    expect(isAllowedEmail("a@example.test.evil", ["@example.test"])).toBe(false);
    expect(isAllowedEmail("anyone@anywhere.test", ["*"])).toBe(true);
    expect(isAllowedEmail("not-an-email", ["*"])).toBe(false);
    const open = memoryHarness(["*"]);
    const anyone = await open.routes.handle(post("/auth/api/sign-up/email",
      { email: "anyone@anywhere.test", password: "correct horse battery", name: "A" }));
    expect(anyone.status).toBe(200);
  });

  test("short passwords and wrong passwords are rejected", async () => {
    const h = memoryHarness();
    const short = await h.routes.handle(post("/auth/api/sign-up/email",
      { email: "short@example.test", password: "too-short", name: "S" }));
    expect(short.status).toBe(400);
    await signUp(h, "pw@example.test");
    const wrong = await h.routes.handle(post("/auth/api/sign-in/email",
      { email: "pw@example.test", password: "wrong password value" }));
    expect(wrong.status).toBe(401);
    const right = await h.routes.handle(post("/auth/api/sign-in/email",
      { email: "pw@example.test", password: "correct horse battery" }));
    expect(right.status).toBe(200);
  });

  test("expired sign-in links render a restart page", async () => {
    const h = memoryHarness();
    const page = await h.routes.handle(new Request("http://127.0.0.1:8787/auth/authorize?flow=missing"));
    expect(page.status).toBe(410);
  });
});

const databaseUrl = process.env.CLOUD_CHROME_AUTH_TEST_DATABASE_URL;
// On CI a missing database must fail the run: a silently skipped suite would leave the code production runs untested.
test("CI provides a test database, so the Postgres suites run instead of being skipped", () => {
  if (process.env.CI !== undefined) {
    expect(databaseUrl).toBeDefined();
  }
});

describe.skipIf(databaseUrl === undefined && process.env.CI === undefined)("product sign-in on Postgres", () => {
  let client: ReturnType<typeof createAuthDatabaseClient>;

  beforeAll(async () => {
    client = createAuthDatabaseClient(databaseUrl!);
    await migrate(client.db, { migrationsFolder: new URL("../drizzle", import.meta.url).pathname });
  });

  afterAll(async () => {
    await client?.close();
  });

  test("accounts and product sessions persist across provider instances", async () => {
    const database = drizzleAdapter(client.db, { provider: "pg", schema: authSchema });
    const first = harness(database, new DrizzleProductSessionStore(client.db), undefined, new DrizzleLoginFlowStore(client.db));
    const email = "pg-" + crypto.randomUUID() + "@example.test";
    const session = await fullSignIn(first, email);
    const restarted = harness(database, new DrizzleProductSessionStore(client.db), undefined, new DrizzleLoginFlowStore(client.db));
    expect((await restarted.provider.getSession(session.sessionId))?.subjectId).toBe(session.subjectId);
    await restarted.provider.revokeSession(session.sessionId);
    expect(await first.provider.getSession(session.sessionId)).toBeUndefined();
    const signIn = await restarted.routes.handle(post("/auth/api/sign-in/email",
      { email, password: "correct horse battery" }));
    expect(signIn.status).toBe(200);
  }, 30_000);

  test("a sign-in started on one instance completes on another", async () => {
    const database = drizzleAdapter(client.db, { provider: "pg", schema: authSchema });
    const a = harness(database, new DrizzleProductSessionStore(client.db), undefined, new DrizzleLoginFlowStore(client.db));
    const b = harness(database, new DrizzleProductSessionStore(client.db), undefined, new DrizzleLoginFlowStore(client.db));
    const cookie = await signUp(a, "pg-" + crypto.randomUUID() + "@example.test");
    const start = await a.provider.beginLogin({ redirectUri: DEFAULT_LOOPBACK_REDIRECT });
    const callback = await approve(b, start.flowId, cookie);
    await expect(a.provider.approve(start.flowId, "someone-else")).rejects.toThrow(IdentityProviderError);
    const input = {
      flowId: start.flowId, redirectUri: DEFAULT_LOOPBACK_REDIRECT, state: start.state,
      code: callback.searchParams.get("code")!
    };
    const [first, second] = await Promise.allSettled([a.provider.completeLogin(input), b.provider.completeLogin(input)]);
    expect([first.status, second.status].sort()).toEqual(["fulfilled", "rejected"]);
  }, 30_000);
});
