# Reusable local Dex operator issuer

## Result

Validated the new `CLOUD_CHROME_AUTH_MODE=operator` path on Linux with Docker,
Bun 1.4.2, and the pinned Dex image. The test used a fresh mode-0700 state
directory under `/data`, a synthetic operator account file held outside that
directory, and a Docker named volume for SQLite data. The published endpoint
was loopback-only (`127.0.0.1`). No account password, OAuth code, bearer, or
JWT is recorded here.

The operator issuer completed PKCE sign-in through the registered native
viewer. After a normal `docker stop` followed by `docker start` of the same
container, the discovery document, JWKS, TLS certificate, and account subject
were byte-identical to their pre-restart values. PKCE sign-in still succeeded
after restart; a wrong password was rejected. Re-running the provisioner on
the existing state path exited 2 with the expected create-once diagnostic.
The fixture's default memory-backed mode also started successfully afterward.

Dex's upstream storage documentation describes SQLite3 as suitable for quick
local setup and warns that its storage includes signing keys and other
sensitive state: [Dex storage configuration](https://dexidp.io/docs/configuration/storage/).
The prototype therefore keeps the named volume and certificate private and
does not present this as a production identity service.

## Source and verification

- Date: 2026-12-05.
- Outer checkout: `/tmp/cloud-chromium-release.hoAgyt/public`.
- Base revision: `d2dd687f24a66259c1af8df9befddd709fd71947`.
- `services/auth-server/start-local.sh` SHA-256:
  `40ad71076da84081e0b43b4d09e4c00c6de56e395140eeb4fa9c37524a69b9ea`.
- `services/auth-server/README.md` SHA-256:
  `c54133fbdc9e30f60dd5c82ce15723ebf2026f6841c8ae4305f888a90344cf4a`.
- `bash -n services/auth-server/start-local.sh`: exit 0.
- `bun run typecheck`: exit 0.
- `bun test ./packages/identity/test`: 4 passed, 0 failed.
- `bun test ./tests/integration/dex-product-identity.test.ts`: 1 passed,
  117 assertions, exit 0. This used staged Chrome SHA-256
  `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`.
- `git diff --check`: exit 0.
- Default fixture mode: successful startup, then disposable container stopped.
- Registered native viewer smoke: exit 0. It verified sign-in, explicit
  sign-out, origin pinning, input/viewer synchronization, file selection and
  download, and lease/takeover behavior. This is supplementary integration
  evidence from a staged fork binary, not a build of this outer diff.

Private run artifacts are under
`/data/cc-dec05-dex-operator-good-1796427637/`; credentials and generated
issuer material remain there and were not copied into this repository.

An initial integration invocation used a stale bundle path and failed before
Chrome launch; the corrected run above used the actual staged bundle and
passed. The attempted removal of the named volume while its stopped container
still referenced it was rejected by Docker; starting the container again
preserved the issuer state. This confirms callers should use `docker stop` /
`docker start` for ordinary restarts and explicitly remove the container
before intentionally deleting its volume.
