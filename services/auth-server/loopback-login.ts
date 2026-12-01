import type { LoginStart, ProductSession } from "../../packages/identity/src";

export async function startLoopbackLogin(controlUrl: URL, redirect: URL) {
  const localControl = controlUrl.protocol === "http:" && controlUrl.hostname === "127.0.0.1" && controlUrl.port;
  if ((!localControl && controlUrl.protocol !== "https:") || controlUrl.username || controlUrl.password ||
    controlUrl.search || controlUrl.hash) {
    throw new Error("The control URL requires HTTPS or an explicit IPv4 loopback HTTP port");
  }
  if (redirect.protocol !== "http:" || redirect.hostname !== "127.0.0.1" || !redirect.port ||
    redirect.username || redirect.password || redirect.search || redirect.hash) {
    throw new Error("The callback requires an explicit IPv4 loopback HTTP port");
  }
  const loginStart = await post(controlUrl, "/product/login/start", { redirectUri: redirect.href }) as LoginStart;
  const authorizationUrl = new URL(loginStart.authorizationUrl);
  if (authorizationUrl.protocol !== "https:" || authorizationUrl.username || authorizationUrl.password ||
    !loginStart.state || !loginStart.flowId || typeof loginStart.expiresAtMs !== "number") {
    throw new Error("Invalid product login response");
  }

  const { promise: session, resolve, reject } = Promise.withResolvers<ProductSession>();
  let consumed = false;
  let timeout: ReturnType<typeof setTimeout> | undefined;
  const receiver = Bun.serve({
    hostname: redirect.hostname,
    port: Number(redirect.port),
    async fetch(request) {
      const url = new URL(request.url);
      if (request.method !== "GET" || url.origin !== redirect.origin || url.pathname !== redirect.pathname) {
        return text("Not found.", 404);
      }
      const state = url.searchParams.getAll("state");
      if (state.length !== 1 || state[0] !== loginStart.state || consumed) {
        return text("This callback does not match the active login.", 400);
      }
      const codes = url.searchParams.getAll("code");
      const issuers = url.searchParams.getAll("iss");
      if (codes.length !== 1 || !codes[0] || issuers.length > 1) {
        return text("Sign-in was declined. Return to the login window to try again.", 400);
      }
      consumed = true;
      try {
        const result = await post(controlUrl, "/product/login/complete", {
          redirectUri: redirect.href, flowId: loginStart.flowId, state: state[0], code: codes[0],
          ...(issuers[0] === undefined ? {} : { authorizationResponseIssuer: issuers[0] })
        }) as ProductSession;
        if (result.credentialType !== "product-session" || !result.sessionId || !result.subjectId ||
          result.expiresAtMs <= Date.now()) {
          throw new Error("Invalid product session response");
        }
        resolve(result);
        return text("Signed in to Cloud Chromium. You can close this page.");
      } catch (error) {
        reject(error);
        return text("Sign-in could not be completed. Return to the login window.", 400);
      }
    }
  });
  timeout = setTimeout(() => reject(new Error("Product login timed out")),
    Math.min(300_000, Math.max(0, loginStart.expiresAtMs - Date.now())));
  const result = session.finally(async () => {
    clearTimeout(timeout);
    await receiver.stop();
  });
  return { authorizationUrl, session: result };
}

async function post(controlUrl: URL, path: string, body: unknown): Promise<unknown> {
  const response = await fetch(new URL(path, controlUrl), {
    method: "POST", redirect: "error", signal: AbortSignal.timeout(10_000),
    headers: { "content-type": "application/json" }, body: JSON.stringify(body)
  });
  if (response.status !== 201) {
    await response.body?.cancel();
    throw new Error("The control plane declined product login");
  }
  return response.json();
}

function text(body: string, status = 200): Response {
  return new Response(body, {
    status,
    headers: {
      "content-type": "text/plain; charset=utf-8",
      "cache-control": "no-store",
      "referrer-policy": "no-referrer",
      "x-content-type-options": "nosniff"
    }
  });
}
