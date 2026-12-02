# Native viewer login fixture

The Linux worker starts a private Go Dex issuer, loopback-only control
plane, TLS gateway, and remote fixture. The workspace must be checked out at
`~/project`, and the guest browser must be installed as
`/opt/cloud-chromium/chrome`.

On the guest, run:

```sh
bash ~/project/infra/ci/start-native-login-fixture.sh
```

This reserves ports 19443 (Dex), 18443 (HTTPS product and worker gateway),
18888 (remote fixture), 8787 (control plane), and 8788 (private test observer).
The native browser opens port 49152 on the Mac for its loopback callback. The fixture's private handoff directory is
`~/ci-fixture/native-login`. It contains temporary Dex credentials, public TLS
certificates, and the current Space scope. It also contains private service
logs, profile data, and restart configuration. The Mac workflow copies
`client.env`, `dex/credentials.json`, `dex/issuer.crt`, and `worker.crt` over
pinned SSH. For native profile pairing it also copies `native-bridge.token`
into the temporary Mac fixture directory with mode 0600. The worker uses
the same private configuration for its first launch and after a restart.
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

For a client with two isolated test network paths, set
`CLOUD_CHROME_TEST_NETWORK_SWITCH` to an executable that changes the active
route, disconnects the old transport and returns after the same TLS endpoint
is reachable on the second path. Add `--network-change-check` to the client-only
command. The viewer must discard its previous frame, reconnect to the same Space,
page and runtime with a new WebSocket and stream generation, and deliver trusted
input over the new path. This flag can also run alongside `--restart-checks`.

On Linux, the two-Space client locates native sidebar buttons through AT-SPI. The browser and the helper need the same session bus, Xvfb, XTest, and a Python 3 interpreter with PyGObject and the Atspi 2.0 typelib. With the Dex test environment configured, start the local two-Space check from the repository root:

```sh
dbus-run-session -- bun tests/integration/native-login-smoke.ts --two-space-smoke
```

The test creates its own Xvfb display. The hosted Mac uses the focused window's accessibility tree and Quartz.

### Native Actions worker over WireGuard

Select `worker_network=native-wireguard` in **Mac and Linux fork acceptance** to run the Mac client on Apple Silicon and the packaged Linux worker on a separate Ubuntu Actions runner. Both jobs make outbound WireGuard connections to a temporary relay on the approved Linux host. The relay forwards TCP 2222 between those peers. SSH pins the Ubuntu host key and forwards the issuer, product service and website fixture on loopback. Each runner records its own placement in the resulting artifacts.

On the relay host, create the GitHub environment `cloud-chromium-private-worker` with a custom deployment branch policy limited to the exact branch `main`. Authenticate the GitHub CLI with environment-secret access. Supply `GH_REPO` and `RELAY_IPV4` (the host's externally reachable local IPv4 address, with inbound Docker-published UDP allowed). Run `bash infra/ci/relay/serve.sh` shortly before the acceptance jobs start. Keep the process running through the test. The default lifetime is three hours and `RELAY_SECONDS` sets a shorter or longer lease up to twelve hours. Use one operator host and one active relay per repository.

First dispatch **Native Mac and Linux private network** to verify pinned SSH and TLS discovery of the Go Dex issuer. Then dispatch **Mac and Linux fork acceptance**, selecting successful matching build runs where available. Stop the operator process after the jobs finish. Its exit handler removes the relay and both temporary GitHub environment secrets. Following an unclean host shutdown, remove any expired `MAC_TUNNEL` and `LINUX_TUNNEL` secrets before starting a fresh lease.

For a cold Chromium build, dispatch **Mac and Linux fork acceptance** with `build_only=true`. That run builds and verifies the two packages. When it succeeds, start a fresh relay lease and dispatch the workflow with the build run ID in both artifact inputs, `build_only=false`, and `worker_network=native-wireguard`. The client and worker can then use the full relay lease for product verification. A build-only run skips the two-machine journey.

Both native build jobs use sccache 0.20.1 and Chromium’s supported GN setting
`use_clang_modules=false` for the development packages. With the default
Clang modules, the compiler cache rejected all 356 requests in a Linux probe.
With modules disabled, a fresh build of
`obj/base/base/unsafe_shared_memory_region.o` and its prerequisites issued
576 cacheable compiler requests. Removing the target object and building it
again produced one cache hit and a byte-identical object. These measurements
used the pinned fork’s Clang on the approved Linux machine.

The workflow writes compiler results to a platform-specific GitHub Actions
cache on the public upstream main branch. Other refs use read-only mode.
If a hosted job reaches its time limit, dispatch the build again and compare
its cache statistics. Each job logs them every 15 minutes during compilation.
Toolchain or compiler argument changes, cache eviction and service limits can
cause misses. Dependency sync, generated files, linking, package verification
and native acceptance still run. The workflow retains the repository's existing
storage settings.

The `mac-linux-guest-resources` artifact includes `mac-linux-journeys.tsv` after the Mac runner starts the product journeys. Each completed journey records its UTC start and finish, outer checkout revision, name and process exit status. The Actions log identifies setup or interruption failures that occur before a journey returns.
