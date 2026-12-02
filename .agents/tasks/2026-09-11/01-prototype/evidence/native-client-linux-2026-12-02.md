# Packaged native client on Linux, December 2, 2026

The approved Linux x86_64 host built public outer revision `1f46142` against Chromium `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`. The source patch SHA-256 was `76d6de4e35160a0833fc77f9fd867f4c2e67ebfb18a7055ed05d067adfcdcb33`. The reconciled tracked Git tree in the isolated build was `4b39372a9d2fd718a2b4180421ab1031779aeace`.

| Command or check | Expected | Actual |
| --- | --- | --- |
| `gn gen out/WP07-R1-Coherent`, then `siso ninja -C out/WP07-R1-Coherent chrome` and `browser_tests` | Generate and link both native targets | All exited 0 |
| `infra/worker-image/stage-fork-browser.py` with `--strip-debug`, then `sha256sum --quiet -c SHA256SUMS && ./chrome --version` in the bundle | Verify the staged runtime | Both exited 0. Chromium 155.0.8052.0, 5,296 runtime files, 555 stripped |
| Focused Linux in-process sidebar tests | Restore per-Space appearance, enable vertical navigation and reopen a local Space | PRE and restart restoration and vertical navigation passed. Create/reopen advanced past active-tab selection and crashed in ShortcutsDatabase initialization with a locked database. The suite exited 1. The log also reported a new-tab load for the incorrect profile type |
| `bun tests/integration/native-login-smoke.ts` with private Go Dex, real worker and fork under Xvfb | Native sign-in, trusted input, visible frame p95 at most 1,000 ms, then the remaining viewer journey | Native sign-in passed. First attempt timed out observing a background viewer. After selecting that tab, two attempts recorded all seven trusted inputs and pixel changes. Both exited 1 at the latency threshold |

The original executable SHA-256 was `8f91342e25cf8ba2596250a10082131397ffc4447c91434158ddcae519e50814` and the staged executable SHA-256 was `af32627e92ee972d51281d1933b6b7441580715fffcd63bf354d8a2f0e620030`. The staged repeat used harness revision `ae28104`.

| Viewer measurement, ms | First complete sample set, p50 / p95 | Staged repeat, p50 / p95 |
| --- | --- | --- |
| Dispatch | 166 / 174 | 155 / 172 |
| Worker renderer title | 292 / 773 | 331 / 453 |
| Viewer title | 743 / 1,760 | 767 / 1,356 |
| Visible frame | 845 / 2,361 | 899 / 2,544 |

