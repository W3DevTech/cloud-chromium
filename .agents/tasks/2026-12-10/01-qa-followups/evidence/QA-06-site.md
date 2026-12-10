# QA-06 evidence: product site (Astro) deployed to Vercel

- Date: 2026-12-10
- Revision: `29aa0a8a10f52333737476e6283cdd5be9dbb255` (local `main`) plus the uncommitted
  changes listed below (working tree is intentionally dirty across the QA items)
- Platform: Linux x86_64 container, Bun 1.4.2, Astro 7.4.14 (installed by `bun install`)
- Site: `apps/site` (Astro 7, `output: "static"`, `site: https://cloudchromium.w3dev.app`,
  `trailingSlash: "always"`, `@astrojs/sitemap`)
- Deploy action: `W3Dev/vercel-deploy@e8541a6bbd5de7a4beee5e6ce08846e2364a6c50`
  - Pinned to HEAD of its default branch `main`, obtained with
    `gh api repos/W3Dev/vercel-deploy/commits/HEAD --jq .sha` on 2026-12-10 (commit dated
    2026-10-18; existence re-confirmed by fetching that exact SHA).
  - Inputs verified against its `action.yml`: `vercel_token`, `vercel_org_id`,
    `vercel_project_id`, `package_manager`, `working_directory`, `environment`,
    `alias_prefix`. Vercel team `team_bhbVYR6BqVYMXKwAp7F1k5ib`, project
    `prj_jyWnBtG7JLuC86Wjv0it8VyDBKJe`, token referenced only as
    `${{ secrets.VERCEL_TOKEN }}` (its value was never read or written).

## Files changed by this item

- `apps/site/**` (new): package.json, astro.config.mjs, tsconfig.json, .gitignore,
  `public/` (favicon.png, apple-touch-icon.png, og.png, robots.txt),
  `src/layouts/Base.astro`, `src/components/` (Badge, CapCard, CopyChip,
  DownloadCards, SiteHeader, SiteFooter), `src/data/capabilities.ts` (single source of
  claims + badges), `src/pages/` (index, features, get-started, faq), `src/styles/global.css`
- `package.json`: added `"apps/site"` to root workspaces
- `tsconfig.json`: added `"exclude": ["apps/site/**"]` so Astro types cannot conflict
  with the root typecheck; the site has its own `typecheck` (`astro sync && astro check`)
  and `build` scripts
- `.github/workflows/site-deploy.yml`: push to `main` touching `apps/site/**` or the
  workflow file, plus `workflow_dispatch`; production; `permissions: contents: read`
- `.github/workflows/site-preview.yml`: `pull_request` (opened/synchronize/reopened)
  touching `apps/site/**`, root `package.json`, or the workflow file; preview with
  `alias_prefix: cloudchromium`; `permissions: contents: read, pull-requests: write,
  issues: write` (the latter two only because the action posts the preview URL as a PR comment)
- This evidence file and the nine PNG screenshots in this directory

Not touched: `status.md` (site item must not edit it), `deps/chromium`,
`scripts/` (the icon was read from `scripts/chromium/cloudchromium-icon.png` and copied
into site assets; the file itself is untouched). `git status` shows other agents' changes
(`scripts/chromium/macos-source.patch`, `deps/chromium`, `.agents/references/`) that do
not belong to this item.

## Pages

- `/` — what CloudChromium is, download cards (macOS arm64 / Linux x86_64), verified
  capability cards, honest experimental/planned strip
- `/features/` — all 11 capability cards with works/experimental/planned badges, the
  Spaces-layout section, a "not here yet" limits list, and a claim → status.md mapping table
- `/get-started/` — five numbered steps; `chrome://settings/labs` and
  `chrome://cloud-chrome-status` appear as copyable `<code>` text (never links), relaunch
  and confirmation guidance, unsigned-build callout
- `/faq/` — experimental status, unsigned builds, local vs cloud, move limits, license

## Commands and results (all run 2026-12-10)

