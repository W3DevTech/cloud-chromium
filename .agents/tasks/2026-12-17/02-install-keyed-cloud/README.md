# Install-keyed cloud sandboxes (decision D6, 2026-12-17)

Goal: turning on Cloud browsing in chrome://settings/labs gives this install a
boat.dev sandbox and a working "Move tab to Cloud Space", with no sign-in and
no launch switches. See [decision D6](../../2026-09-11/01-prototype/decisions.md).

## Starting point

- The launcher (WP-13 phase 2) is live at `https://cloudchromium.w3dev.app/api/*`.
  It holds the boat.dev key, records sandboxes in Neon (`cloud_sandbox`) and
  reaps idle ones every 10 minutes. It is keyed by a signed-in Better Auth user;
  an operator approves each account (`packages/launcher/src/approve.ts`).
- The worker validates every browser request through
  `POST /api/sessions/introspect`.
- The browser's cloud page (`chrome://cloud-chrome-remote`) is behind the
  disabled `CloudChromeRemoteViewer` feature and reads its worker address from
  `--cloud-chrome-remote-worker-origin`. It signs in with a loopback PKCE flow
  (`/product/login/{start,complete}`), then pairs, lists Spaces and moves tabs
  with that session.

## Plan

### Backend (packages/auth, packages/launcher)

1. Migration `0002_install`: table `cloud_install` (`install_id` primary key,
   `token_hash` unique, `created_at`, `last_seen_at`); `cloud_sandbox.user_id`
   no longer references `user` so it can hold an install key
   (`install:<installId>`).
2. `POST /api/installs` registers an install and returns `{installId,
   installToken}` once. Only the SHA-256 of the token is stored. Rate limit per
   client IP and a global daily cap.
3. `GET|POST /api/sandbox` and `POST /api/sessions/introspect` accept an install
   token as well as a product session. An install's sandbox runs with
   `CLOUD_CHROME_PRINCIPAL_ID=install:<installId>`.
4. Approval stays an operator step (budget): `approve.ts --install <id>`. An
   unapproved install gets `NOT_APPROVED`, and the browser shows the system ID
   to send to the operator.

### Browser (Chromium patch)

5. Local State holds the install ID and the OSCrypt-encrypted install token,
   created on first use after Cloud browsing is turned on.
6. A browser-process `CloudLauncherClient` (launcher origin compiled in,
   overridable for tests) registers the install, calls `/api/sandbox` and polls
   until `running`, then exposes the worker origin.
7. `chrome://cloud-chrome-remote` is enabled whenever Cloud browsing is on. Its
   CSP allows `https://*.on.boat.dev` and `wss://*.on.boat.dev`, and the handler
   checks the exact origin from the launcher. Launch switches still override.
8. The page's sign-in step uses the install token instead of the PKCE flow;
   pairing, Space listing and moves are unchanged.
9. Entry points: "Move Tab to Cloud Space…" in the tab menu (opens the page with
   the move panel and the tab preselected); the status page shows the system
   ID, approval and sandbox state.

### Verification

- Launcher unit tests for registration, install-token sandbox and
  introspection; the existing launcher end-to-end test with an install token.
- Browser tests with a fake launcher (registration, polling, origin, CSP, menu
  item, status rows).
- Live check against the deployed launcher after the migration, with one
  approved install.

## Progress

- Backend (steps 1–4) is done:
  - `packages/auth` schema and `drizzle/0002_install.sql`;
  - `packages/launcher/src/installs.ts` (memory and Drizzle registries);
  - `handler.ts` (`POST /api/installs`; install tokens accepted by
    `/api/sandbox` and introspect);
  - `approve.ts --install <id> [--revoke]`.
- Registration is limited only by the global daily cap
  (`CLOUD_CHROME_INSTALL_DAILY_CAP`, default 50). There is no per-IP limit:
  Vercel's client IP header would need trusting, and the cap plus operator
  approval already bound the cost.
- Install subjects use the account format (`<origin>/auth#install%3A<id>`),
  because workers only accept subjects from the launcher's issuer.
- Introspection reports `issuedAtMs` as the install's registration time. The
  worker reads its clock before it asks, so the launcher's "now" would be in the
  worker's future and the session would be refused.
- `cloud_sandbox.user_id` no longer cascades from `user`. No code deletes users;
  the Postgres test now removes its own sandbox rows.
- Deploying before the migration is safe for sign-in:
  - install tokens are matched by pattern (`cci_…`) before any query, so
    product sessions never touch `cloud_install`;
  - only `POST /api/installs` fails until the table exists.
- Tests:
  - `bun test` in `packages/launcher` (with the Postgres URL): 16 pass;
  - `tsc --noEmit` is clean for `launcher` and `auth`;
  - `approve.ts --install` was run against a local Postgres.
- Browser (steps 5–9): done in 7ae0b95 and 90a6a62; see "Browser side (2026-12-17)" below.

### Browser side (2026-12-17)

Done, in `scripts/chromium/macos-source.patch`:

- `cloud_chrome/launcher/cloud_launcher_client.{h,cc}`: registers the install
  (POST /api/installs), keeps the system ID in Local State and the token
  OSCrypt-encrypted, asks POST /api/sandbox and polls until running,
  re-registers once on 401, only accepts `https://*.on.boat.dev` workers.
- chrome://cloud-chrome-remote: with Cloud browsing on in Labs and no worker
  switch, the page is in launcher mode ("Connect to cloud"). The worker
  origin comes with the session; waitlist/errors show the message plus the
  system ID (`LastSignInMessage`).
- chrome://cloud-chrome-status: "System ID" and "Cloud sandbox" rows replace
  the Sign-in / Control plane placeholders when the launcher client exists.
- Tab context menu "Move Tab to Cloud Space…" (website tabs, Cloud browsing on)
  opens chrome://cloud-chrome-remote/?move=<url>; the move panel opens with
  that tab preselected.

Verified on Linux: `CloudLauncherBrowserTest.*` (fake launcher: waitlist,
polling, foreign worker rejected, 401 re-register, menu item) and the
regression filter, 205/206 (only the pre-existing
`AppMenuModelTest.ModelHasIcons`). Not verified: a real Mac against the live
service.

## Production steps that need the user

- Applying migration `0002_install` to the production Neon database (needs the
  connection string through the private secret prompt).
- Approving the user's install ID once the browser has registered.
- Tagging the release that carries the browser part.
