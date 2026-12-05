# Operator Dex in the hosted Mac-to-Linux fixture

## Result

Integrated the persistent operator-mode Dex provider into the private native
login fixture used by the packaged Mac-to-Linux path. The fixture keeps its
existing `$HOME/ci-fixture/native-login` paths, `client.env` keys, certificate
names, forwarded default ports, and two-account ordering (owner first, agent
second). Each run gets random account names/passwords, a new loopback TLS
certificate, a persistent Dex SQLite volume, and a random gateway container
name. Credentials remain mode 0600 in the private guest fixture and are not
tracked or included in artifacts.

Before publishing `client.env`, fixture startup stops and starts Dex's same
container, verifies discovery and JWKS stability, and performs fresh PKCE
logins for both accounts, comparing their subjects before and after restart.
The existing Mac fixture interface receives the issuer certificate and both
credentials at the same paths. `CLOUD_CHROME_TEST_GATEWAY_CONTAINER` carries
the validated per-run gateway name through `client.env`; the native login
journey uses it for the gateway interruption test. The control-plane restart
helper reads the configured ports and writes an updated `client.env` with the
same gateway identity.

Teardown checks a private fixture ownership marker, stops the exact recorded
services, removes the recorded Dex container and volume, verifies their
absence, and removes only that fixture state directory. Repeated startup runs
that cleanup before provisioning. The hosted worker's cleanup is ordered after
its cloud-isolation, render-mode, and profile-volume checks; the QEMU guest
path cleans up after the Mac journey and before stopping the guest. The
separate connectivity workflow continues using `start-local.sh`'s default
memory-backed fixture mode.

## Linux verification

- Date: 2026-12-05.
- Outer checkout: `/tmp/cloud-chromium-release.hoAgyt/public`.
- Base revision: `3a7399185ee58fd822cd29894f4f903590fe139e`.
- Platform: approved Linux host, isolated private HOME under
  `/data/cc-dec05-hosted-fixture.waiWkC`.
- Staged browser: SHA-256
  `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`.
- Test-only environment used non-default loopback ports 29443, 28443, 28888,
  28787, and 28788 to avoid existing host services, plus
  `CLOUD_CHROME_TEST_NO_SANDBOX=true` because this isolated check ran as root.
  Hosted Linux defaults remain ports 19443, 18443, 18888, 8787, and 8788, with
  sandboxing enabled.
- The actual `start-native-login-fixture.sh` entrypoint exited 0 twice. The
  second invocation re-provisioned the same private path, generated different
  credentials/container/volume, and verified the old container and volume
  were absent.
- Startup's post-restart checks passed for discovery, signing keys, owner
  subject, and agent subject. The 2-account fixture format was checked without
  logging account contents.
- `restart-native-login-control-plane.sh` exited 0 and preserved the custom
  service ports and per-run gateway name.
- A real PKCE login through the configured HTTPS gateway succeeded. The owner
  session could list its authorized Space before and after restarting that
  exact Caddy container. No session contents were logged.
- `bun test ./tests/integration/dex-product-identity.test.ts`: 1 passed, 117
  assertions. `bun test ./packages/identity/test`: 4 passed.
- `bun run typecheck`, `bash -n` on start/stop/control-plane-restart/Mac runner
  scripts, and `git diff --check`: exit 0.
- Fixture teardown exited 0; state directory, Dex container, named volume,
  gateway container, and all test ports were verified absent/free.

One early private run encountered an unmarked scratch directory and correctly
refused to remove it. I verified the directory was created by this isolated
test, checked that no Docker resource was mounted from it, and cleared its
matching browser profile before proceeding with a fresh marked state. A
separate control-plane restart attempt made after its background process had
been torn down by the local command harness reported a stale PID; running the
actual provision and restart in one managed fixture session passed.

This verifies the Linux provisioning and transport path, including the actual
gateway restart contract. It does not claim a new hosted Mac Actions run; the
existing Mac workflow consumes the unchanged fixture paths and defaults.

## Changed source digests

```text
infra/ci/start-native-login-fixture.sh  ab8625aa64fc17cd35e889d0e627b827829198fe938aebc689970cba6b56fd24
infra/ci/stop-native-login-fixture.sh   f4e636d1e04df821abe1e2f1a353e4270f1ccb53f45c942daba13242a1548332
infra/ci/restart-native-login-control-plane.sh  9da30e69c10ebc77736be5ed14cb612f71d32dad1b811fd3e37103cea2b18f81
services/auth-server/fixture-owner.ts  9cfe3be4e82963540c497d3e80019df7a50989bb60bb4b74573473545c91f88f
tests/integration/native-login-smoke.ts  6d2a5bd773a6bb8f6d24a6ae65b5c12711105942a1b886e643a8573f168b9716
.github/workflows/mac-linux-acceptance.yml  f5d6e3da83e8c5b6edf223019bb289177aafc6753a260fd51d913e28113cdec1
.github/workflows/native-worker-network.yml  21f97e24addeded635dd24c1bdbaae160b1529593af01c5e7c6dbe68f08d55a8
```

## Hosted Mac acceptance of the prototype identity provider

On December 5, run [47453817694](https://github.com/W3DevTech/cloud-chromium/actions/runs/47453817694) executed at outer revision `a4fc88c74dca9f9a0180525c63e570a805801906` with `product_probe=true` and `runner=macos-26`. The hosted Ubuntu operator issuer and hosted Mac product jobs both exited 0. The Mac used pinned SSH and trusted issuer TLS. S256 PKCE on the primary and alternate WireGuard routes authenticated the same Ubuntu account. The separate product client exercised macOS Keychain and logout. Logging out revoked the product session, closed the live viewer and invalidated the worker credential and unused viewer ticket. Fixture cleanup passed and GitHub reported zero remaining temporary tunnel secrets. The approved Linux machine retrieved the job logs and computed SHA-256 `3635b562b5f12e1645e4e6225895c7b2745c514f7713d9fe393e8453a0506553` (Mac) and `139f09a660877b0464a1fa557f7cd6b42341823866c5a38447fc35eacf971512` (Ubuntu). [Mac product job](https://github.com/W3DevTech/cloud-chromium/actions/runs/47453817694/job/145462095127) · [Ubuntu issuer job](https://github.com/W3DevTech/cloud-chromium/actions/runs/47453817694/job/145462095171).

**I1 passed for the selected prototype provider.** The project provisions the pinned Go Dex server with persistent signing material, an exact loopback callback, S256 PKCE and a public client without a client secret. The registered native Linux viewer signed in and explicitly signed out against that operator configuration. The packaged Mac viewer previously completed browser sign-in, state-checked callback and logout against Go Dex. The independent hosted operator probe above used the Mac product client and an installed Ubuntu browser. On the approved Linux machine, `bun test ./packages/identity/test` at revision `a4fc88c` passed four tests and 71 assertions, exit 0. The checks include rejection of invalid state, redirect, signature, nonce, issuer, audience and expiry. The remaining V1 package run covers all signed-in journeys together. Production hosting and staff account administration remain open decisions. [Native operator run](I1-dex-operator-2026-12-05.md) · [Packaged Mac browser run](hosted-mac-linux-2026-12-04.md#fourth-full-run).
