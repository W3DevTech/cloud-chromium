import { IdentityProviderError } from "@cloud-chrome/identity";
import type { BetterAuthLoginProvider, ProductAuthRoutes } from "@cloud-chrome/auth";
import { BoatApiError } from "./boat";
import { Launcher, LauncherError } from "./launcher";
import { constantTimeEqual } from "./secret";

export interface LauncherHandlerOptions {
  provider: BetterAuthLoginProvider;
  authRoutes: ProductAuthRoutes;
  launcher: Launcher;
  /** Bearer the scheduler sends to `/api/cron/reap` (Vercel sends `CRON_SECRET`). */
  cronSecret: string;
}

export type LauncherHandler = (request: Request) => Promise<Response | undefined>;

const MAX_BODY_BYTES = 16 * 1024;
const INTROSPECT_CACHE_HINT_SECONDS = 30;

/**
 * Request handling for the launcher at cloudchromium.w3dev.app. Returns
 * undefined for paths it does not own, so the host can serve its own pages.
 *
 * - `/auth/*`                         sign-in and sign-up (Better Auth)
 * - `POST /api/product/login/start`   start a loopback sign-in
 * - `POST /api/product/login/complete` exchange the code for a product session
 * - `POST /api/product/logout`        revoke the product session
 * - `GET  /api/sandbox`               the account's sandbox state
 * - `POST /api/sandbox`               start the account's sandbox; poll until `running`
 * - `POST /api/sessions/introspect`   a worker checks a product session
 * - `POST /api/sandboxes/heartbeat`   a worker reports idle time
 * - `GET|POST /api/cron/reap`         stop quiet or stuck sandboxes
 */
export function createLauncherHandler(options: LauncherHandlerOptions): LauncherHandler {
  const { provider, launcher } = options;
  if (options.cronSecret.length < 16) {
    throw new Error("cron_secret_too_short");
  }
  return async (request) => {
    const path = new URL(request.url).pathname;
    if (path === options.authRoutes.prefix || path.startsWith(options.authRoutes.prefix + "/")) {
      return options.authRoutes.handle(request);
    }
    if (!path.startsWith("/api/")) {
      return undefined;
    }
    try {
      if (path === "/api/product/login/start") {
        requireMethod(request, "POST");
        const body = await readJson(request);
        return json(await provider.beginLogin({ redirectUri: field(body, "redirectUri") }), 201);
      }
      if (path === "/api/product/login/complete") {
        requireMethod(request, "POST");
        const body = await readJson(request);
        return json(await provider.completeLogin({
          flowId: field(body, "flowId"),
          state: field(body, "state"),
          redirectUri: field(body, "redirectUri"),
          code: field(body, "code")
        }), 201);
      }
      if (path === "/api/product/logout") {
        requireMethod(request, "POST");
        await provider.revokeSession(bearer(request));
        return json({ status: "revoked" });
      }
      if (path === "/api/sandbox") {
        if (request.method !== "GET" && request.method !== "POST") {
          throw new LauncherError(405, "METHOD_NOT_ALLOWED", "Use GET or POST");
        }
        const session = await provider.getSession(bearer(request));
        const userId = session === undefined ? undefined : provider.userIdFor(session.subjectId);
        if (session === undefined || userId === undefined) {
          throw new LauncherError(401, "NOT_AUTHORIZED", "Sign in again");
        }
        const status = request.method === "GET"
          ? await launcher.describe(userId)
          : await launcher.ensure(userId, session.subjectId);
        const headers: Record<string, string> = "retryAfterSeconds" in status
          ? { "retry-after": String(status.retryAfterSeconds) } : {};
        return json(status, status.state === "busy" ? 503 : 200, headers);
      }
      if (path === "/api/sessions/introspect") {
        requireMethod(request, "POST");
        const body = await readJson(request);
        const record = await launcher.authenticateSandbox(field(body, "sandboxId"), bearer(request));
        const session = await provider.getSession(field(body, "token"));
        if (session === undefined || provider.userIdFor(session.subjectId) !== record.userId) {
          return json({ active: false });
        }
        return json({
          active: true,
          subjectId: session.subjectId,
          issuedAtMs: session.issuedAtMs,
          expiresAtMs: session.expiresAtMs,
          cacheSeconds: INTROSPECT_CACHE_HINT_SECONDS
        });
      }
      if (path === "/api/sandboxes/heartbeat") {
        requireMethod(request, "POST");
        const body = await readJson(request);
        const record = await launcher.authenticateSandbox(field(body, "sandboxId"), bearer(request));
        const idleForMs = typeof body.idleForMs === "number" ? body.idleForMs : NaN;
        return json(await launcher.heartbeat(record, idleForMs));
      }
      if (path === "/api/cron/reap") {
        if (request.method !== "GET" && request.method !== "POST") {
          throw new LauncherError(405, "METHOD_NOT_ALLOWED", "Use GET or POST");
        }
        if (!constantTimeEqual(bearer(request), options.cronSecret)) {
          throw new LauncherError(401, "NOT_AUTHORIZED", "Unknown scheduler");
        }
        return json({ stopped: await launcher.reap() });
      }
      return json({ errorCode: "NOT_FOUND" }, 404);
    } catch (error) {
      return errorResponse(error);
    }
  };
}

