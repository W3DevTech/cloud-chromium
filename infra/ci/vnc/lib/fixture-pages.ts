/** Deterministic loopback pages for the tour. No external network access, no secrets, no timing games. */
export interface TourPages {
  origin: string;
  url(slug: string): string;
  title(slug: string): string;
  stop(): void;
}

export const PAGE_SLUGS = ["a", "b", "c"] as const;

export function pageTitle(slug: string): string {
  return `Tour page ${slug.toUpperCase()}`;
}

export function serveTourPages(): TourPages {
  const server = Bun.serve({
    hostname: "127.0.0.1",
    port: 0,
    fetch(request) {
      const match = /^\/page\/([abc])$/.exec(new URL(request.url).pathname);
      if (!match) return new Response("not found", { status: 404 });
      const slug = match[1]!;
      const html = `<!doctype html><meta charset="utf-8"><title>${pageTitle(slug)}</title>
<body style="font:20px sans-serif;margin:3em"><h1>${pageTitle(slug)}</h1>
<p>Fixture page served by the usability tour.</p><input id="field" aria-label="Tour field" style="font-size:20px;width:20em"></body>`;
      return new Response(html, { headers: { "content-type": "text/html; charset=utf-8", "cache-control": "no-store" } });
    },
  });
  const origin = `http://127.0.0.1:${server.port}`;
  return {
    origin,
    url: (slug) => `${origin}/page/${slug}`,
    title: pageTitle,
    stop: () => void server.stop(true),
  };
}
