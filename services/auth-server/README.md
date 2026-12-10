# Local product identity

Production product accounts use email/password sign-in from
[packages/auth](../../packages/auth/README.md). This Dex setup remains the local
and CI integration issuer.

Cloud Chromium uses Dex for the Linux integration issuer. Dex is a Go binary,
with one container and a public OIDC client. This local configuration uses
memory storage and two generated fixture accounts. It requires Docker,
OpenSSL and Bun. It never starts a Java process.

Start from the repository root with a new private directory. The optional
`CLOUD_CHROME_AUTH_PORT` overrides the default port.

```sh
test_root="$(mktemp -d)"
bash services/auth-server/start-local.sh "$test_root/dex"
```

The issuer is `https://127.0.0.1:19443/dex`. Its public client ID is
`cloud-chromium`. The only registered redirect is
`http://127.0.0.1:49152/callback`. Dex enforces S256 PKCE and serves
discovery, authorization, token exchange and signing keys over HTTPS. The
generated certificate and default fixture passwords are under the private directory
from the start command. Add the certificate to Bun's trust for this process
with `NODE_EXTRA_CA_CERTS="$test_root/dex/issuer.crt"`.

The launcher is also usable with local developer accounts instead of the two
generated fixture identities. Write an array of `{ "email", "password" }`
records to a private JSON file (owner-readable only, normally mode `0600`),
then set `CLOUD_CHROME_AUTH_CREDENTIALS_FILE` when starting Dex. The launcher
accepts 1–32 unique email/usernames and passwords of at least 12 characters
and at most 72 UTF-8 bytes; the byte limit matches bcrypt's input limit. It
rejects symlinks, non-regular files and group/world-readable files. It reads
the supplied file directly and does not copy its plaintext passwords into the
generated state. Custom accounts receive stable issuer-and-email-derived
subject IDs across restarts. The same public client, S256 PKCE policy and
exact loopback callback are used for fixture and developer accounts.

```sh
umask 077
custom_root="$(mktemp -d)"
cat > "$custom_root/accounts.json" <<'JSON'
[{"email":"dev@example.invalid","password":"replace-with-a-private-password"}]
JSON
chmod 600 "$custom_root/accounts.json"
CLOUD_CHROME_AUTH_CREDENTIALS_FILE="$custom_root/accounts.json" \
  bash services/auth-server/start-local.sh "$custom_root/dex"
```

This remains a local convenience issuer: its storage is in memory, its TLS
certificate is ephemeral and self-signed, and the sample account is
synthetic. Do not expose it on a network or treat it as an account directory
for production.

## Persistent local operator mode