| # | Command | Expected | Actual | Exit |
| --- | --- | --- | --- | --- |
| 1 | `bun install` (repo root) | workspaces resolve incl. `apps/site` | 279 packages installed | 0 |
| 2 | `cd apps/site && bun run build` | static build, 4 pages, sitemap | 4 pages built; `sitemap-index.xml` created | 0 |
| 3 | `cd apps/site && bun run typecheck` | `astro sync && astro check` clean | Result (14 files): 0 errors, 0 warnings, 1 hint (`document.execCommand` deprecation in the clipboard copy fallback, intentional) | 0 |
| 4 | `bun run typecheck` (root, after excluding `apps/site`) | still passes | `tsc -p tsconfig.json`, no output | 0 |
| 5 | `bun test ./packages/contracts/test ./services/control-plane/test ./tests/integration` | outer tests unaffected by the new workspace | 219 tests across 63 files, 24 skip, 0 fail | 0 |
| 6 | `curl -s -o /dev/null -w '%{http_code} %{redirect_url}' https://github.com/W3DevTech/cloud-chromium/releases/latest` | 302 to latest tag | `302 https://github.com/W3DevTech/cloud-chromium/releases/tag/v2026-12-09` | 0 |
| 7 | `curl -sIL` each of the five v2026-12-09 assets | 200 | `BUILD-INFO.txt`, `cloud-chromium-v2026-12-09-linux-x86_64.tar.gz`, `cloud-chromium-v2026-12-09-macos-arm64.zip`, `SHA256SUMS-linux.txt`, `SHA256SUMS-macos.txt` all `200` (the two download buttons open `releases/latest`; asset filenames are versioned, so no stable per-asset URL exists — names are shown as text on the cards) | 0 |

### Local HTTP checks of the built site

`python3 -m http.server 8124 --directory apps/site/dist`, then:

| Path | Status | Content-Type |
| --- | --- | --- |
| `/` | 200 | text/html |
| `/features/` | 200 | text/html |
| `/get-started/` | 200 | text/html |
| `/faq/` | 200 | text/html |
| `/og.png` | 200 | image/png (1200x630) |
| `/favicon.png` | 200 | image/png (32x32, from `scripts/chromium/cloudchromium-icon.png`) |
| `/apple-touch-icon.png` | 200 | image/png (180x180) |
| `/robots.txt` | 200 | text/plain (`Sitemap: https://cloudchromium.w3dev.app/sitemap-index.xml`) |
| `/sitemap-index.xml` | 200 | application/xml |
| `/sitemap-0.xml` | 200 | application/xml (lists all four pages with trailing slashes at the production domain) |

Content assertions on the built HTML:

- 3 references to `https://github.com/W3DevTech/cloud-chromium/releases/latest` on `/`
  (two download buttons + footer link)
- Badge classes on `/features/`: 12 `badge-works`, 4 `badge-experimental`, 6
  `badge-planned` (11 capability cards + 11 mapping-table rows)
