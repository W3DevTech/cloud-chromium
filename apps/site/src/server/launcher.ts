import { launcherFromEnvironment, type LauncherService } from "@cloud-chrome/launcher";

let service: LauncherService | undefined;
let failure: string | undefined;

/** Build the launcher once per function instance from the Vercel environment. */
function launcher(): LauncherService | undefined {
  if (service === undefined && failure === undefined) {
    try {
      service = launcherFromEnvironment(process.env, { maxConnections: 1 });
    } catch (error) {
      failure = error instanceof Error ? error.message : String(error);
      console.error(JSON.stringify({ service: "cloudchromium-launcher", configuration: failure }));
    }
  }
  return service;
}

export async function handleLauncherRequest(request: Request): Promise<Response> {
  const current = launcher();
  if (current === undefined) {
    return Response.json({ errorCode: "LAUNCHER_UNAVAILABLE", message: "The launcher is not configured yet" },
      { status: 503, headers: { "cache-control": "no-store" } });
  }
  return await current.handle(await withoutTrailingSlash(request)) ?? new Response("Not found", { status: 404 });
}

/**
 * The site uses `trailingSlash: "always"`, so Vercel answers `/api/x` with a
 * 308 to `/api/x/` (method and body kept). The launcher routes are exact
 * paths without the slash.
 */
async function withoutTrailingSlash(request: Request): Promise<Request> {
  const url = new URL(request.url);
  if (url.pathname.length <= 1 || !url.pathname.endsWith("/")) {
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
