# WP-13 launcher backend end to end (December 10)

- Code: commit `0995be8` plus the site mount, run from the working tree (not yet pushed).
- Launcher: `packages/launcher/src/serve.ts` on this Linux host with the production
  Neon database and the boat API key, reachable through a temporary Cloudflare
  quick tunnel (so the issuer was the tunnel URL, not cloudchromium.w3dev.app).
  Idle window set to 2 minutes for the test (production default 15).
- Golden snapshot: `cloudchromium-golden`, built with
  `infra/boat/build-golden.ts --working-tree` in 25 s (boat's image already has
  Google Chrome). It must be rebuilt from a pushed revision before production use.
- Client: `packages/launcher/src/cli.ts` with the tester account (headless
  password approval of the same loopback flow the desktop app uses).
- Neon: migration `0001_launcher` applied (`product_login_flow`, `cloud_sandbox`).

| Check | Result |
| --- | --- |
| Sign-in through the launcher (`/api/product/login/start` → `/auth/authorize` → `/complete`) | Pass |
| Unapproved account asks for a sandbox | `waitlist`, no boat call |
| `approve.ts tester@…` then `cli.ts sandbox` | `creating` 5.1 s → `booting` 8.1 s → `worker` 14.2 s → `running` **20.6 s** |
| Worker validates the product session through `/api/sessions/introspect` | `/product/spaces` 200; the tester owns the Space |
| Browse through the boat URL | `pages.list` 72 ms, `page.goto https://example.com/` 290 ms, title "Example Domain" |
| Idle stop from worker heartbeats (2-minute window) | Launcher stopped the sandbox 165 s after the last command; boat state `archived` |
| Resume after the idle stop | `resuming` → `running` in **9.3 s**; same URL; tab kept its page |
| Logout at the launcher | Worker refused the token once its 30 s introspection cache expired (403) |
| Reaper | Wrong secret 401; correct `CRON_SECRET` 200 `{"stopped":[]}` |

Automated tests: `bun test ./packages ./services ./tests/integration` 255 pass, 0 fail;
with a local Postgres 17 (`CLOUD_CHROME_AUTH_TEST_DATABASE_URL`) the auth and
launcher suites pass 26/26, including the 3-sandbox cap under 6 concurrent starts
and a sign-in started on one instance and completed on another.

Cleanup: the test sandbox was deleted; the tester's registry row was reset
(approval kept, generation 1); tunnel and launcher stopped. The golden snapshot
was kept.

Not covered: the Vercel deployment (needs its environment variables), the
native app (phase 3), a cold resume on a new machine through the launcher (the
spike covered it), and the 15-minute window at full length.

## Production check (2026-12-11)

The launcher variables are set in the Vercel project (Production, Config type) and the site was redeployed by run 48725916246.
On https://cloudchromium.w3dev.app the cron secret is enforced (401 without it, 200 with it), the tester signed in with the CLI,
the sandbox went from nothing to running in 14.3 s, and `/product/spaces` on the worker answered 200 for the tester.
The golden snapshot was rebuilt from 819566b. `BOAT_API_KEY` is still the 7-day trial key and must be replaced before it expires.