- `chrome://settings/labs` and `chrome://cloud-chrome-status` occur only as
  `<code>` text, never as `<a href="chrome://…">` (grep found zero chrome:// anchors)
- `<link rel="canonical" href="https://cloudchromium.w3dev.app/">`, absolute
  `og:image`/`twitter:image` pointing at `https://cloudchromium.w3dev.app/og.png`,
  favicon and apple-touch-icon present
- Fonts are self-hosted (Bricolage Grotesque Variable + IBM Plex Sans/Mono via
  @fontsource, bundled into `dist/_astro/*.woff2`); grep for
  `fonts.googleapis|fonts.gstatic|unpkg|cdn` over `dist/` finds nothing
- `dist/` total: 1.2 MB; largest page `index.html` 15.9 KB (uncompressed)

## Screenshots (this directory)

Rendered with a pinned Playwright Chromium headless shell 159.0.8154.6 installed under
the git-ignored `.qa-tmp/pw-browsers` (see environment note below), `deviceScaleFactor: 1`,
waiting for `document.fonts.ready`; zero console errors or page errors on any page:

- `QA-06-home-desktop-light.png` (1440x1000), `QA-06-home-desktop-dark.png` (1440x1000)
- `QA-06-home-phone-light.png` (390 wide, full page)
- `QA-06-features-desktop-light.png` (1440x1000), `QA-06-features-phone-dark.png` (390 wide, full page, dark)
- `QA-06-get-started-desktop-light.png` (1440x1000), `QA-06-get-started-phone-light.png` (390 wide, full page)
- `QA-06-faq-desktop-dark.png` (1440x1000), `QA-06-faq-phone-light.png` (390 wide, full page)
- `apps/site/public/og.png` (1200x630) was composed from the same brand layout served
  over a local HTTP server so the self-hosted brand fonts load

Light/dark use the site's own toggle: an inline head script applies
`localStorage['cc-theme']` or the OS preference before first paint; screenshots with
`colorScheme: 'dark'` confirm the dark palette renders.

## Environment note: the local Chromium build could not render pages

Attempted first: `deps/chromium/out/WP07-R1-Coherent/chrome --headless --no-sandbox …
--screenshot` (Linux, debug component build). It crashed with
`FATAL ui/base/l10n/l10n_util.cc:411 DCHECK … Didn't find a $1 placeholder in "In other
folders"` inside `BrowserActions::InitializeSidePanelActions`. Diagnosis: the shared
`out/` tree currently holds `resources.pak` from 12-09 and `locales/en-US.pak` from 12-10
while the binary is from 12-02; the parallel native QA items are actively rebuilding
those resources, so grit string IDs no longer line up with the older binary
(`siso ninja -C out/WP07-R1-Coherent chrome` reported "no work to do"). This is a state of
the shared build tree, not a site defect, and no product build claim is made here.
Rendering was moved to the isolated Playwright browser noted above; scratch files live in
git-ignored `.qa-tmp/`.

## Claims → status.md mapping (reviewer checklist)

| Claim on the site | Badge | Reference recorded in `src/data/capabilities.ts` |
| --- | --- | --- |
| Isolated Spaces (per-Space profiles/accounts across restart) | works | Spaces S1; account-isolation and restart evidence, Dec 2026 |
| Per-Space human/agent takeover (fencing, regrant) | works | Spaces S2, S3 |
| Cloud Spaces (hosted worker, reconnect/restart) | works | Cloud C1–C4; hosted acceptance 2026-12-05 |
| Cloud tabs (remote surface, trusted input) | works | Remote tabs R1–R3 |
| SDK and CLI for agents (scoped, denials) | works | SDK A1–A4 |
| Move a tab (URL reopen under destination account) | works | Remote tabs R3; transfer evidence 2026-12-03 |
| Spaces layout (sidebar, overview, Alt/Option+S) | experimental behind Labs | Spaces layout evidence 2026-12-10; Labs 2026-12-09 |
| Product sign-in (Dex/PKCE, revocation) | experimental | Identity I1–I3; production hosting open |
| Command bar (Cmd+T) | planned | WP-11 in_progress; QA-03 |
| Status page `chrome://cloud-chrome-status` | planned | QA-04 (recorded, not started) |
| Durable cloud storage | planned | Cloud module; handoff limits 2026-12-05 |

Explicit non-claims enforced in the copy: no live page-state migration, no universal
login transfer, no signed or notarized builds, no durable cloud storage, no ownership of
Chromium trademarks (independent BSD-3-Clause prototype, not affiliated with Google).

## Verified

- `bun run build` in `apps/site` succeeds; root and site typechecks pass; outer tests
  unaffected; all four pages plus metadata assets return 200 from the built output;
  sitemap/robots present; fonts self-hosted; release links resolve to existing assets;
  light/dark and phone-width rendering captured with no console errors.

## Not verified / pending

- **Deploy runs.** `site-deploy.yml` (production) fires on the first push to `main`
  touching `apps/site/**`; `site-preview.yml` fires on the first PR touching the site.
  The action pins bun/node (`package_manager: bun`, node 22) and runs `bun install`,
  `vercel pull`, `vercel build`, `vercel deploy --prebuilt` in `apps/site`. Run URLs,
  the preview URL (`pr-<n>--cloudchromium.vercel.app`) and production deploys will be
  recorded after the orchestrator pushes. Hand-deploying was forbidden, so Vercel's
  build of this directory is unverified until then.
- **Custom domain.** `https://cloudchromium.w3dev.app/` already resolves to Vercel
  (HTTP/2 404, `server: Vercel`, `x-vercel-error: DEPLOYMENT_NOT_FOUND`,
  `x-vercel-id: fra1::…`), i.e. DNS is in place and only the first production
  deployment is missing. Per instructions the project/domain attachment stays with the
  user; re-check `curl -I` per page for the production 200s once deployed.
- **Social-card rendering** of `og.png` on real platforms, and non-Chromium browsers
  (Safari/Firefox) — only Chromium-based rendering was checked.
- macOS-specific presentation of the site was not separately verified (CSS-level
  only; no macOS hardware involved).

## Production deploy (added by the orchestrator, 2026-12-10)

- First deploy run [48527659834](https://github.com/W3DevTech/cloud-chromium/actions/runs/48527659834) failed: `Error: Found invalid or discontinued Node.js Version: "26.x"` (the Vercel project setting). Fix in `f275265`: `"engines": {"node": "24.x"}` in `apps/site/package.json` and `node_version: '24'` for `W3Dev/vercel-deploy`.
- Second run [48527869161](https://github.com/W3DevTech/cloud-chromium/actions/runs/48527869161): success.
- `curl` against https://cloudchromium.w3dev.app/ (server: Vercel, HSTS on): `200` for `/`, `/features/`, `/get-started/`, `/faq/`, `/robots.txt`, `/sitemap-index.xml`, `/og.png`. GitHub links on the home page (repo, latest release, status.md, licence) return 200.
- The per-deployment `*.vercel.app` URL returns `302` to Vercel login (deployment protection); the public domain is unaffected.
- Download buttons link to the latest-release page, not to individual assets.
