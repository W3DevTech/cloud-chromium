import type { LoginStart } from "../../packages/identity/src";

export interface FixtureLogin {
  email: string;
  password: string;
}

export const redirectUri = new URL("http://127.0.0.1:49152/callback");

/** Complete Dex's local password form without logging responses or credentials. */
export async function authorizeDex(start: Pick<LoginStart, "authorizationUrl">, credentials: FixtureLogin, issuer: URL): Promise<URL> {
  const cookies = new Map<string, string>();
  let url = new URL(start.authorizationUrl);
  let method = "GET";
  let body: URLSearchParams | undefined;
  let entered = false;
  for (let i = 0; i < 8; i++) {
    if (url.origin === redirectUri.origin && url.pathname === redirectUri.pathname) {
      return url;
    }
    if (url.origin !== issuer.origin || !url.pathname.startsWith(issuer.pathname + "/")) {
      throw new Error("Dex login redirected outside the local issuer");
    }
    const response = await fetch(url, {
      method, body, redirect: "manual",
      signal: AbortSignal.timeout(10_000),
      headers: { cookie: [...cookies].map(([name, value]) => name + "=" + value).join("; ") }
    });
    for (const cookie of response.headers.getSetCookie()) {
      const pair = cookie.split(";", 1)[0]!;
      const equals = pair.indexOf("=");
      cookies.set(pair.slice(0, equals), pair.slice(equals + 1));
    }
    const location = response.headers.get("location");
    if (response.status >= 300 && response.status <= 399 && location !== null) {
      await response.body?.cancel();
      url = new URL(location, url);
      method = "GET";
      body = undefined;
      continue;
    }
    const page = await response.text();
    const action = /<form\b[^>]*\baction="([^"]+)"[^>]*>/i.exec(page)?.[1];
    if (!response.ok || action === undefined || entered) {
      throw new Error("Dex did not present the configured local login form");
    }
    entered = true;
    url = new URL(action.replaceAll("&amp;", "&"), url);
    method = "POST";
    body = new URLSearchParams({ login: credentials.email, password: credentials.password });
  }
  throw new Error("Dex did not return the native loopback callback");
}

export function dexCallback(start: LoginStart, url: URL) {
  const code = url.searchParams.get("code");
  const state = url.searchParams.get("state");
  if (!code || !state) {
    throw new Error("Dex did not return a code and state");
  }
  return {
    flowId: start.flowId, redirectUri: redirectUri.href, code, state,
    ...(url.searchParams.has("iss") ? { authorizationResponseIssuer: url.searchParams.get("iss")! } : {})
  };
}

