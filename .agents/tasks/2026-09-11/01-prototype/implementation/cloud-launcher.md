# WP-13 — Cloud launcher (on-demand boat.dev sandboxes)

Status: phase 2 (launcher backend) built and tested end to end on December 10
([evidence](../evidence/launcher-e2e-2026-12-10.md)); not yet deployed to
Vercel. The user chose this "Option 2" over a single always-on sandbox on
December 10.

## Goal

A user installs CloudChromium, signs in, and gets a cloud sandbox without any
operator step. The sandbox starts when the user needs it and stops when idle.
Nobody hand-configures server addresses or launch switches.

## Why the current design cannot do this

- The worker hosts the sign-in page, so a stopped sandbox means the user
  cannot even sign in, and nothing can wake it.
- The native app reads its addresses once, from launch switches:
  `--cloud-chrome-product-origin`, `--cloud-chrome-product-issuer` and
  `--cloud-chrome-remote-worker-origin`
  (`cloud_chrome_login_handler.cc`, `cloud_chrome_remote_ui.cc`). The viewer's
  CSP `connect-src` is built from the worker origin when the WebUI is created.
  A released app launched normally has none of these switches.
- Starting a boat sandbox needs a boat API key, which must never ship in the
  desktop app.

## Shape

```
CloudChromium (macOS)
  |-- sign-in, launch ------> cloudchromium.w3dev.app (Vercel, stateless)
  |                             /auth/*        Better Auth (moved from the worker)
  |                             /api/product/login/{start,complete}
  |                             /api/sandbox   ensure the user's sandbox is running
  |                             /api/sessions/introspect   (for workers)
  |                             cron: stop idle sandboxes
  |                             holds BOAT_API_KEY, Neon URL, auth secret
  |                                   |
  |                                   |-- boat API: fork / resume / exec / host / stop
  |                                   `-- Neon: accounts, product sessions, login flows, sandbox registry
  |
  `-- Spaces, viewer, commands --> https://<user-sandbox>-<port>.on.boat.dev
                                     worker (control plane + Chromium), owner = that user
                                     validates sessions through the launcher; holds no database credentials
```

### Launcher (apps/site on Vercel)

The launcher is stateless request handling, which suits serverless even though
the worker does not. It adds on-demand routes to the existing Astro site with
the Vercel adapter; marketing pages stay prerendered.

- **Sign-in moves here.** Issuer becomes `https://cloudchromium.w3dev.app/auth`.
  `@cloud-chrome/auth` is reused. Pending login flows move from process memory
  to a Neon table, because serverless instances do not share memory.
- **`POST /api/sandbox`** (product session bearer): look up the user's sandbox
  in the registry. Create it by forking the golden snapshot, or resume it,
  start the worker, wait for `/healthz`, and return
  `{ state, workerOrigin }`. It returns `starting` with a retry hint while
  boot is in progress, so the app can show progress instead of a long request.
- **`POST /api/sessions/introspect`**: workers send a product session token
  with their per-sandbox secret and get back the subject and expiry. Logout
  is effective immediately and sandboxes never hold the Neon URL.
- **Idle reaper** (Vercel cron): stop sandboxes with no viewer or command
  activity for the idle window. Workers report activity to the launcher.
- **Limits** protect the budget: a cap on running sandboxes and on sandboxes
  created per day, and a size (small: 2 vCPU, 4 GB).

### Sandbox (one per user)

- Created by `boat fork` from a golden sandbox that holds the worker image
  and Chromium build, so creation does not download a browser.
- The worker runs with `CLOUD_CHROME_PRINCIPAL_ID` set to the user's subject,
  so the user owns every Space in it. The port is hosted with
  `--localhost --public`; boat terminates TLS.
- The worker's `LoginProvider` becomes verify-only: it introspects tokens
  through the launcher (with a short cache) and disables its own login routes.
- Per-user sandboxes keep one user's browser profiles in one VM and match the
  existing single-writer model, so no worker-side multi-tenancy is needed.

### Native app (Chromium patch; needs a new build)

- Compile in the launcher origin `https://cloudchromium.w3dev.app`, which a
  switch can still override for tests. Existing switches keep working.
- Sign-in posts `login/start` and `login/complete` to the launcher, not the worker.
- After sign-in, call `/api/sandbox`, show "Starting your cloud browser…"
  until it is `running`, then use the returned origin as product and worker
  origin for this session.
- The viewer CSP cannot be fixed at WebUI creation. Either recreate the WebUI
  after the origin is known, or allow `https://*.on.boat.dev` and
  `wss://*.on.boat.dev` and check the exact origin in the handler. Decide
  during implementation; the second is simpler.

## Spike results (December 10)

Phase 1 ran on a small sandbox with stock Chrome; details in
[the evidence](../evidence/boat-spike-2026-12-10.md). The design holds, with
these changes:

- **A stopped sandbox's URL does not answer and is not woken by a request.**
  The launcher is required, and the native app needs a short request timeout
  that sends the user back to the launcher.
- **Every start sets a fixed hostname** (`sudo hostname cloudchromium-worker`)
  before the worker starts. Fork, create-from-snapshot and a resume after
  about 10 minutes land on a new machine with a new hostname, and Chrome's
  profile locks embed the hostname. With it, all Spaces reopened after an
  unclean stop.
