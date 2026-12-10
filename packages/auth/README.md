# Product accounts

Email/password accounts for CloudChromium, using
[Better Auth](https://www.better-auth.com/) with a Postgres database (Neon in
production) through Drizzle. The control plane mounts it when
`CLOUD_CHROME_AUTH_DATABASE_URL` is set. Dex in
[services/auth-server](../../services/auth-server/README.md) remains the local
and CI integration issuer; the two are mutually exclusive in one process.

## How sign-in works

The native browser and CLI keep their existing protocol:

1. `POST /product/login/start` with the loopback redirect
   `http://127.0.0.1:49152/callback` returns a URL under `<origin>/auth/authorize`.
2. The browser opens that page. The user signs in or, if allowed, creates an
   account. A user who is already signed in sees **Continue**.
3. The page approves the pending sign-in and redirects to the loopback callback
   with a one-time code (valid for 60 seconds, consumed on the first exchange).
4. `POST /product/login/complete` exchanges the code for a product session.

Product sessions last 15 minutes by default. Only a SHA-256 digest of each
session token is stored, in `product_session`, so sessions survive a worker
restart and `POST /product/logout` revokes them. Passwords are hashed with
scrypt by Better Auth. The account cookie on the sign-in page lasts 7 days, so
signing in again is one click.

The subject used for Space ownership is `<origin>/auth#<user id>`.

## Configure

| Variable | Meaning |
| --- | --- |
| `CLOUD_CHROME_AUTH_DATABASE_URL` | Postgres URL. Remote hosts must use `sslmode=require` (Neon's default). |
| `CLOUD_CHROME_PUBLIC_ORIGIN` | Public HTTPS origin. On boat.dev this is the sandbox's hosted-port URL, `https://<subdomain>-<port>.on.boat.dev`. |
| `CLOUD_CHROME_AUTH_SECRET` | At least 32 random characters, for example `openssl rand -base64 48`. |
| `CLOUD_CHROME_AUTH_SIGNUP_ALLOWLIST` | Who may create accounts: `*` for anyone (production), or comma-separated emails and `@domain` entries. Empty or unset closes sign-up. |
| `CLOUD_CHROME_PRODUCT_SESSION_TTL_SECONDS` | Optional product session lifetime, 60 to 86400. Default 900. |

The control plane must listen on `127.0.0.1` behind a TLS gateway (on boat.dev, `boat host <id> <port> --localhost --public`). Start the
native browser with `--cloud-chrome-product-origin=<origin>/` and
`--cloud-chrome-product-issuer=<origin>/auth`.

## Database

Apply migrations before starting a new version:

```sh
CLOUD_CHROME_AUTH_DATABASE_URL='postgres://…?sslmode=require' bun run --cwd packages/auth db:migrate
```

After changing `src/schema.ts`, generate a migration with
`bun run --cwd packages/auth db:generate` and commit the new files in `drizzle/`.

To make an account the owner of the standalone Space, print its subject and set
`CLOUD_CHROME_PRINCIPAL_ID` to it:

```sh
CLOUD_CHROME_AUTH_DATABASE_URL=… CLOUD_CHROME_PUBLIC_ORIGIN=… bun packages/auth/src/subject.ts owner@example.com
```

## Test

`bun test ./packages/auth/test` runs the full flow on an in-memory adapter.
Set `CLOUD_CHROME_AUTH_TEST_DATABASE_URL` to a disposable Postgres database to
also run it against the real schema and migrations.

## Not yet included

Email verification and password reset need an email sender, which is not
configured. zsend.dev is the planned sender. A shared test account is
described in [.agents/testing](../../.agents/testing/README.md).
