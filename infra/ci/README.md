# Native viewer login fixture

The isolated Debian guest starts a private Go Dex issuer, loopback-only control
plane, TLS gateway, and remote fixture. The workspace must be checked out at
`~/project`, and the guest browser must be installed as
`/opt/cloud-chromium/chrome`.

On the guest, run:

```sh
bash ~/project/infra/ci/start-native-login-fixture.sh
```

This reserves ports 19443 (Dex), 18443 (HTTPS product and worker gateway),
18888 (remote fixture), and 8787 (loopback control plane) in the guest.
The native browser opens port 49152 on the Mac for its loopback callback. The fixture's private handoff directory is
`~/ci-fixture/native-login`. It contains temporary Dex credentials, public TLS
certificates, and the current Space scope. It also contains private service
logs, profile data, and restart configuration; copy only `client.env`,
`dex/credentials.json`, `dex/issuer.crt`, and `worker.crt` to the Mac client.
Never upload the directory or its contents as CI artifacts.

On the macOS runner, run:

```sh
bash infra/ci/run-macos-native-login.sh \
  /absolute/path/to/chrome \
  "$RUNNER_TEMP/cloud-chromium-guest/ssh-config" \
  linux-worker
```

The client opens three SSH forwards to the guest, starts a temporary native
Chromium profile, signs in through Dex without a pasted token, connects to the
registered viewer, exercises click/text/frame/reload behavior, checks bearer
origin containment, intercepts the native file chooser to upload exact bytes,
and saves a selected remote download with exact bytes. It disconnects and
reconnects, and signs out. It then restarts
the persistent guest control plane, confirms the old product session and old
runtime generation fail, opens the replacement runtime, and confirms the
viewer works again with a fresh session. The client prints no credentials or
session IDs and removes its temporary credential copy on exit. The Mac also
runs the SDK Task CLI and checks owner/guest isolation, scoped worker tokens
and WebSocket revocation against the same Linux worker.

For an already-running HTTPS control origin without the guest restart check,
`tests/integration/native-login-smoke.ts --client-only` can run with the
`CLOUD_CHROME_TEST_*` environment described in `services/auth-server/README.md`.