- **The launcher starts the worker itself** with a detached command after
  create, fork or cold resume; a quick resume (same machine) keeps it running.
  The launcher checks `/healthz` first and starts the worker only if needed.
- **New users are created from a saved golden snapshot** (`POST /sandboxes`
  with `from`) and `noEnv: true`. The golden sandbox must be saved with the
  worker stopped and no user profiles. Cold start measured: about 10 s to a
  public `/healthz`.
- **Re-hosting is not needed after resume**; the URL kept working. Host once
  at creation with `public: true, localhost: true`.
- **Capacity:** about 250 MB per open Space; 6–8 open Spaces per small sandbox.
- **Rate limits** can key on `X-Forwarded-For` (first entry) or
  `CF-Connecting-IP`; boat sends both.
- Still open: which key preset the launcher needs (the spike used
  `full-sandbox`), the W3Dev fork build in a sandbox, and `exact` snapshots for
  profile consistency on stop.

## Phases and gates

1. **boat spike** — done December 10 (see results above). It checked: fork time from a golden
   snapshot; resume time; whether the worker can start on its own after resume
   or must be started with `exec`; which key preset allows fork, resume, exec,
   host and stop; `/stream` and WebSockets through `on.boat.dev`;
   `X-Forwarded-For`; and what a stopped sandbox's URL returns.
2. **Launcher backend** — built December 10 (`packages/launcher`, mounted in
   `apps/site` under `/api` and `/auth`; `infra/boat`): sign-in on the site, login flows and sandbox registry
   in Neon, `/api/sandbox`, introspection, verify-only worker, idle reaper,
   limits. This can be tested end to end with the CLI loopback sign-in, before
   any native change.
3. **Native app**: launcher discovery, start-up progress UI, dynamic origin and
   CSP. Ship through the macOS CI build and the hosted-Mac acceptance run.
4. **Operations**: golden snapshot rebuild on release, migrations, and alerts on
   spend and failed launches.

## Decisions (December 10)

1. **Approved accounts only.** Anyone can sign up and use local Spaces. The
   launcher creates a sandbox only for accounts an operator has approved;
   others get a waitlist response from `/api/sandbox`.
2. **Idle stop after 15 minutes** without a viewer or command.
3. **At most 3 sandboxes running at once.** A fourth request gets a "busy"
   response with a retry hint.
4. **One sandbox per account, not per Space.** One sandbox holds all of that
   account's cloud Spaces and their tabs. Each Space is its own Chromium
   profile and process inside the sandbox. Another sandbox is needed only for
   another account. On the small size (4 GB) RAM limits how many Spaces can be
   open at once; the spike measures that number.

## Risks

- boat facts come from docs, not tests; phase 1 can change the design.
- Cold start (fork or resume plus worker and Chromium start) sets the first
  experience. If it is slow, keep a small warm pool.
- The launcher becomes the critical path for sign-in. Vercel and Neon outages
  block new sessions; running sessions continue until expiry.

## Phase 2 as built

- `packages/auth`: login flows in `product_login_flow`; `cloud_sandbox` holds
  approvals and each account's sandbox (`drizzle/0001_launcher.sql`).
- `packages/launcher`: `Launcher` advances a sandbox one step per
  `POST /api/sandbox` (create from the golden snapshot with an idempotency key,
  resume, host port 8787 once, start the worker, check `/healthz`) and returns
  `waitlist`, `busy` (503), `starting` with a phase and retry hint, or
  `running` with `workerOrigin`. The cap uses a Postgres advisory lock.
- Workers get `CLOUD_CHROME_SANDBOX_SECRET = HMAC(launcher secret, sandbox id)`
  for this command only; `start-worker.sh` writes it to a 0600 file. The worker's
  `LauncherSessionProvider` introspects bearers (30 s cache, fails closed) and
  forwards logout. `WorkerActivity` counts requests, viewer sockets and streams;
  a heartbeat each minute reports idle time and the launcher stops the sandbox
  at the window. `/api/cron/reap` stops running sandboxes with no heartbeat for
  window + 5 minutes and starts stuck over 10 minutes.
- Operator tools: `approve.ts <email> [--revoke]`, `build-golden.ts`, `cli.ts`.
- Deploy needs these Vercel environment variables: `CLOUD_CHROME_AUTH_DATABASE_URL`
  (Neon pooled URL), `CLOUD_CHROME_PUBLIC_ORIGIN=https://cloudchromium.w3dev.app`,
  `CLOUD_CHROME_AUTH_SECRET`, `CLOUD_CHROME_AUTH_SIGNUP_ALLOWLIST=*`,
  `BOAT_API_KEY`, `CLOUD_CHROME_GOLDEN_SNAPSHOT=cloudchromium-golden`,
  `CLOUD_CHROME_LAUNCHER_SECRET`, `CRON_SECRET`. Without them `/api/*` and
  `/auth/*` return 503 and the pages are unaffected.
- The reaper needs a scheduler every 5–15 minutes (a GitHub Actions schedule
  calling `/api/cron/reap` with `CRON_SECRET`); worker heartbeats do the
  normal idle stop without it.
- Known limits: pending sign-ins are capped at 512 globally with no per-IP limit
  on `login/start`; the site's trailing-slash policy makes `/api/x` a 308 to
  `/api/x/` (method and body kept).
