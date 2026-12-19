# Native viewer login fixture

The Linux worker starts a private persistent Go Dex operator issuer,
loopback-only control plane, TLS gateway, and remote fixture. The workspace must be checked out at
`~/project`, and the guest browser must be installed as
`/opt/cloud-chromium/CloudChromium`.

On the guest, run:

```sh
bash ~/project/infra/ci/start-native-login-fixture.sh
```

This reserves ports 19443 (Dex), 18443 (HTTPS product and worker gateway),
18888 (remote fixture), 8787 (control plane), and 8788 (private test observer).
The native browser opens port 49152 on the Mac for its loopback callback. The fixture's private handoff directory is
`~/ci-fixture/native-login`. It contains per-run random Dex credentials, public TLS
certificates, and the current Space scope. It also contains private service
logs, profile data, and restart configuration. The Mac workflow copies
`client.env`, `dex/credentials.json`, `dex/issuer.crt`, and `worker.crt` over
pinned SSH. For native profile pairing it also copies `native-bridge.token`
into the temporary Mac fixture directory with mode 0600. The worker uses
the same private configuration for its first launch and after a restart.
Never upload the directory or its contents as CI artifacts.

The operator issuer uses a per-run Docker named volume for Dex's SQLite
database and signing keys. Startup stops and removes any prior fixture at that
fixed private guest path before provisioning fresh credentials and keys. It
then stops and starts Dex once, checks that discovery and signing keys remain
stable, and performs a fresh PKCE login before exposing the client bundle.
Workflow teardown calls `stop-native-login-fixture.sh --remove-state` to stop
the private services and remove only the container and volume recorded by this
fixture's private ownership marker. Starting again at the same path performs
that cleanup first and provisions new random accounts, certificate and
SQLite volume. The standalone
`start-local.sh` default remains the memory-backed fixture issuer used by
connectivity and unit-test flows.

On the macOS runner, run:

```sh
bash infra/ci/run-macos-native-login.sh \
  /absolute/path/to/CloudChromium \
  "$RUNNER_TEMP/cloud-chromium-guest/ssh-config" \
  linux-worker
```

The client opens three loopback SSH forwards to the worker. From a temporary Chromium profile, it signs in with Dex, opens its Cloud Space and exercises trusted input, navigation and text rendering. It selects and cancels native file panels, checks the exact uploaded and saved bytes, and chooses a local download folder. It selects a local tab and the connected cloud tab through the native vertical sidebar. The test verifies session revocation, same-runtime reconnect, gateway interruption and control-plane restart. After the restart it checks that the old product session and runtime generation fail before the viewer receives trusted input on the reopened worker. Separate journeys cover atomic transfer, SDK and OS credential storage, Space drag, and concurrent two-Space control. [Client-only reproduction](../../services/auth-server/README.md).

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

For a live Mac viewer path-change check, also select `network_change_check=true`.
First dispatch **Native Mac and Linux private network**: its pre-package probe
uses the primary and alternate Mac peers, checks the Ubuntu-observed SSH source
on each, and completes pinned TLS issuer discovery plus PKCE against the same
fixture account over both routes. The relay provisions two distinct Mac
WireGuard peers. During the integrated first viewer journey, the client closes
its initial SSH forwards, removes the first tunnel route to the private Ubuntu
peer, brings up the second route, verifies the route's actual utun interface
and a fresh pinned SSH connection, then restores the same loopback TLS forwards.
The existing viewer test must observe disconnect, establish a new WebSocket
and stream generation on the same Space/page/runtime, and deliver trusted input
after reconnect. Both Mac interfaces are removed on test and workflow cleanup;
the relay still provides the same private host and endpoint, so this measures
an overlay route switch rather than failover between physical networks.

For full acceptance, also select `viewer_network_profile_check=true`. This adds
a bandwidth and loss check to the authenticated viewer journey. On the Ubuntu
worker, the test limits outgoing traffic on the WireGuard interface to 1,024
kbit/s, adds 50 ms delay and configures 0.5% packet loss. It checks the traffic
counters while the profile is active and then removes the profile. Use the
original successful package run ID for each platform when dispatching the
[full acceptance command](../../README.md#mac-to-linux-acceptance).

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
checks the source fork revision and the fingerprint of the `chromium/` source folder, build recipe, exact GN arguments,
and the pinned GN, Siso, Clang, Rust, depot_tools, OS and (on macOS) Xcode/SDK
fingerprints before unpacking. The Linux workflow also compares the recorded Ubuntu image version with the
current runner before restore. An image change selects a clean Linux build.
On macOS, the image label is diagnostic and the toolchain checks govern reuse.

When the fork gitlink is unchanged and the `chromium/` source folder has advanced,
the reader builds the Chromium tree of the old and of the current folder with
`scripts/chromium/source-layout.py tree` in a private object store (the fork's own
index and objects are never touched) and computes the difference between the two
trees. It verifies the old checkout against the checkpoint's full source and
toolchain identity, restores the current checkout, and records both source
fingerprints in the job log. A checkpoint made at a commit from before the folder
existed (the single-patch scheme) records no source fingerprint and is never
restored; the same holds for packages and runs found by
`find-main-macos-package.sh`, `macos-build-resume.sh`, the rerun sweep and
`verify-build-inputs.sh`, which compare `chromium/FINGERPRINT` instead of a patch. A different compiler, dependency fingerprint or build
recipe fails verification. The reader allows the recorded legacy reader
versions and the specific addition of the cross-Space drop test to the
required Mac suite. GN and Siso then build the selected current targets.

### GN arguments

The GN arguments of a release build live in one file per platform, `infra/ci/gn-args/linux.gn` and
`infra/ci/gn-args/macos.gn` (`name=value` lines in the format of `args.gn`). Nothing else spells them out.
`infra/ci/gn-args.py PLATFORM` reads a file and prints the arguments on one line (`gn gen --args`,
`chromium-build-checkpoint.py --gn-args`), as lines (`--lines`), or writes `OUTDIR/args.gn` (`--write`);
`--omit NAME` leaves one out (the Makefile omits `cc_wrapper` where `sccache` is not installed).
Readers: `build-linux-fork.sh`, `build-macos-fork.sh`, the checkpoint save steps of
`macos-fork-build.yml` and `mac-linux-acceptance.yml`, the production graph of `macos-cache-warmer.yml`
(and `scripts/chromium/run-macos-cache-warmer.py`, which compares `args.gn` with the file), and
`make gen` for a local build. Release builds have `dcheck_always_on=false` (Chromium turns DCHECKs on for
every non-official build otherwise) and H.264/AAC through `proprietary_codecs=true` and
`ffmpeg_branding="Chrome"`.

The file and its reader are part of each platform's build recipe (`recipe_files` in
`chromium-build-checkpoint.py`), they are compared by `verify-build-inputs.sh`, and a change to one of
them starts `macos-fork-build.yml` on `main`. Changing any argument therefore makes older checkpoints and
packages of that platform unusable, which is right: every compiled object changes.
`python3 infra/ci/test-gn-args.py` checks the files, the readers and that no other script repeats an argument.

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

## Linux VNC usability demo

`infra/ci/vnc/` and `.github/workflows/linux-vnc-demo.yml` run the packaged Linux
fork under a recorded visible desktop with an optional Tailscale-only VNC
session. It is manual (`workflow_dispatch`) and reuses a previous Linux build
artifact. See `infra/ci/vnc/README.md`.
