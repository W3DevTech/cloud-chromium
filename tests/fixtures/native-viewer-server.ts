import { nativeViewerFixtureHtml } from "./native-viewer-page";

/** Loopback page, file endpoints and controlled subresource for the native viewer journey. */
export function serveNativeViewerFixture(port: number) {
  let uploaded: ArrayBuffer | undefined;
  const clipboardEvents = { ready: false, copy: 0, paste: 0, selection: "" };
  const heldTransfers = new Map<string, () => void>();
  let releaseResource: (() => void) | undefined;
  const html = (body: string) => new Response(body, {
    headers: { "content-type": "text/html; charset=utf-8", "cache-control": "no-store" },
  });
  return Bun.serve({
    hostname: "127.0.0.1", port, idleTimeout: 60, maxRequestBodySize: 256 * 1024,
    async fetch(request) {
      if (request.headers.has("authorization")) return new Response(null, { status: 400 });
      const { pathname } = new URL(request.url);
      const move = /^\/move-cancel\/([0-9a-f-]{36})\/(page|status|release)$/.exec(pathname);
      if (move) {
        const [, id, action] = move;
        if (action === "status" && request.method === "GET") {
          return Response.json({ waiting: heldTransfers.has(id) }, { headers: { "cache-control": "no-store" } });
        }
        if (action === "release" && request.method === "POST") {
          heldTransfers.get(id)?.();
          return new Response(null, { status: 204 });
        }
        if (action !== "page" || request.method !== "GET") return new Response(null, { status: 405 });
        const account = /(?:^|; )fixture_account=([cd])(?:;|$)/.exec(request.headers.get("cookie") ?? "")?.[1];
        if (account === "d") {
          if (heldTransfers.has(id)) return new Response(null, { status: 409 });
          const release = Promise.withResolvers<void>();
          heldTransfers.set(id, release.resolve);
          const timer = setTimeout(release.resolve, 30_000);
          try { await release.promise; } finally {
            clearTimeout(timer);
            heldTransfers.delete(id);
          }
        }
        return html("<!doctype html><title>Fixture account " + (account ?? "none") + "</title>");
      }
      if (pathname === "/received" && request.method === "POST") {
        uploaded = await request.arrayBuffer();
        return new Response(null, { status: 204 });
      }
      if (pathname === "/clipboard-events" && request.method === "POST") {
        const event = await request.text();
        if (event === "ready") clipboardEvents.ready = true;
        else if (event === "copy" || event === "paste") clipboardEvents[event]++;
        else if (event.startsWith("selection:")) {
          clipboardEvents.selection = decodeURIComponent(event.slice("selection:".length));
        }
        return new Response(null, { status: 204 });
      }
      if (pathname === "/release-resource" && request.method === "POST") {
        if (!releaseResource) return new Response(null, { status: 409 });
        releaseResource();
        return new Response(null, { status: 204 });
      }
      if (request.method !== "GET") return new Response(null, { status: 405 });
      if (pathname === "/account/c" || pathname === "/account/d" || pathname === "/account") {
        const selected = pathname === "/account" ? undefined : pathname.at(-1);
        const stored = /(?:^|; )fixture_account=([cd])(?:;|$)/.exec(request.headers.get("cookie") ?? "");
        const account = selected ?? stored?.[1] ?? "none";
        const response = html("<!doctype html><title>Fixture account " + account + "</title>");
        if (selected) response.headers.set("set-cookie", "fixture_account=" + selected + "; Path=/; Max-Age=600; HttpOnly; SameSite=Lax");
        return response;
      }
      switch (pathname) {
        case "/clipboard-events": return Response.json(clipboardEvents, {
          headers: { "cache-control": "no-store" },
        });
        case "/": return html(nativeViewerFixtureHtml);
        case "/second": return html("<!doctype html><title>Second document</title>");
        case "/loading": return html('<!doctype html><title>Loading fixture</title><link rel="stylesheet" href="/held.css">');
        case "/held.css": {
          if (releaseResource) return new Response(null, { status: 409 });
          const release = Promise.withResolvers<void>();
          releaseResource = release.resolve;
          const timer = setTimeout(release.resolve, 45_000);
          try {
            await release.promise;
            return new Response("body { color: navy }", { headers: { "content-type": "text/css" } });
          } finally {
            clearTimeout(timer);
            releaseResource = undefined;
          }
        }
        case "/received":
          return uploaded ? new Response(uploaded, { headers: { "cache-control": "no-store" } })
            : new Response(null, { status: 404 });
        case "/download":
          return new Response(new Uint8Array([0, 33, 255, 64, 128]), { headers: {
            "content-type": "application/octet-stream", "content-disposition": 'attachment; filename="fixture.bin"',
          } });
        default: return new Response(null, { status: 404 });
      }
    },
  });
}