Mac-to-Linux connectivity previously passed on hosted runners. The matching [paired package build](https://github.com/W3DevTech/cloud-chromium/actions/runs/46787076729) precedes full acceptance.

A subsequent run with the same staged executable kept the latency failure and continued through independent checks. Its seven inputs measured p50/p95 of 791/1,687 ms to visible pixels. The run passed trusted click, typing, scroll, resize, synchronized history, explicit device clipboard copy, clipboard isolation at the worker, exact-byte upload and download, and revocation of the prepared download on document change. Authenticated requests stayed on the pinned origin. Explicit disconnect hid the surface and cleared the selected remote scope. The harness then timed out expecting the network-loss tab title and exited 1. Revision `e1aed50` checks the native viewer's idle title after a user disconnect and retains the distinct disconnected title check for an interrupted connection.

The staged Linux fork ran the full local native viewer journey at harness revision `e1aed50`. The client disconnected and reconnected to the same runtime and product session, signed out and verified server-side revocation, then signed in again and verified revocation when navigating away from the trusted viewer. Input, clipboard, file and pinned-origin checks passed again. The process exited 1 solely because input-to-visible-frame latency was 880/1,884 ms (p50/p95, seven inputs). Gateway interruption and worker-service restart are separate checks in the hosted workflow.

## Conditional tab closure and Linux worker rendering

At outer revision `aac6e26`, with `CLOUD_CHROME_TEST_CHROME_BINARY` set to the staged executable above, `CLOUD_CHROME_TEST_REQUIRE_ATOMIC_MOVE=1 bun test services/control-plane/test/standalone-remote-move-real.test.ts` exited 0 (one test, ten assertions). The CLI used two separate local Chromium processes and a pinned HTTPS destination. It reported the move completed, the source tab disappeared, a spare blank tab remained, and the destination listed the reopened URL. The hosted Mac journey additionally tests distinct source and destination accounts.

On the same host and binary, `xvfb-run -a bun tests/integration/worker-render-modes.ts` exited 0. Both modes delivered 12 distinct images from 12 packets at 800 × 600. Headless startup took 6,367 ms, first frame 282 ms, and steady-state delivery measured 4.11 fps at 380 kbit/s. Headful Xvfb startup took 7,034 ms, first frame 224 ms, and steady-state delivery measured 4.04 fps at 373 kbit/s. These are local Linux measurements.

## Reopen diagnosis

A candidate based on the same Chromium pin moved tab creation to TabListInterface, declared direct GN dependencies and avoided reusing a profile marked pending destruction. Its full Git tree was `7c1de39cc0886ff1b34501deb2bf96229e86fdf7`. On the approved Linux x86_64 build host, `gn gen out/WP07-R1-Coherent --check` exited 0 (36,936 targets), and Siso linked both `chrome` and `browser_tests` with exit 0. Running `testing/xvfb.py out/WP07-R1-Coherent/browser_tests --no-sandbox --test-launcher-jobs=1 --test-launcher-retry-limit=0 --gtest_filter=SpaceSidebarBrowserTest.SidebarCreatesAndReopensPersistentLocalSpace` exited 1. The test still crashed in ShortcutsDatabase initialization with a locked database. This candidate has not passed reopen acceptance.

The same reopen case ran against the identical candidate under Linux syscall tracing. It passed in 73 seconds. In the passing trace the prior Space profile's Shortcuts database descriptor closed before the replacement opened it. The untraced failure above still applies. Timing affects this reproduction.

## Full staged Linux regression

At `33e4438ed8f5e2b241eb40b55b5830b35a17ce5a`, the approved Linux host ran `bash scripts/verify-linux.sh <new-evidence-directory>` with Bun 1.4.2, the checksummed `1f46142` fork executable, a private Go Dex issuer and strict atomic transfer enabled. The script exited 0. TypeScript checking passed. The outer suite passed 222 tests with 21 environment-gated skips. The explicit real-browser suite passed all 34 tests (464 assertions). It covered crash recovery, transfer retry, conditional source closure, and retaining separate fixture accounts in the source and destination. The two real Go Dex suites passed 171 assertions covering membership, independent logout, and denial of a foreign team's Space operations. These suites are separate from the native viewer latency and sidebar reopen tests.

## Native profile, child-window, and automation checks

The Linux browser-tests executable at tree `7c1de39cc0886ff1b34501deb2bf96229e86fdf7` ran under Chromium's X11 test wrapper with `--test-launcher-jobs=1 --test-launcher-retry-limit=0 --gtest_filter=SpaceProfileManagerBrowserTest.*:DevToolsActionExecutorBrowserTest.*:SnapshotRefsBrowserTest.*`. Nine of ten cases passed, counting restart setup. The passing cases covered independent origin storage after process restart and profile unload, a new ownership epoch after profile destruction, invalid Space ID rejection, stable isolated profiles, native accessibility clicks and text entry, navigation and screenshots, and invalidating stale snapshot references.

The suite exited 1. Adopting existing same-profile windows crashed in `TabStrip::Reset()`. The stack traced the reset to a Space creation path explicitly writing the already-enabled vertical-tabs preference. In a separate build at tree `25d361ac9cfc7ff7a2634e5f0c60386933ec9943`, removing that redundant write preserved the vertical-default and explicit-horizontal preference test. The adoption test progressed through that former crash and timed out bringing its child window to the front. That test created a bare window without showing a tab. A further candidate uses Chromium's own blank-tab-and-show helper to exercise adoption and activation of visible windows.

## Local Space create, close and reopen

Candidate `af6cfa228a68bddfa35cf7a16757322c926c4e58` holds a profile reference for the lifetime of a persisted local Space and releases it on Space removal or service shutdown. On the approved Linux host, `gn gen out/WP07-R1-Coherent --check` and both Siso targets (`browser_tests` and `chrome`) exited 0. Staging and checksum verification passed for all 5,296 runtime files. The original Chrome SHA-256 was `1e77556f2533a04e02ed15f1b6f9ed9246a8bf68123929218c73e31695d74dd4`, and the staged executable was `2eb034fd2f8f138da61ea12427482b8cdb1fb19baeeb41693bfc6ead13182b98`.

Under Chromium's X11 wrapper, `SpaceSidebarBrowserTest.SidebarCreatesAndReopensPersistentLocalSpace` passed untraced three times with retries disabled (22.4 s, 30.0 s and 22.6 s). The second invocation used `--gtest_repeat=2` and exited 0. Both activations used the registered local Space, its own visible window and a single selected tab. The combined three-case run also passed the default vertical navigation and explicit horizontal preference checks. It exited 1 because the separate child-adoption test timed out waiting for an activation notification.

The follow-up at tree `178153ad19285790935d203fc82beabae1d48373` exercised the same activation method as the product sidebar and waited for the child window's real active state. The browser test linked successfully and `SpaceProfileManagerBrowserTest.AdoptsProfileWindowsWithoutChangingCanonicalSelection` passed in 52.2 seconds with exit 0. Its assertions covered canonical selection, child adoption, per-window input policy, and cleanup. The only change from the preceding candidate was in the adoption test. Replaying the published patch onto the pinned fork reproduced this exact source tree.

## Combined native suite and viewer latency after the scheduling change

On Linux x86_64 the published native tree at `9e4274d` ran all 14 cases (including restart setup) selected by `SpaceSidebarBrowserTest.*:SpaceProfileManagerBrowserTest.*:DevToolsActionExecutorBrowserTest.*:SnapshotRefsBrowserTest.*` in one invocation of `testing/xvfb.py out/WP07-R1-Coherent/browser_tests`. With one launcher job and retries disabled, all passed and the process exited 0. A separate five-case Linux XTest input suite exited 1. Its browser-chrome routing and sidebar selection cases passed. OS event delivery, two-window physical input routing and capture/popup teardown still require investigation; the 14-case result excludes that suite.

The viewer change at outer revision `ccf41c2` starts a fresh frame sample after accepted input and keeps capture off the queue that serializes Space commands. Before and after capture it verifies that the same runtime is still current. The worker also validates the document, loader and viewport around the screenshot. The two manager regressions drop an outstanding frame when the runtime stops or is replaced. With the staged fork, `bun test services/control-plane/test/{space-runtime-manager,chromium-viewer-frame-scope}.test.ts` passed 20 tests and 78 assertions, including a real Chromium frame stream. TypeScript checking passed.

With Go Dex, private TLS, Xvfb and the staged `9e4274d` application binary (SHA-256 `2eb034fd2f8f138da61ea12427482b8cdb1fb19baeeb41693bfc6ead13182b98`), `bun tests/integration/native-login-smoke.ts` exited 0. Seven trusted input events produced seven visible changes. Dispatch measured 158/189 ms, worker title 191/245 ms, viewer title 308/393 ms and visible frame **684/789 ms** (p50/p95). The 1,000 ms threshold was unchanged. All clipboard, input, file transfer, reconnect and session revocation assertions passed in the same run. Two earlier Linux candidate runs measured 812 and 756 ms p95 on the older native binary. Hosted Mac-to-worker latency is outstanding.

## Authenticated transfer with a headed source

The approved Linux x86_64 host ran `bun tests/integration/local-source-move-smoke.ts` at outer revision `e1caed441148dde6118ea48a8f36dee62b501ed2` with the staged `1f46142` fork. The script SHA-256 was `a9caa631e489137dd4117400798ebd09b7c750ec7a4c52573ca320bcd6c6eb6e`. A headed Xvfb source and a headless worker used separate sandbox-enabled Chromium processes, control planes and profiles on the same host and network namespace. The source signed in with the private Go Dex issuer and connected to the worker over pinned HTTPS.

The full script exited 0. A stale destination epoch was rejected. A completed transfer closed the intended source tab, preserved the spare tab and kept the destination's distinct account. Retrying returned the original receipt and destination tab. Cancelling during an in-flight destination navigation retained the source tab and its account, and the cancellation receipt replayed. An earlier attempt ended before the CLI emitted its authorization URL; its cause was undetermined. A second attempt lost its Xvfb display before browser startup. The passing run used a persistent private display. All temporary services and credential files were cleaned up. The harness now prints the actual client operating system.

## Regression after the latency fix and first-time native pairing

On the same Linux host, `bash scripts/verify-linux.sh <new-evidence-directory>` ran with outer `ccf41c2d8804c2f957b0c73313653f16f0defc56`, the checksummed `9e4274d` application binary, Bun 1.4.2, a private Go Dex issuer, and required atomic transfer. The only modified source during this invocation was the transfer smoke's output label, SHA-256 `aa14ff5cf4539c1843c887d99277a039a22aff7e03daeee710bacf671d906d6e`. TypeScript checking passed. The outer suite passed 226 with 21 gated skips, the real-browser suite passed 38 with 473 assertions, and the two Go Dex suites passed 171 assertions. All four stages exited 0.

A real signed-in native profile creation subsequently reached the product bind endpoint and received HTTP 400. The new Chromium profile sends an empty string for its expected prior channel on first registration. The gateway had validated this as a nonempty string. Using the native request shape reproduced 400 in the gateway test (expected 201). At `176ca64`, `bun test services/control-plane/test/native-control-ack.test.ts` passed nine tests and 104 assertions. Initial registration accepts that empty expectation. Replacing an existing browser instance with an empty prior channel returns HTTP 409 with `LEASE_STALE`; replacement using the correct prior channel still succeeds. The signed-in two-Space journey is a separate acceptance check.

## Two authenticated native profile windows on Linux

On December 2, the approved Linux host ran `bun tests/integration/native-login-smoke.ts --two-space-smoke` with Go Dex, Xvfb, the outer harness at `870f00a`, and the staged Chromium tree `8714af156bb75dba36e457afdb9fac9d8be76ee7` (stripped binary SHA-256 `45f1bdcc41ed05937ba47fa8a4fa38a34d4343f6283aef3e9df1f865bde737f8`). On the previous native tree the authenticated pending-command poll could occupy the loader during the sidebar refresh immediately after a successful bind. The candidate gives the sidebar list its own loader. Native OS sidebar clicks created two windows with distinct persisted profile IDs. Both signed in and reported successful pairing with the expected initial generation and epoch. The full command exited 1 when the harness expected the create button at the same screen coordinate in both windows (125 and 185). Revision `610f41a` removes that coordinate comparison and retains window and profile identity checks. Concurrency, takeover and restart require the rest of the journey to pass.

### Concurrent local control and held command

On the same host and staged binary, the two-Space command reached both initial native lease checks, trusted OS typing in A, authenticated SDK page listing and navigation of B’s ordinary local tab. The fresh B listing reported a higher document generation. A retained both its typed title and OS focus. The run exited 1 waiting for the queued SDK request. Inspection of the actual bridge implementation confirmed that the outer delivery UUID and nested SDK request UUID differ. The corrected gate at `aae0e53` waits for the nested UUID. Its focused Bun test passed 12 assertions and TypeScript checking passed.

With the matching fixture change in an isolated checkout, the same native binary delivered the queued command to the gate. While that response was held, the owner requested takeover. The gateway returned HTTP 503 instead of the expected native ACK and the journey exited 1. The native handler used one HTTP loader for both pending control transitions and command delivery. Stale-command rejection, regrant and browser restart still require evidence after this failure.

On December 2 at 02:39 UTC, the Linux host repeated `bash scripts/verify-linux.sh <evidence-directory>` on the checksummed pair-list binary above, with Bun 1.4.2, outer revision `69961f4`, strict atomic move enabled, and no Dex issuer configured for this invocation. TypeScript, all 226 enabled outer cases and all 38 real-browser cases (473 assertions) exited 0. The updated outer command at `63994b0` also includes the delivery gate regression and passed 227 cases, 1,225 assertions, with 21 gated skips.
