# @cloud-chrome/launcher

Starts one boat.dev sandbox per approved account and lets its worker check
sessions. Design and status: `.agents/tasks/2026-09-11/01-prototype/implementation/cloud-launcher.md`.

Production runs inside `apps/site` (Vercel functions under `/api` and `/auth`).
`src/serve.ts` runs the same handler with Bun for development. Environment:
see `src/config.ts`.

```sh
bun packages/launcher/src/approve.ts person@example.com          # needs CLOUD_CHROME_AUTH_DATABASE_URL
BOAT_API_KEY_FILE=key bun infra/boat/build-golden.ts <revision>  # golden snapshot
bun packages/launcher/src/cli.ts login && bun packages/launcher/src/cli.ts sandbox
```

Secrets stay on the launcher: the boat key and database URL never reach a
sandbox. Workers receive only a per-sandbox HMAC secret.

## Updating an existing sandbox

A rebuilt golden snapshot only reaches new sandboxes. To update the worker in one existing sandbox, keeping its
browser profile and cookies:

```sh
# Dry run: reads the sandbox and prints the plan.
BOAT_API_KEY_FILE=key bun infra/boat/update-worker.ts <sandbox-id> <full-commit>
# Update. --working-tree instead of a commit sends the local files.
BOAT_API_KEY_FILE=key bun infra/boat/update-worker.ts <sandbox-id> <full-commit> --apply
```

- A stopped sandbox is not started unless `--start` is given with `--apply` (starting may cost money). A sandbox
  started this way is stopped again at the end unless `--keep-running` is given.
- The new release is installed beside the old one and first tried with an empty temporary profile and with a copy
  of the saved Space records. Only then are the folders swapped and the worker restarted (about a minute offline).
  If `/healthz` fails, the old worker and its Space records are put back.
- The swap runs detached in the sandbox and reports to `~/cc-update-<time>.log`, so a lost connection does not
  interrupt the check or the rollback.
- Old releases stay in the sandbox as `~/cc-previous-<time>` (failed ones as `~/cc-failed-<time>`), and a copy of the
  browser state from before the update as `~/state-backup-<time>`. That copy holds sign-ins. Remove them by hand
  when no longer wanted.
- If no worker is running, only the files are swapped; the launcher starts the new worker on next use and nothing
  rolls back automatically. Prefer updating while the worker runs: open the cloud browser, close it, then update
  within the 15-minute idle window.
- Run it while the cloud browser is not in use: the sandbox can be stopped for being idle in the middle of a run,
  and open pages reconnect after the restart. If a run is cut off, run the dry run again to see the state.

Exit codes: 0 done, 1 failed or rolled back, 2 usage, 3 the sandbox must be started first.

## Usage statistics (opt-in)

`POST /api/analytics/events/` is the only place the browser sends usage statistics. `src/analytics-allowlist.ts` is the
one list of events and properties; the route (`src/analytics.ts`) refuses anything else and forwards the rest to PostHog
without an address or person profile. Set `POSTHOG_PROJECT_KEY` and `POSTHOG_HOST` to forward; unset, events are
validated and dropped. The privacy page at `/privacy/` is generated from the same list. Design and tests:
`.agents/tasks/2026-12-19/06-analytics/README.md`.
