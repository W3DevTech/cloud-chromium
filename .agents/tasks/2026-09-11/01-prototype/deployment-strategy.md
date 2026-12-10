# Deployment strategy

Proposed on December 6 and approved by the user on December 10 (decisions D1
and D2 in [decisions.md](decisions.md)). Nothing is deployed yet;
[status.md](status.md) moves only when evidence exists.

## Decisions

| Topic | Decision |
| --- | --- |
| Hosting | One boat.dev VM runs the worker. A plain Debian VM is the fallback. Serverless runtimes are rejected for the worker. |
| Budget and region | $20/month. Any region. |
| Domain | `cloudchromium.w3dev.app`. The apex serves the product site from Vercel. |
| Accounts | Email/password accounts in Better Auth, stored in Neon Postgres through Drizzle ([packages/auth](../../../../packages/auth/README.md)). Dex stays as the local and CI integration issuer. |

## Why one VM and not serverless

The worker owns live per-Space Chromium processes, a persistent profile volume,
a single-writer state file with `flock` fencing, and long streaming responses.
Function and request-scoped platforms (Lambda, Cloud Functions, Cloud Run,
Fargate) conflict with all four. In Chromium mode the worker image is also the
control plane and product gateway, so the unit of deployment is one host per
profile volume. Scale-to-zero comes from stopping and resuming that VM. Restart
already restores tab URLs from the checkpoint, advances the epoch and runtime
generation, and marks Tasks interrupted.

## Topology

```
CloudChromium (macOS) --HTTPS/WSS--> Caddy (TLS) on the VM
                                       `-- everything --> worker container on 127.0.0.1
                                             control plane + Chromium + /auth sign-in pages
                                             |-- volume: state file and per-Space profiles
                                             `-- Neon Postgres (TLS): accounts and product sessions
```

- The control plane listens on loopback only; Caddy terminates TLS.
- `/auth/authorize` is the sign-in page and `/auth/api/*` is the Better Auth API.
  The native browser's issuer switch is `<product origin>/auth`, so the existing
  native sign-in code works unchanged.
- Product sessions are stored by digest in Postgres and survive a worker
  restart. Worker tokens and viewer grants remain process-local.

### Product origin hostname

The apex `cloudchromium.w3dev.app` is the Vercel product site, and the native
browser requires its product origin to equal the worker's HTTPS origin. The
worker therefore needs its own hostname. Proposed: `app.cloudchromium.w3dev.app`,
an A/AAAA record pointing at the VM. It is a single environment variable
(`CLOUD_CHROME_PUBLIC_ORIGIN`) and the native `--cloud-chrome-product-origin`
switch, so it can change before launch. boat.dev changes the VM address on
resume, so the DNS record must be updated on resume (or fronted by a stable
proxy) until the spike shows otherwise.

## Spike gates on boat.dev

Record each result under `evidence/` with date, revision, platform, commands,
expected and actual results, exit status and artifacts.

1. Run the worker with the Chromium sandbox on (user namespaces).
2. Hold `/stream` open for 10 minutes through the public address.
3. Stop and resume; measure resume time and confirm state file, profile and tab restore.
4. Repeat stop/resume while Chrome is active; check the profile for corruption.
5. Fork from a snapshot with the Chromium build baked in, as a golden image.

## Remaining gaps

1. Committed Caddy and container configuration for the VM.
2. DNS for the product origin hostname and its update on resume.
3. Email delivery for verification and password reset (not wired yet; sign-up
   is limited by an allowlist instead).
4. Backups of the state file and profile volume. Neon covers account data.

## Release path

```
tag -> build Linux fork bundle -> worker image at a pinned digest -> registry
    -> worker-image smokes -> apply auth migrations -> deploy (same volume and hostname)
    -> /healthz and product sign-in smoke -> record evidence
```
