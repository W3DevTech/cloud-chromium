# Linux product sign-in and Task CLI through Secret Service

On December 1, 2026 the approved x86_64 Linux host ran the TypeScript client
from public revision c63898a against the sandboxed Cloud Chromium worker image
sha256:f98223d687b1807b7f085a5356785c07e67f20aab96d8c83c36986d6bf73469a.
A non-root client container used a fresh D-Bus session and unlocked GNOME
Keyring. The fixture started a private Go Dex issuer and HTTPS worker gateway.
All clients trusted the fixture CA.

The sign-in process ran with `--system-store`. The client expected a 400 for a
foreign OAuth state and a 200 for the genuine loopback callback. A separate
Task CLI process looked up the session for the HTTPS origin in Secret Service,
acted on the worker, retained its chosen Task tab and preserved both human
pages. After logout the revoked session received 403. The harness removed its
credential entry.

The host invocation was
`DOCKER_HOST=unix:///var/run/docker.sock bun /tmp/cc-keyring-fixture-smoke.ts cloud-chromium-worker:public-20261201 /tmp/cloud-chromium-oci-seccomp-v1.64.1.json`.
The container acceptance entry point was
`CLOUD_CHROME_TEST_SYSTEM_STORE=1 bun infra/worker-image/product-https-client.ts verify`.
An initial setup attempt used a restrictive umask that made fixture inputs
unreadable inside the non-root container. The rerun fixed fixture permissions
and exited 0 with all five checks passing. [Redacted output](wp05-dex-product-2026-11-30/secret-service-product-task.log).

The hosted Mac workflow runs the same client with Keychain after its native
browser journey. That platform still needs its own successful run.
