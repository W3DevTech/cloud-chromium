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
