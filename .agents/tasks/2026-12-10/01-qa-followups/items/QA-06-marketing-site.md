# QA-06 Product site on Astro, deployed to Vercel

## Request

Build `https://cloudchromium.w3dev.app/` (does not exist yet), probably with Astro, and deploy it to Vercel with the W3Dev deploy action, so people learn what additional things CloudChromium gives them.

## Facts (verified 2026-12-10)

- The action you named, `W3Dev/deploy-vercel`, does not exist. The matching public repository is **`W3Dev/vercel-deploy`** ("Deploy for Vercel"). Inputs include `vercel_token`, `vercel_org_id`, `vercel_project_id`, `package_manager` (default bun), `working_directory`, `environment` (`preview` or `production`), `alias_prefix`, `alias_domain`, `prebuild_script`, `predeploy_script`. Confirm this is the intended action before using it.
- `W3DevTech/web-starter-kit` has working `deploy-vercel.yml` and `deploy-vercel-preview.yml` workflows and an Astro row, to copy the structure from.
- The repository has `apps/cli` today and no web app. Proposed location: `apps/site`.
- Decided by the user: Vercel team id `team_bhbVYR6BqVYMXKwAp7F1k5ib`, project id `prj_jyWnBtG7JLuC86Wjv0it8VyDBKJe`. The token is the repository secret `VERCEL_TOKEN` (set by the user through the secure input). Still open: attaching `cloudchromium.w3dev.app` to the project and its DNS record.

## Work

1. Scaffold `apps/site` with Astro (static output, no server runtime), Bun workspace member, a `typecheck`/`build` script, and its own tsconfig compatible with the root `typecheck` setup in `AGENTS.md`.
2. Pages:
   - **Home:** what CloudChromium is, in one screen. Download buttons that resolve to the latest GitHub release asset (macOS arm64, Linux x86_64) with checksums and the "unsigned, Gatekeeper may prompt" note.
   - **What you get:** isolated Spaces (separate profiles), per-Space human/agent takeover, product sidebar, command bar (Cmd+T), cloud Spaces and cloud tabs, SDK and CLI for agents. Each claim carries a status badge (works / experimental / planned) taken from `status.md`; do not claim live page-state migration or universal login transfer (see `AGENTS.md` transfer limits).
   - **Get started:** install, then how to turn on Cloud browsing at `chrome://settings/labs` (shown as copyable text, not a link), relaunch, and how to confirm it works (links to the QA-04 status page description).
   - **FAQ / limits:** experimental, unsigned, no durable cloud storage yet, what is local vs cloud.
3. Metadata: titles, description, Open Graph image, favicon from `scripts/chromium/cloudchromium-icon.png`, sitemap, robots.
4. Workflows: `.github/workflows/site-preview.yml` on pull requests touching `apps/site/**` and `.github/workflows/site-deploy.yml` on push to `main` plus manual dispatch, both calling `W3Dev/vercel-deploy@main` with `working_directory: apps/site`. Pin the action to a commit once chosen. Least-privilege `permissions`. Secrets from repository secrets only.
5. Custom domain on the Vercel project and DNS record, documented in the evidence file.

## Acceptance

- `bun run build` in `apps/site` succeeds; root `typecheck` still passes.
- Preview deploy on a PR returns a URL that loads; production deploy serves `https://cloudchromium.w3dev.app/` over HTTPS with a 200 for each page above.
- Every capability claim on the site maps to a line in `status.md` or is labelled planned. Reviewer checks this list.
- Download links resolve to existing release assets.
- Evidence file with deploy run URLs, `curl -I` output and screenshots at desktop and phone width.

## Out of scope

Analytics, accounts, pricing, a sign-up form, and anything that implies signed or notarized builds.
