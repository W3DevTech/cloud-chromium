# Deployment strategy

Proposed on December 6 and approved by the user on December 10 (decisions D1
and D2 in [decisions.md](decisions.md)). Nothing is deployed yet;
[status.md](status.md) moves only when evidence exists.

## Decisions

On December 10 the user chose on-demand sandboxes started by a launcher on
`cloudchromium.w3dev.app` ("Option 2"). The design is
[WP-13 Cloud launcher](implementation/cloud-launcher.md). It supersedes the
single-sandbox topology below, which remains the shape of each user's sandbox.

| Topic | Decision |
| --- | --- |
| Hosting | One boat.dev sandbox runs the worker. No separate VM or fallback host. Serverless runtimes are rejected for the worker. |
| Budget and region | $20/month. Any region. |
| Product origin | The sandbox's boat.dev hosted-port URL, `https://<subdomain>-<port>.on.boat.dev`. `cloudchromium.w3dev.app` stays the Vercel product site. |
| Accounts | Email/password accounts in Better Auth, stored in Neon Postgres through Drizzle ([packages/auth](../../../../packages/auth/README.md)). Sign-up is open to anyone. Dex stays as the local and CI integration issuer. |
| Email | zsend.dev, configured later. Verification and password reset wait for it. |

## Why one sandbox and not serverless

The worker owns live per-Space Chromium processes, a persistent profile volume,
a single-writer state file with `flock` fencing, and long streaming responses.
Function and request-scoped platforms (Lambda, Cloud Functions, Cloud Run,
Fargate) conflict with all four. In Chromium mode the worker image is also the
control plane and product gateway, so the unit of deployment is one sandbox per
profile disk. Scale-to-zero comes from `boat stop` and `boat resume`. Restart
already restores tab URLs from the checkpoint, advances the epoch and runtime
generation, and marks Tasks interrupted.

## Topology

```
CloudChromium (macOS) --HTTPS/WSS--> https://<subdomain>-<port>.on.boat.dev  (boat terminates TLS)
                                       `-- boat relay (--localhost) --> control plane on 127.0.0.1:<port>
                                             control plane + Chromium + /auth sign-in pages
                                             |-- sandbox disk: state file and per-Space profiles
                                             `-- Neon Postgres (TLS): accounts and product sessions
```

According to the boat.dev hosting docs (read December 10, not yet tested):

- A hosted port gets `https://<subdomain>-<port>.on.boat.dev`. The URL stays the
  same across stop and resume; the app must be started again after resume.
- boat terminates TLS and carries HTTPS and WebSockets, so no Caddy is needed.
- `boat host <id> <port> --localhost` relays to an app listening on loopback,
  which matches the control plane's loopback-only product listener.
- Ports are private by default and gated by a `?_token=` link that becomes a
  browser cookie. The native browser and CLI cannot carry that cookie, so the
  port must be `--public`. Product sessions, worker tokens and the operator
  bearer remain the access control.
- Custom domains are not supported, and the IP changes on every resume, so the
  product origin is the boat URL rather than a `cloudchromium.w3dev.app` name.
  Renaming the sandbox subdomain changes the URL.
- Proxy timeouts for long responses and whether boat sends `X-Forwarded-For`
  are not documented. Sign-in rate limits are keyed by that header, so a
  missing header would make them global. Both are spike checks.

Start the native browser with `--cloud-chrome-product-origin=<boat URL>/`,
`--cloud-chrome-product-issuer=<boat URL>/auth` and the matching worker origin.

## Spike gates on boat.dev

Record each result under `evidence/` with date, revision, platform, commands,
expected and actual results, exit status and artifacts.

1. Run the worker with the Chromium sandbox on (user namespaces).
2. Host it with `--localhost --public`; hold `/stream` and a viewer WebSocket open
   for 10 minutes through the `on.boat.dev` URL.
3. Check whether requests carry `X-Forwarded-For`, and sign in with the
   [test account](../../../testing/README.md).
4. Stop and resume; measure resume time, restart the worker, and confirm the URL,
   state file, profile, tab restore and product session survive.
5. Repeat stop/resume while Chrome is active; check the profile for corruption.
6. Fork from a snapshot with the Chromium build baked in, as a golden image.

## Remaining gaps

1. A start script for the sandbox: secret files, environment, `boat host`, and a
   restart after every resume.
2. Email delivery through zsend.dev for verification and password reset.
3. Backups of the state file and profile disk. Neon covers account data.

## Release path

```
tag -> build Linux fork bundle -> worker image at a pinned digest -> registry
    -> worker-image smokes -> apply auth migrations -> deploy to the boat sandbox (same disk and hostname)
    -> /healthz and product sign-in smoke -> record evidence
```