For a reusable local prototype issuer, set `CLOUD_CHROME_AUTH_MODE=operator`
and provision a new private state directory and account file. This mode uses
a named SQLite3 volume for OAuth state and signing keys, retains its
self-signed loopback certificate in the state directory, and derives stable
subjects from the configured issuer and normalized email. Dex's upstream
storage guide documents SQLite3 for quick local setups and says its storage
contains signing keys and other sensitive state ([Dex storage](https://dexidp.io/docs/configuration/storage/)).

```sh
umask 077
operator_root="$(mktemp -d)"
cat > "$operator_root/accounts.json" <<'JSON'
[{"email":"operator@example.invalid","password":"replace-with-a-private-password"}]
JSON
chmod 600 "$operator_root/accounts.json"
CLOUD_CHROME_AUTH_MODE=operator \
CLOUD_CHROME_AUTH_CREDENTIALS_FILE="$operator_root/accounts.json" \
  bash services/auth-server/start-local.sh "$operator_root/dex-state"
```

The host port still binds only to `127.0.0.1`; the private state directory is
mode `0700`. Keep the account file and whole state directory private. The
launcher provisions the named container and volume once; running it again at
the same state path fails so it cannot silently replace the issuer keys. To
stop and restart the same issuer, use the container ID it prints:

```sh
docker stop "$(cat "$operator_root/dex-state/container-id")"
docker start "$(cat "$operator_root/dex-state/container-id")"
```

The same container mounts the same SQLite volume and TLS certificate after a
restart. Removing the volume loses Dex's persisted signing keys and OAuth
state; replacing the certificate changes the trusted TLS identity. Keep both
when existing product identities must remain valid. To intentionally create
a separate issuer, provision a new state directory and volume. Changing the
port also changes the issuer URL. This mode is for a single local operator
and is not a production identity service.

Enable product authentication on the standalone loopback control plane by
setting `CLOUD_CHROME_CONTROL_HOST=127.0.0.1`,
`CLOUD_CHROME_OIDC_ISSUER`, `CLOUD_CHROME_OIDC_CLIENT_ID` and
`CLOUD_CHROME_OIDC_REDIRECT_URI`. The existing fixed bearer remains a
development operator credential. To dispatch as a product user, provision
the Space owner or membership using the issuer-qualified subject
(`<issuer>#<encoded-sub>`) returned by product login. For the first
standalone Space, set `CLOUD_CHROME_PRINCIPAL_ID` to that value.
The launcher resolves the first fixture account's subject through a real
PKCE login and writes it to `owner-subject`. For local development, use
`CLOUD_CHROME_PRINCIPAL_ID="$(cat "$test_root/dex/owner-subject")"`.

| Request | Result |
| --- | --- |
| `POST /product/login/start`, with `redirectUri` | Returns the authorization URL, state and flow ID |
| `POST /product/login/complete`, with flow ID, exact redirect URI, code and callback state | Exchanges the callback and returns an opaque product session |
| `GET /product/spaces` with the product session as a bearer | Lists the session subject's Spaces |
| `POST /product/spaces/create` and `POST /product/runtime` | The configured owner can provision Spaces and explicitly open or stop a runtime |
| `POST /product/membership` with `spaceId`, `subjectId`, and `operation` | A manager can explicitly grant or revoke agent access to that Space |
| `POST /product/control` with `spaceId`, `expectedEpoch`, `expectedRuntimeGeneration`, and `operation` | Delegates to a registered agent by `subjectId`, or takes human control back. The old lease expires and active Tasks in that Space become interrupted |
| `POST /product/commands` with the product session and a command envelope | Checks membership and the Space lease before dispatch |
| `POST /viewer/session`, `POST /viewer/command` and `POST /transfers` with the product session | Use the same identity and Space scope for viewing, control and URL moves |
| `POST /product/worker-tokens` with Space ID, runtime generation and operation | Issues a local worker credential for one operation and runtime |
| `POST /product/worker-command` with the worker credential and a command envelope | Checks the credential scope, session, live membership and lease |
| `POST /product/logout` with the product session | Revokes local commands, worker credentials and viewer grants derived from the session |

The product gateway and worker credentials are scoped to one standalone
process. Its sessions expire after at most 15 minutes. Worker credentials
expire after at most 60 seconds. A restart discards both. Website sessions
stay in their Chromium profiles.

The [loopback client](loopback-login.ts) receives the native callback at the
registered address. It validates the callback state, exchanges the code and
returns the opaque session to its caller. The callback page displays only
the sign-in result. For an authenticated CLI session, run the following
while the control plane is available. The first command prints a URL to
open in your browser and saves the result in a new private file.

```sh
control=http://127.0.0.1:8787
bun services/auth-server/sign-in.ts "$control" "$test_root/product-session.json"
export CLOUD_CHROME_PRODUCT_SESSION_PATH="$test_root/product-session.json"
export CLOUD_CHROME_COMMAND_URL="$control/product/commands"
unset CLOUD_CHROME_AUTH_TOKEN
```

For the OS credential manager, pass `--system-store` as the second
argument to `sign-in.ts`, export `CLOUD_CHROME_PRODUCT_SESSION_STORE=system`,
and unset `CLOUD_CHROME_PRODUCT_SESSION_PATH` and `CLOUD_CHROME_AUTH_TOKEN`.
The same user must be able to access the credential manager at sign-in
and when running the CLI.

For a remote HTTPS gateway, set `control` to its origin. Trust its CA
on the CLI machine. The registered callback still uses client loopback.

Run the issuer flow and Chromium membership test:

```sh
NODE_EXTRA_CA_CERTS="$test_root/dex/issuer.crt" \
CLOUD_CHROME_TEST_DEX_ISSUER=https://127.0.0.1:19443/dex \
CLOUD_CHROME_TEST_DEX_CREDENTIALS="$test_root/dex/credentials.json" \
CLOUD_CHROME_TEST_CHROME_BINARY=/absolute/path/to/chrome \
bun test ./tests/integration/dex-product-identity.test.ts
```

Stop the test issuer with `docker stop "$(cat "$test_root/dex/container-id")"`.
Keep this configuration on loopback for development. A shared issuer needs
managed TLS, persistent storage and an approved account directory.

## Native viewer sign-in

The registered `chrome://cloud-chrome-remote/` viewer can run the same product
provider flow without a pasted bearer. Launch the development Chromium build
with the viewer feature and pinned HTTPS worker origin, plus the same product
origin and issuer used by the local Dex setup:

```sh
--enable-features=CloudChromeRemoteViewer \
--cloud-chrome-remote-worker-origin=https://product-gateway.example:8443 \
--cloud-chrome-product-origin=https://product-gateway.example:8443 \
--cloud-chrome-product-issuer=https://127.0.0.1:19443/dex
```

Replace the example with the actual private HTTPS gateway origin; the default
control-plane listener at port 8787 is plain HTTP. The product origin must
match the pinned worker origin. The local Dex issuer
certificate must be trusted by Chromium's OS/profile trust store for the
authorization tab. Sign-in opens Dex in another browser tab and receives the
registered `http://127.0.0.1:49152/callback` on an IPv4 loopback listener.
The native viewer checks state and issuer, exchanges the code only with the
configured product origin, and keeps the returned product session in memory.
That session is sent only to the same pinned origin, without cookies or
redirects. Sign-out revokes it; leaving or closing the viewer also attempts
revocation. The server's existing 15-minute session expiry is the fallback if
the browser process ends before that request completes.

For the packaged Mac, the acceptance workflow runs `infra/ci/run-macos-native-login.sh`. It sets up private SSH forwards and copies the fixture certificates, credentials and Space identity. The browser signs in through Dex. Its owner session opens the configured Space, and the viewer connects with the current lease and runtime generation returned by the product API. The client also verifies that sign-out and viewer teardown revoke the session. [Hosted setup](../../infra/ci/README.md).

To repeat the client-only journey on Linux, use the SSH configuration, running forwards and private fixture from that setup. The example expects `test_root` to contain the client copy of `client.env`, `credentials.json`, `issuer.crt` and `worker.crt`. The SSH alias must reach the worker account that owns the test observer. Set `browser_binary` to the packaged Linux fork and `ssh_config` to the pinned client configuration.

```sh
(
  set -eu
  umask 077
  set -a
  . "$test_root/client.env"
  set +a
  cat "$test_root/issuer.crt" "$test_root/worker.crt" > "$test_root/client-cas.pem"
  export NODE_EXTRA_CA_CERTS="$test_root/client-cas.pem"
  export CLOUD_CHROME_TEST_CHROME_BINARY="$browser_binary"
  export CLOUD_CHROME_TEST_DEX_CA="$test_root/issuer.crt"
  export CLOUD_CHROME_TEST_DEX_CREDENTIALS="$test_root/credentials.json"
  export CLOUD_CHROME_TEST_SSH_CONFIG="$ssh_config"
  export CLOUD_CHROME_TEST_SSH_TARGET=linux-worker
  export CLOUD_CHROME_TEST_FIXTURE_DIR="$test_root"
  dbus-run-session -- bun tests/integration/native-login-smoke.ts --client-only --sidebar-tab-check
)
```

Add `--restart-checks` to exercise a gateway interruption, service restart, stale-generation rejection and fresh owner sign-in against that disposable worker.

The product origin must be the same origin as the browser's pinned worker
origin. Optional `CLOUD_CHROME_TEST_HOST_RESOLVER_RULES` sets Chromium's host
resolver mapping; `CLOUD_CHROME_TEST_CERT_SPKI_PINS` accepts a comma-separated
list of base64 SHA-256 SPKI pins for private test TLS endpoints. The script
requires the remote URL to be reachable from the worker and never places the
product session on that URL. Browser DevTools observations are checked so
every request carrying Authorization stays on the configured product/worker
origin.
