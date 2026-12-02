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

First dispatch **Native Mac and Linux private network** to verify pinned SSH, TLS issuer discovery and PKCE sign-in to the same fixture account on both hosts. Then dispatch **Mac and Linux fork acceptance**, selecting successful matching build runs where available. Stop the operator process after the jobs finish. Its exit handler removes the relay and both temporary GitHub environment secrets. Following an unclean host shutdown, remove any expired `MAC_TUNNEL` and `LINUX_TUNNEL` secrets before starting a fresh lease.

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
Each job logs aggregate cache statistics every 15 minutes during compilation.
Toolchain or compiler argument changes, cache eviction and service limits can
cause misses. Dependency sync, generated files, linking, package verification
and native acceptance still run.

If a native build does not finish, it attempts to save a one-day, bounded
`in_progress` Siso checkpoint artifact. Each job records its start time before
checkout and computes one absolute build deadline from that timestamp: five
hours into the six-hour job, leaving one hour for checkpoint creation and
upload. A small supervisor sends SIGINT to the entire build process group at
that deadline, waits up to two minutes, then uses bounded TERM/KILL fallbacks.
It writes a sanitized incomplete marker before returning failure. Linux's
budget includes browser packaging. Mac Chrome and browser_tests share the same
deadline, so a quickly resumed Chrome build leaves its unused time for the test
binary and tests. The Mac app artifact upload is capped at 15 minutes; the
checkpoint artifact upload at 35 minutes. On a new dispatch from
`main`, supply that failed run's ID as `linux_checkpoint_run_id` or
`mac_checkpoint_run_id`; do not also select the completed-package run ID for the
same platform. The restore check accepts only an unexpired checkpoint artifact
from a failed `workflow_dispatch` run on this repository's `main` branch. It
checks the source fork revision and patch, build recipe, exact GN arguments,
and the pinned GN, Siso, Clang, Rust, depot_tools, OS and (on macOS) Xcode/SDK
fingerprints before unpacking. The runner image label is recorded for diagnosis
but is not itself a compatibility key.

The archive contains only Chromium's `out/CloudWorker` or `out/CloudChrome`
directory, is streamed to a compressed tar archive, and is capped at 8 GiB
compressed and 50 GiB expanded. The manifest binds the archive SHA-256 and size
to the failed run. Restore checks paths and links, requires Siso's dependency
state and the Ninja log, reruns `gn gen`, then asks Siso for its saved file
digests and nanosecond timestamps. It restores an old timestamp only when the
current file content still matches Siso's recorded digest; changed files remain
newer and rebuild normally. This preserves a fresh checkout's source tree while
allowing byte-identical build inputs and outputs to reuse their saved state. If
a checkpoint is absent, too large, incomplete, or incompatible, that job fails
closed; start a fresh build. A
checkpoint never counts as a successful package and never skips Linux's current
Go Dex / fork verification or the Mac native acceptance journey. Successful
build artifacts keep their existing retention and verification rules.

The `mac-linux-guest-resources` artifact includes `mac-linux-journeys.tsv` after the Mac runner starts the product journeys. Each completed journey records its UTC start and finish, outer checkout revision, name and process exit status. The Actions log identifies setup or interruption failures that occur before a journey returns.
