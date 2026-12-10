# Linux worker image

The image runs the standalone control plane as the non-root Bun user. It
ships a selected Linux Chromium bundle and keeps Chromium's own sandbox
enabled. It serves the prototype bearer-authenticated API. A named volume
keeps the Space registry and profile directories together across worker
replacement. Use the same host and volume when demonstrating recovery.

## Build

From the repository root, prepare a directory containing a compatible Linux
Chromium runtime bundle, including `chrome`, its dependent artifacts and
resource files. Use a built fork bundle for fork testing. Record its native
revision and configuration with the resulting image. Keep profiles and
credentials out of the bundle.

```sh
bun install
browser_bundle=/absolute/path/to/verified-browser-bundle
(
  cd "$browser_bundle"
  find . -type f ! -name SHA256SUMS -print0 | sort -z | xargs -0 sha256sum > SHA256SUMS
)
docker buildx build --load --build-context "browser=$browser_bundle" \
  -f infra/worker-image/Dockerfile -t cloud-chromium-worker:local .
```

The image checks every checksum in the supplied manifest, checks that Chrome
can load its runtime libraries and pins the Debian/Bun base by digest.
Debian packages are resolved from the base image's configured repositories at
build time. Bun installs production dependencies from the generated local
`bun.lock` with frozen resolution. Record that lockfile and the resulting
OCI image digest for exact replay.

### Use the verified hosted Linux package

