import { describe, expect, test } from "bun:test";
import { memoryAdapter } from "better-auth/adapters/memory";
import {
  BetterAuthLoginProvider,
  createProductAuthRoutes,
  createProductBetterAuth,
  DEFAULT_LOOPBACK_REDIRECT,
  googleClientFromEnvironment,
  MemoryProductSessionStore
} from "../src";

const ORIGIN = "https://cloud.example.test";
const SECRET = "test-secret-that-is-at-least-32-characters-long";
const GOOGLE = { clientId: "client-id.apps.example.test", clientSecret: "client-secret-value" };

function build(options: { google?: typeof GOOGLE; allowlist?: string[]; routesGoogle?: boolean }) {
  const allowlist = options.allowlist ?? ["@example.test"];
  const auth = createProductBetterAuth({
    publicOrigin: ORIGIN, secret: SECRET, signUpAllowlist: allowlist,
    database: memoryAdapter({ user: [], session: [], account: [], verification: [] }),
    ...(options.google === undefined ? {} : { google: options.google })
  });
  const provider = new BetterAuthLoginProvider({ publicOrigin: ORIGIN, sessions: new MemoryProductSessionStore() });
  const routes = createProductAuthRoutes({
    auth, provider, publicOrigin: ORIGIN, signUpOpen: allowlist.length > 0,
    ...(options.routesGoogle === undefined ? {} : { googleEnabled: options.routesGoogle })
  });
  return { auth, provider, routes };
}

async function signInPage(h: ReturnType<typeof build>): Promise<string> {
  const start = await h.provider.beginLogin({ redirectUri: DEFAULT_LOOPBACK_REDIRECT });
  const response = await h.routes.handle(new Request(ORIGIN + "/auth/authorize?flow=" + start.flowId));
  expect(response.status).toBe(200);
  return response.text();
}

function socialSignIn(h: ReturnType<typeof build>, ip: string): Promise<Response> {
  return h.routes.handle(new Request(ORIGIN + "/auth/api/sign-in/social", {
    method: "POST",
    headers: { "content-type": "application/json", origin: ORIGIN, "x-forwarded-for": ip },
    body: JSON.stringify({ provider: "google", callbackURL: "/auth/authorize?flow=x" })
  }));
}

describe("optional Google sign-in", () => {
  test("the environment enables Google only when both values are set", () => {
    expect(googleClientFromEnvironment({})).toBeUndefined();
    expect(googleClientFromEnvironment({ GOOGLE_CLIENT_ID: "id" })).toBeUndefined();
    expect(googleClientFromEnvironment({ GOOGLE_CLIENT_SECRET: "secret" })).toBeUndefined();
    expect(googleClientFromEnvironment({ GOOGLE_CLIENT_ID: "id", GOOGLE_CLIENT_SECRET: "  " })).toBeUndefined();
    expect(googleClientFromEnvironment({ GOOGLE_CLIENT_ID: " id ", GOOGLE_CLIENT_SECRET: "secret" }))
      .toEqual({ clientId: "id", clientSecret: "secret" });
  });

  test("without Google: no button and no Google endpoint", async () => {
    const h = build({});
    const page = await signInPage(h);
    expect(page).not.toContain("Continue with Google");
    expect(page).not.toContain('id="google"');
    expect(page).toContain("Sign in to CloudChromium");
    const response = await socialSignIn(h, "198.51.100.1");
    expect(response.ok).toBe(false);
    expect((await response.text()).toLowerCase()).not.toContain("accounts.google.com");
  });

  test("with Google: the page offers it and the endpoint redirects to Google", async () => {
    const h = build({ google: GOOGLE, routesGoogle: true });
    const page = await signInPage(h);
    expect(page).toContain("Continue with Google");
    expect(page).toContain('id="google"');
    expect(page).toContain("Sign in to CloudChromium");
    const response = await socialSignIn(h, "198.51.100.2");
    expect(response.status).toBe(200);
    const body = await response.json() as { url?: string };
    const url = new URL(body.url!);
    expect(url.origin).toBe("https://accounts.google.com");
    expect(url.searchParams.get("client_id")).toBe(GOOGLE.clientId);
    expect(url.searchParams.get("redirect_uri")).toBe(ORIGIN + "/auth/api/callback/google");
  });

  test("the page hides the button when the routes are not told Google is on", async () => {
    const h = build({ google: GOOGLE });
    expect(await signInPage(h)).not.toContain("Continue with Google");
  });

  test("the sign-up allowlist applies to accounts made through Google", async () => {
    const h = build({ google: GOOGLE, routesGoogle: true, allowlist: ["@example.test"] });
    const context = await h.auth.$context;
    const account = (accountId: string) => ({
      accountId, providerId: "google", accessToken: "token"
    });
    await expect(context.internalAdapter.createOAuthUser(
      { email: "outsider@elsewhere.test", name: "Out", emailVerified: true }, account("g-1")
    )).rejects.toThrow();
    expect(await context.internalAdapter.findUserByEmail("outsider@elsewhere.test")).toBeNull();
    const created = await context.internalAdapter.createOAuthUser(
      { email: "insider@example.test", name: "In", emailVerified: true }, account("g-2")
    );
    expect(created.user.email).toBe("insider@example.test");
  });
});
