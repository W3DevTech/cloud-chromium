import { ANALYTICS_PATH, launcherFromEnvironment, type LauncherService } from "@cloud-chrome/launcher";

let service: LauncherService | undefined;
let failure: string | undefined;

/**
 * Database connections per function instance. One instance serves many requests at
 * once, and a sync request holds its connection for a whole transaction, so with a
 * single connection every other request (a sandbox start too) waits behind sync.
 */
const DATABASE_CONNECTIONS = 5;

/**
 * Build the launcher once per function instance from the Vercel environment. The
 * functions run next to the database (`regions` in `vercel.json`).
 */
function launcher(): LauncherService | undefined {
  if (service === undefined && failure === undefined) {
    try {
      service = launcherFromEnvironment(process.env, { maxConnections: DATABASE_CONNECTIONS });
    } catch (error) {
      failure = error instanceof Error ? error.message : String(error);
      console.error(JSON.stringify({ service: "cloudchromium-launcher", configuration: failure }));
    }
  }
  return service;
}

export async function handleLauncherRequest(request: Request): Promise<Response> {
  return await serveLauncherRequest(launcher(), request);
}

/** `handleLauncherRequest` with the launcher given, so tests can run the real wrapper against a stand-in. */
export async function serveLauncherRequest(
  current: Pick<LauncherService, "handle"> | undefined, request: Request
): Promise<Response> {
  if (current === undefined) {
    return Response.json({ errorCode: "LAUNCHER_UNAVAILABLE", message: "The launcher is not configured yet" },
      { status: 503, headers: { "cache-control": "no-store" } });
  }
  return await current.handle(await withoutTrailingSlash(request)) ?? new Response("Not found", { status: 404 });
}

/** The statistics route with any number of final slashes (`/api/analytics/events`, `/events/`, `/events//`). */
function isAnalyticsPath(pathname: string): boolean {
  return pathname.replace(/\/+$/, "") === ANALYTICS_PATH.replace(/\/+$/, "");
}

/**
 * The site uses `trailingSlash: "always"`, so Vercel answers `/api/x` with a
 * 308 to `/api/x/` (method and body kept). The launcher routes are exact
 * paths without the slash.
 *
 * Rewriting a request means reading its whole body (`arrayBuffer()`, no size
 * limit), so the usage statistics route is never rewritten: its canonical path
 * ends in a slash, the launcher accepts it as it is, and the route checks its
 * marking headers and its size cap on the untouched, unread request.
 */
export async function withoutTrailingSlash(request: Request): Promise<Request> {
  const url = new URL(request.url);
  if (url.pathname.length <= 1 || !url.pathname.endsWith("/") || isAnalyticsPath(url.pathname)) {
    return request;
  }
  url.pathname = url.pathname.replace(/\/+$/, "");
  const hasBody = request.method !== "GET" && request.method !== "HEAD";
  return new Request(url, {
    method: request.method,
    headers: request.headers,
    ...(hasBody ? { body: await request.arrayBuffer() } : {})
  });
}