Run this block from the repository root on x86-64 Linux. The December 3 producer published its artifact for seven days. The downloaded ZIP is checked against the independently recorded digest before extraction. The bundle includes its original checksum manifest. [Producer run](https://github.com/W3DevTech/cloud-chromium/actions/runs/47049699028) · [Verification evidence](../../.agents/tasks/2026-09-11/01-prototype/evidence/native-build-checkpoints-2026-12-02.md#final-hosted-linux-package-passed-verification-on-december-3).

```sh
(
  set -eu
  work=$(mktemp -d)
  mkdir "$work/bundle"
  gh api repos/W3DevTech/cloud-chromium/actions/artifacts/15699631693/zip > "$work/package.zip"
  printf '%s  %s\n' 70a5cb44298de2033e5aa445494caa8b16099039ba54fedeeeffbb7e0b444c97 "$work/package.zip" | sha256sum --check
  unzip -q "$work/package.zip" linux-worker.tar.gz -d "$work"
  tar -xzf "$work/linux-worker.tar.gz" -C "$work/bundle"
  (cd "$work/bundle" && sha256sum --quiet --check SHA256SUMS && ./CloudChromium --version)
  bun install
  docker buildx build --load --build-context "browser=$work/bundle" \
    -f infra/worker-image/Dockerfile -t cloud-chromium-worker:local .
)
```

### Use a coherent fork build

Use the GN runtime dependency list to stage the fork executable, its
component libraries and data files. Run this after the successful native
`chrome` build, when other targets have stopped writing to that output.
The helper reads the native output and writes only to the new external
bundle directory. It preserves the original executable hash, records
staging-time source revisions and hashes, and writes a manifest for all
files in the staged bundle. Use Python 3.11 or newer.

```sh
fork_output=deps/chromium/out/WP07-R1-Coherent
browser_bundle=/tmp/cloud-chromium-fork-worker-bundle
python3 infra/worker-image/stage-fork-browser.py "$fork_output" --inspect
python3 infra/worker-image/stage-fork-browser.py "$fork_output" "$browser_bundle" \
  --build-exit-file /absolute/path/to/chrome-build.exit --strip-debug
docker buildx build --load --build-context "browser=$browser_bundle" \
  -f infra/worker-image/Dockerfile -t cloud-chromium-worker:fork .
```

The build exit file must contain `0`. Add `--chrome-not-before` with the
intended build's UTC start time to reject an older executable in a reused
output. Keep the native output with debug symbols. The optional
`--strip-debug` affects only the staged copies, which can substantially
reduce a component build's size. Chromium's user-namespace sandbox policy
still applies inside the worker.

For a quick fork runtime check before running the container smoke, point the
opt-in real-browser suite at the staged executable. Running the
`smoke.ts` and `product-https-smoke.ts` commands below with the new image
tag then checks the same artifact in its container rendering environment.

```sh
CLOUD_CHROME_TEST_CHROME_BINARY="$browser_bundle/CloudChromium" \
  bun test ./services/control-plane/test/chromium-runtime-multitab.test.ts
```

## Run the local verification

Chromium's sandbox needs an OCI policy that allows it to create user
namespaces. On Docker, the Playwright project publishes a seccomp profile
that retains the Docker filter and allows the required namespace calls.
Use the pinned, checksum-verified profile below if the engine defaults
reject Chromium startup. Linux also needs to allow unprivileged user
namespaces under the host's security policy.
[Playwright Chromium sandbox guidance](https://playwright.dev/docs/docker#crawling-and-scraping)

```sh
worker_seccomp="$(mktemp)"
curl -fsSL https://raw.githubusercontent.com/microsoft/playwright/v1.64.1/utils/docker/seccomp_profile.json \
  -o "$worker_seccomp"
printf '%s  %s\n' 'cc3e61cabda6bbc1e53e54d27ba4d55a9d3be829b6dd1a596f4a7b31b1cc7849' "$worker_seccomp" \
  | sha256sum --check
bun infra/worker-image/smoke.ts cloud-chromium-worker:local "$worker_seccomp"
```

The smoke runs a worker and a fixture in separate containers and drives the
worker via a host-side HTTP client. It checks bearer authentication, two
browser launches without the sandbox override, isolated profile state,
replacement with the original volume after forced exit and rejection of
commands carrying the old generation. It cleans up its own containers,
network and volume.

To exercise an encrypted client connection, add the test gateway image as
the third argument. This mode requires OpenSSL and uses two private Docker
networks. The worker and test client can communicate only through the
gateway. No container port is published to the host. The client verifies a
short-lived test certificate, rejects an untrusted connection and uses fresh
authenticated WSS sessions to reconnect to the same running tab. The output
includes the time to start the worker, time to recover the registry and
profiles, 12 HTTPS command round trips and two first-frame timings. Docker
startup and the recovery workflow are included in their respective totals.

```sh
bun infra/worker-image/smoke.ts cloud-chromium-worker:local "$worker_seccomp" \
  caddy@sha256:5f5c8640aae01df9654968d946d8f1a56c497f1dd5c5cda4cf95ab7c14d58648
```

The [product identity fixture](../../services/auth-server/README.md) can also
be composed with the worker. Rebuild the worker from the current source,
then run the product HTTPS smoke. It starts a temporary Dex issuer with two
generated accounts, an isolated client and a TLS gateway. The worker and
gateway share a network namespace so the product listener remains on
`127.0.0.1`. The client uses Dex's S256 flow, a separate worker credential
and an observe-only viewer ticket. The smoke verifies Space denial and
logout revocation across all three credentials. It publishes no host ports.

```sh
bun infra/worker-image/product-https-smoke.ts cloud-chromium-worker:local "$worker_seccomp"
```

For production email/password accounts ([packages/auth](../../packages/auth/README.md)),
mount the Postgres URL and signing secret as files rather than environment
variables, so Chromium child processes never inherit them:
`/run/secrets/cloud_chrome_auth_database_url` and
`/run/secrets/cloud_chrome_auth_secret`. Set `CLOUD_CHROME_PUBLIC_ORIGIN`,
`CLOUD_CHROME_CONTROL_HOST=127.0.0.1` and `CLOUD_CHROME_AUTH_SIGNUP_ALLOWLIST=*`
to let anyone sign up. On boat.dev, boat terminates TLS and relays to the
loopback listener (`boat host <id> <port> --localhost --public`); elsewhere,
share a TLS gateway's network namespace as in the smoke above. Apply the
account migrations before starting a new image.

## Start a local worker

Prepare an absolute path to a token file readable by UID 1000 in the
container and shared only with the worker through a read-only mount. Use a
private containing directory and a fresh token. The sample binds the API
to the host loopback interface.

```sh
worker_token_file=/absolute/path/to/token-file
docker volume create cloud-chromium-local-state
docker run --detach --name cloud-chromium-worker --hostname cloud-chromium-local --init \
  --publish 127.0.0.1:27830:8080 --shm-size 512m \
  --security-opt no-new-privileges=true --security-opt "seccomp=$worker_seccomp" \
  --mount type=volume,src=cloud-chromium-local-state,dst=/var/lib/cloud-chromium \
  --mount "type=bind,src=$worker_token_file,dst=/run/secrets/cloud_chrome_auth_token,readonly" \
  cloud-chromium-worker:local
curl -fsS http://127.0.0.1:27830/healthz
```

Stop the container gracefully for normal maintenance and give its Chromium
processes time to flush profile state before replacement. Use one worker per
volume, keep the same container hostname when replacing a worker that uses
that volume, and leave its lock inodes in place for runtime fencing.
Chromium associates profile singleton records with the hostname. Publish only
through an authenticated encrypted gateway when a hosted environment is
selected. Provider configuration, cross-host volume fencing and the macOS
client acceptance path are separate gates.
