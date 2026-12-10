# QA-06 follow-up: live production checks and a branded 404 page

- Date: 2026-12-10
- Base revision: `43bc3a6` (`origin/main`), branch `site/404-and-live-checks`
- Platform: Linux x86_64, Bun, Astro 7 (from `bun install`), `curl`

## Live production checks (before this change)

`curl -s -o /dev/null -w '%{http_code} %{content_type}'` against `https://cloudchromium.w3dev.app`:

| Path | Expected | Actual |
| --- | --- | --- |
| `/`, `/features/`, `/get-started/`, `/faq/` | 200 text/html | 200 text/html |
| `/og.png`, `/favicon.png`, `/apple-touch-icon.png` | 200 image/png | 200 image/png |
| `/robots.txt` | 200 text/plain | 200 text/plain |
| `/sitemap-index.xml`, `/sitemap-0.xml` | 200 application/xml | 200 application/xml |
| `http://cloudchromium.w3dev.app/` | redirect to HTTPS | 308 to `https://cloudchromium.w3dev.app/` |
| `/nope/` | branded 404 | 404 **text/plain** (Vercel default; fixed below) |
| `/features` (no slash) | redirect or canonical | 200; canonical points at `/features/` (left as is) |

Headers on `/`: `server: Vercel`, `strict-transport-security: max-age=63072000`, served
from `fra1`. The home page carries the production canonical URL, absolute `og:image`, and
four links to `https://github.com/W3DevTech/cloud-chromium/releases/latest`, which
redirected (302) to `v2026-12-09`. `gh run list --workflow site-deploy.yml`: the latest
production deploy (Node 24, run 48527869161) succeeded; the earlier run failed before the
Node pin.

## Change

- `apps/site/src/pages/404.astro`: branded "page not found" page with links to the four
  pages. Astro emits it as `dist/404.html`, which Vercel serves for unknown paths.
- `apps/site/src/layouts/Base.astro`: optional `noindex` prop; when set, the page gets
  `<meta name="robots" content="noindex">` instead of a canonical link.
- `site-preview.yml` is kept: work on this item is delivered as a pull request, so the
  preview deploy runs.

## Commands

| Command | Expected | Actual | Exit |
| --- | --- | --- | --- |
| `bun install` | workspaces resolve | 283 packages installed | 0 |
| `cd apps/site && bun run build` | 5 pages incl. `404.html` | 5 pages; `dist/404.html` present | 0 |
| `cd apps/site && bun run typecheck` | 0 errors | 0 errors, 0 warnings, 1 known hint | 0 |
| `grep -c 404 dist/sitemap-0.xml` | 404 page not in sitemap | 0 | 1 (no match) |
| `grep robots dist/404.html` | noindex, no canonical | `noindex`; no canonical | 0 |

Not verified yet: the 404 page on the live domain. Check `/nope/` on the preview deploy
and again after merge.