function errorResponse(error: unknown): Response {
  if (error instanceof LauncherError) {
    return json({ errorCode: error.code, message: error.message }, error.status);
  }
  if (error instanceof IdentityProviderError) {
    return json({ errorCode: error.code, message: error.message }, 400);
  }
  if (error instanceof BoatApiError) {
    console.error(JSON.stringify({ service: "cloudchromium-launcher", error: error.code, status: error.status }));
    return json({ errorCode: "SANDBOX_PROVIDER_UNAVAILABLE", message: "The cloud provider did not respond; retry shortly" }, 502);
  }
  console.error(JSON.stringify({
    service: "cloudchromium-launcher", error: error instanceof Error ? error.message : String(error)
  }));
  return json({ errorCode: "LAUNCHER_UNAVAILABLE", message: "Retry shortly" }, 503);
}

function requireMethod(request: Request, method: string): void {
  if (request.method !== method) {
    throw new LauncherError(405, "METHOD_NOT_ALLOWED", "Use " + method);
  }
}

function bearer(request: Request): string {
  const header = request.headers.get("authorization") ?? "";
  const match = /^Bearer ([A-Za-z0-9._~+/=-]{16,512})$/.exec(header);
  if (match === null) {
    throw new LauncherError(401, "NOT_AUTHORIZED", "Missing bearer credential");
  }
  return match[1]!;
}

async function readJson(request: Request): Promise<Record<string, unknown>> {
  const type = request.headers.get("content-type") ?? "";
  if (!type.toLowerCase().startsWith("application/json")) {
    throw new LauncherError(415, "INVALID_ARGUMENT", "Send application/json");
  }
  const text = await request.text();
  if (text.length > MAX_BODY_BYTES) {
    throw new LauncherError(413, "INVALID_ARGUMENT", "Body too large");
  }
  let value: unknown;
  try {
    value = JSON.parse(text);
  } catch {
    throw new LauncherError(400, "INVALID_ARGUMENT", "Body is not JSON");
  }
  if (typeof value !== "object" || value === null || Array.isArray(value)) {
    throw new LauncherError(400, "INVALID_ARGUMENT", "Body must be an object");
  }
  return value as Record<string, unknown>;
}

function field(body: Record<string, unknown>, name: string): string {
  const value = body[name];
  if (typeof value !== "string" || value.length === 0 || value.length > 2048) {
    throw new LauncherError(400, "INVALID_ARGUMENT", name + " is required");
  }
  return value;
}

function json(value: unknown, status = 200, headers: Record<string, string> = {}): Response {
  return new Response(JSON.stringify(value), {
    status,
    headers: { "content-type": "application/json", "cache-control": "no-store", ...headers }
  });
}
