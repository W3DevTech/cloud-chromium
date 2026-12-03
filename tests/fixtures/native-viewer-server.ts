import { nativeViewerFixtureHtml, nativeViewerGlyphFixtureHtml } from "./native-viewer-page";

/** Loopback page, file endpoints and controlled subresource for the native viewer journey. */
export function serveNativeViewerFixture(port: number) {
  let uploaded: ArrayBuffer | undefined;
  let uploadCount = 0;
  const glyphReferences = new Map<string, Uint8Array>();
  const clipboardEvents = { ready: false, copy: 0, paste: 0, selection: "" };
  const stalePathRequests = new Map<string, number>();
  const heldTransfers = new Map<string, () => void>();
  const heldNativeNavigations = new Map<string, () => void>();
  let releaseResource: (() => void) | undefined;
  const html = (body: string) => new Response(body, {
    headers: { "content-type": "text/html; charset=utf-8", "cache-control": "no-store" },
  });
  return Bun.serve({
    hostname: "127.0.0.1", port, idleTimeout: 60, maxRequestBodySize: 256 * 1024,
    async fetch(request) {
      if (request.headers.has("authorization")) return new Response(null, { status: 400 });
      const requestUrl = new URL(request.url);
      const { pathname } = requestUrl;
      if (pathname === "/glyph-reference") {
        const runId = requestUrl.searchParams.get("runId") ?? "";
        if (!/^[0-9a-f-]{36}$/.test(runId)) return new Response(null, { status: 400 });
        if (request.method === "POST") {
          const pixels = new Uint8Array(await request.arrayBuffer());
          if (pixels.length !== 320 * 40) return new Response(null, { status: 400 });
          if (!glyphReferences.has(runId) && glyphReferences.size >= 16) {
            const oldestRunId = glyphReferences.keys().next().value;
            if (oldestRunId) glyphReferences.delete(oldestRunId);
          }
          glyphReferences.set(runId, pixels);
          return new Response(null, { status: 204 });
        }
        if (request.method === "GET") {
          const pixels = glyphReferences.get(runId);
          if (!pixels) return new Response(null, { status: 404 });
          return new Response(pixels.slice(), { headers: {
            "cache-control": "no-store",
            "content-type": "application/octet-stream",
            "x-glyph-reference-run-id": runId,
            "x-glyph-reference-width": "320",
            "x-glyph-reference-height": "40",
          } });
        }
        return new Response(null, { status: 405 });
      }
      if (pathname === "/stale-queued-b" || pathname === "/stale-after-takeover-b" ||
          pathname === "/stale-after-browser-restart-b") {
        stalePathRequests.set(pathname, (stalePathRequests.get(pathname) ?? 0) + 1);
      }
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
        const account = /(?:^|; )fixture_account=([abcd])(?:;|$)/.exec(request.headers.get("cookie") ?? "")?.[1];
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
        return html("<!doctype html><meta charset=\"utf-8\"><title>Fixture account " +
          (account ?? "none") + "</title><button type=\"button\">Activate local source page</button><label>Draft<input name=\"draft\"></label>");
      }
      if (pathname === "/received" && request.method === "POST") {
        uploaded = await request.arrayBuffer();
        uploadCount++;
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
      const nativeNavigation = /^\/s2-concurrent\/([0-9a-f-]{36})\/(page|status|release)$/.exec(pathname);
      if (nativeNavigation) {
        const [, id, action] = nativeNavigation;
        if (action === "status" && request.method === "GET") {
          return Response.json({ waiting: heldNativeNavigations.has(id) }, {
            headers: { "cache-control": "no-store" },
          });
        }
        if (action === "release" && request.method === "POST") {
          heldNativeNavigations.get(id)?.();
          return new Response(null, { status: 204 });
        }
        if (action !== "page" || request.method !== "GET") return new Response(null, { status: 405 });
        if (heldNativeNavigations.has(id)) return new Response(null, { status: 409 });
        const release = Promise.withResolvers<void>();
        heldNativeNavigations.set(id, release.resolve);
        const timer = setTimeout(release.resolve, 30_000);
        try {
          await release.promise;
          return html("<!doctype html><meta charset=\"utf-8\"><title>Concurrent B navigation</title>");
        } finally {
          clearTimeout(timer);
          heldNativeNavigations.delete(id);
        }
      }
      if (request.method !== "GET") return new Response(null, { status: 405 });
      if (/^\/account\/[abcd]$/.test(pathname) || pathname === "/account") {
        const selected = pathname === "/account" ? undefined : pathname.at(-1);
        const stored = /(?:^|; )fixture_account=([abcd])(?:;|$)/.exec(request.headers.get("cookie") ?? "");
        const account = selected ?? stored?.[1] ?? "none";
        const response = html("<!doctype html><title>Fixture account " + account + "</title>");
        if (selected) response.headers.set("set-cookie", "fixture_account=" + selected + "; Path=/; Max-Age=600; HttpOnly; SameSite=Lax");
        return response;
      }
      switch (pathname) {
        case "/observations": return Response.json({
          stalePathRequests: Object.fromEntries(stalePathRequests),
        }, { headers: { "cache-control": "no-store" } });
        case "/clipboard-events": return Response.json(clipboardEvents, {
          headers: { "cache-control": "no-store" },
        });
        case "/": return html(nativeViewerFixtureHtml);
        case "/glyph-test": {
          const runId = requestUrl.searchParams.get("glyphRun") ?? "";
          if (!/^[0-9a-f-]{36}$/.test(runId)) return new Response(null, { status: 400 });
          return html(nativeViewerGlyphFixtureHtml.replace("__GLYPH_RUN_ID__", runId));
        }
        case "/local-space": return html(`<!doctype html><meta charset="utf-8"><title>Local profile input fixture</title>
          <style>html,body{margin:0;width:100%;height:100%;overflow:hidden}#human-input{
            position:fixed;inset:0;box-sizing:border-box;width:100vw;height:100vh;padding:48px;
            border:0;font:32px monospace;opacity:.82;background:#d9ebff}</style>
          <input id="human-input" aria-label="Native profile human input" autocomplete="off">
          <script>const input=document.querySelector('#human-input');
            input.onfocus=event=>document.title='Local field focused [trusted '+event.isTrusted+']';
            input.oninput=event=>document.title='Typed '+input.value+' [trusted '+event.isTrusted+']';
          </script>`);
        case "/second": return html("<!doctype html><meta charset=\"utf-8\"><title>Second document</title><main><h1>Native B page marker</h1></main>");
        case "/after-browser-restart": return html("<!doctype html><meta charset=\"utf-8\"><title>After browser restart</title><main><h1>Native B page marker</h1></main>");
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
          return new Response(uploaded ?? null, {
            status: uploaded ? 200 : 404,
            headers: { "cache-control": "no-store", "x-fixture-upload-count": String(uploadCount) },
          });
        case "/download":
          return new Response(new Uint8Array([0, 33, 255, 64, 128]), { headers: {
            "content-type": "application/octet-stream", "content-disposition": 'attachment; filename="fixture.bin"',
          } });
        default: return new Response(null, { status: 404 });
      }
    },
  });
}
