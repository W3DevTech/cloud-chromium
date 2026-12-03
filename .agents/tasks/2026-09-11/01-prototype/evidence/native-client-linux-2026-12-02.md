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

The next Linux candidate (Chromium tree `0c87c66c0b191b0c4b79bb62c549d6d680a8d483`) compiled and passed the staged runtime checksum manifest. It keeps command-delivery polling on a separate loader so native control polling can acknowledge takeover while a command is held. The same signed-in two-Space smoke passed the native ACK, advancing B's epoch and returning control to the human. Releasing the held command returned a failed stale-lease receipt. A separate command from the former agent returned a failed `NOT_AUTHORIZED` receipt. The full invocation exited 1 because the harness expected `LEASE_STALE` for that second command. The new assertion checks the exact `NOT_AUTHORIZED` outcome that `LeaseService.evaluateAuthorized` specifies for a principal who no longer holds the lease. Subsequent site-effect checks, explicit regrant and browser restart require another run.

### Private gateway interruption from a separate Linux client network namespace

On December 2 the Linux x86_64 client ran `bun tests/integration/native-login-smoke.ts --client-only --restart-checks` over the private SSH connection to its fixture worker, with the checksummed `9e4274d` fork executable (SHA-256 `2eb034fd2f8f138da61ea12427482b8cdb1fb19baeeb41693bfc6ead13182b98`). A trusted click on the original paste target hit the viewer's input controls. Moving the fixture target to mid-viewport let the native clipboard and file checks proceed. The TLS gateway was restarted with the viewer connected. The viewer showed the disconnection, established a fresh WebSocket, and restored the original Space, page and runtime in **695 ms** after the user requested reconnect. Explicit sign-out then revoked the old product session. After the control-plane restart the fresh-login check timed out, so the complete command failed. The private run log's SHA-256 is `2e1d959629d5421e6ad395d0bf608f0b105f1494904c3ed089098c8fcb5aeb02`. The updated harness centers the paste target and follows the newly opened Dex tab for each later sign-in. Service-restart and hosted Mac acceptance remain open.

### Regrant after a fenced native navigation

On the December 2 Linux rerun with the checksummed `66d7d25` fork tree and corrected direct-denial assertion, neither the queued nor the later denied navigation reached the fixture website, and the ordinary B tab retained its previous document. The owner successfully regranted control through the native ACK. The first SDK page listing under the new lease failed. A diagnostic repeat recorded the failed receipt code `DEADLINE_EXCEEDED`. Both two-Space invocations exited 1 before the AX and restart checks. The gateway rejects a result from a superseded lease with HTTP 409. Inspection found the native result sender kept retrying that terminal rejection, preventing it from fetching the new holder's command.

On the staged `552b74f97a4cd0d100d57f9272c9fe453fd2cdd7` native tree (binary SHA-256 `a7c46d048976cadbfd26712181e8c95892a9c42090d19382732f0efc584f41fb`), the same Linux two-Space smoke passed the post-regrant page listing. An SDK accessibility query matched B’s current page marker, tab and document generation while A kept OS focus. The command exited 1 during the subsequent browser-only restart, waiting for the relaunched process to publish its diagnostic port.

### Linux native input suite

With Xvfb and Openbox, the Linux host built `browser_tests`, compiled the XTest helper and ran `browser_tests --no-sandbox --test-launcher-jobs=1 --test-launcher-retry-limit=0 --test-launcher-timeout=110 --gtest_filter='SpaceInputEventHandlerBrowserTest.*'`. The final five cases all passed, including OS-dispatched input gated in B and available in A. The suite waited for visible attached renderer views, checked the targeted X11 window and propagated the XTest helper’s actual exit result. An earlier run timed out on a detached new-tab view. The isolated final build used test blob `cde3c05c51f571c7103274c876d886281c552f1d`, browser test binary SHA-256 `f6cd3d362e8527cde772afa4a6034384d5c4f1f30ca2ee5326e7cbc7fa385fb1` and helper SHA-256 `ad0d8a2b5922919e22be9273e9dd3fcc2a9e0b23a0a894006acc24e27ffad10f`. Build and test exited 0. [Runner results](native-input-linux/2026-12-02-results.json).

### Browser restart with persisted local Spaces

On the approved Linux host, the `552b74f9` staged fork started and closed twice on an isolated Xvfb display with the same initially empty user-data directory. Both launches published the browser diagnostic port and both orderly exits returned 0. With persisted Spaces from the actual signed-in journey, relaunch instead aborted with exit 134. Xvfb was still available. A private profile copy mounted at the same path in a separate network and mount namespace reproduced the crash with the worker disconnected. The fatal thread check occurred in `ProfileManager::CreateProfileAsync`. The stack traced profile restoration through the Space service constructor to `GlobalFeatures::Init` during Chrome’s early initialization, before registration of the browser UI thread. The staged browser and its unstripped executable shared build ID `0b46e00dceeee9237c9d3a9258f8846eb27794f6`. No profile data is included here.

After moving profile initialization to Chromium’s pre-main-loop startup hook, staged tree `2f4d17f6269d048ebfbfb4b0949b0a4265ffbdd2` (Linux binary SHA-256 `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`) relaunched with a fresh private copy of that persisted profile, published the diagnostic port, showed the Chromium profile picker and exited 0 on orderly close. A diagnostic that required an ordinary viewer tab timed out because the picker exposes a browser UI target. The real authenticated journey independently reached the same state after completing takeover, regrant and accessibility checks. Profile selection, Space reopening and stale-channel rejection after restart are outstanding.

In a combined native run at `629339b`, 18 of 19 executions (including restart setup cases) passed. The one failure was `ConcurrentSpacesKeepCapturePopupAndTeardownScoped`: its test attempted to set innerHTML on Chromium’s new-tab page, which enforced Trusted Types. The test now explicitly navigates both Spaces to ordinary fixture documents before capturing, opening the popup and checking teardown. The combined command uses the four sidebar/profile/automation groups plus all five X11 input cases, a single test job and zero retries.

### Regression on the deferred-restoration build

On December 2, the approved Linux x86_64 host compiled the public `8618728` native release tree `8fc847f22571253979820f7135661e78dafb3beb`. Its unstripped application executable was byte-identical to the staged profile-startup candidate's unstripped executable (SHA-256 `093f72fe287fafd3bb9a9c24ab63df14ec179b2c9819f1ce7a919263f6e63d48`). The staged application reports Chromium 155.0.8052.0 and has stripped executable SHA-256 `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`.

At outer revision `008683a`, Bun 1.4.2 ran `bun test tests/integration/dex-product-identity.test.ts tests/integration/dex-cross-team-space-authorization.test.ts` with that staged browser and a private, live Go Dex issuer. The tests ran in the issuer’s network namespace so their real loopback login callback was available independently of the concurrent native browser smoke. With strict atomic transfer enabled, both tests passed all 171 assertions and exited 0. TypeScript checking and all 227 enabled outer tests also passed, with 1,225 assertions and 21 gated skips.

The Mac workflow’s rendered-page verifier now checks the navy background and visible white heading. The same check passed on an actual 800 × 600 Linux fork render (PNG SHA-256 `3d87d98d117bb9331b2e5f6510074a5cac5764636e6460b0a2e836c1fc07c261`) and rejected solid white and solid navy controls. The Mac build must produce and verify its own image.

The combined Linux native suite on release tree `8fc847f22571253979820f7135661e78dafb3beb` passed **19 of 19 executions** in 530 seconds with one launcher job, zero retries and exit 0. Seventeen main results appear in Chromium’s JSON summary. Both `PRE_` restart setup cases also reported success in the launcher log. The capture, popup and teardown case that failed on the previous tree passed. Browser test executable SHA-256 `bbbd9f818ce9d704f7d286d9b18278982797f82278772437d88f3f9c75a390d8`, XTest helper SHA-256 `431438788a5ea4358c9b1fc4245a434c30fdfd7a94613afbe94a4f2cc6e4b90f`. [Per-case results](native-input-linux/2026-12-02-combined.json).

With Xvfb and Openbox running, the command was:

```sh
CLOUD_CHROME_XTEST_HELPER="$helper" "$output/browser_tests" --no-sandbox \
  --test-launcher-jobs=1 --test-launcher-retry-limit=0 --test-launcher-timeout=110 \
  '--gtest_filter=SpaceInputEventHandlerBrowserTest.*:SpaceSidebarBrowserTest.*:SpaceProfileManagerBrowserTest.*:DevToolsActionExecutorBrowserTest.*:SnapshotRefsBrowserTest.*' \
  --test-launcher-summary-output="$evidence/suite.json"
```

In the full authenticated two-Space smoke on the same staged app, the restarted process exposed Chromium’s profile picker. After its list loaded, the harness located exactly one card for the original shell profile, clicked its visible button and verified that a normal browser page opened. The test stopped during the next step: clicking the expected sidebar row did not reopen the first persisted Space within the timeout. The command exited 1 before post-restart reauthentication and old-channel rejection.

The `scripts/verify-linux.sh` run on outer `008683a` with that checksummed application and strict atomic move enabled finished with exit 0. Its real-browser stage passed all 38 tests (473 assertions), including scoped viewer frames and files, SDK/CLI Task attachment, tab transfer, and recovery after killing the runtime process. The private Dex suites reported above ran separately in the isolated callback namespace.

During native client recovery on December 2, the Linux client signed in again after the worker control-plane restart and submitted a viewer request for the previous runtime generation. The worker withheld the ticket and returned a failed receipt with HTTP 200. The expected HTTP status was 409. On outer revision `f2e66cc`, an endpoint regression reproduced the mismatch. With the accompanying endpoint change, `bun test services/control-plane/test/http-command-endpoint.test.ts` passed all 10 tests (67 assertions), including stale generation and epoch requests. TypeScript checking passed.

With the staged release-tree Linux browser and strict atomic move enabled, `bun test services/control-plane/test/standalone-crash-recovery.test.ts` passed after an actual SIGKILL and profile reopen (37 assertions, 43 seconds, exit 0). That test now checks HTTP 409 for the stale viewer session request. The complete native viewer recovery journey and the hosted Mac run are tracked separately.

### Accessible Space window activation after process restart

On December 2, the approved Linux host ran the staged fork from release tree `8fc847f22571253979820f7135661e78dafb3beb` with Xvfb, Openbox and a private D-Bus session. An initial AT-SPI scan with `ACCESSIBILITY_ENABLED=1` found four browser nodes and no Create button (exit 1). With Chromium launched using `--force-renderer-accessibility`, the native Create local Space button appeared as a 240 × 28 push button. The probe located it by name and clicked its center with the repository's XTest driver.

The catalog acquired one Space. After terminating the browser and relaunching the same user-data directory with `--profile-directory=Default`, the probe located the persisted Space button by its accessible name and clicked it. The OS switched focus to another window. Using the native omnibox in that window, the probe opened `chrome://version/` and verified that the focused document's canonical profile path exactly matched `CloudSpace-` plus the uppercase SHA-256 of the persisted Space ID. The catalog stayed identical. Exit 0. This isolated check used an unsigned-in profile and explicitly selected the original shell profile on launch. The signed-in two-Space journey exercises the real profile picker separately.

### Trusted viewer input after a worker service restart

On December 2, a focused cold-restart segment on the approved Linux host used a separate private client network, SSH forwarding, a checksummed Linux fork package and real Go Dex sign-in. Both client and worker used Chrome SHA-256 `2eb034fd2f8f138da61ea12427482b8cdb1fb19baeeb41693bfc6ead13182b98`, with package manifest SHA-256 `5243b482557026cbcbb014036a722c019166874597a1bed7a7f5457645069cc3`. This was an earlier fork build. Repeating the combined journey with the release candidate is pending. The previous product session was invalid. A native viewer request using the previous runtime generation received HTTP 409 with `RUNTIME_REPLACED` and no ticket. A fresh product session reopened the Space. The client disconnected the old viewer and reattached with the current lease and generation. Clicking the center of the remote viewport delivered a trusted pointer event to the worker's input field. The page reported focus and the viewer displayed the changed title. The focused run exited 0. The full hosted acceptance script now checks for that input after reattachment.

This isolated run skipped the warm interaction and file-transfer stages. An earlier combined Linux run against a previously used fixture timed out waiting for the initial trusted click, before reaching cold restart. The worker received a page load and no pointer or focus events in that attempt. The combined run on a newly provisioned worker and the hosted Mac journey remain open.

### Dragging and restoring the native sidebar in a Space window

On December 2, the approved Linux machine ran the staged application built from release tree `8fc847f22571253979820f7135661e78dafb3beb`. A process-restart check used the same private Xvfb, Openbox, D-Bus and AT-SPI configuration as the window activation check above. The probe selected a persisted Space by its visible button in the shell. In the active Space window it located the visible `Vertical Tab Strip Resize Handle (Draggable)` slider, held the left mouse button with XTest, and dragged it horizontally. An 84-pixel drag increased the width of the accessible Space navigation landmark from 240 to 324 pixels. Clicking the native Collapse tabs button reduced it to 56 pixels.

After terminating and restarting Chromium, the shell's sidebar measured 240 pixels. Selecting the persisted Space reopened its window with the sidebar still collapsed at 56 pixels. Clicking Expand tabs restored the Space's 324-pixel width. Exit 0. A separate drag in the opposite direction and restart also passed. The first attempt sampled dimensions during the collapse animation and exited 1. The passing checks waited for the compact landmark and its settled dimensions. This covered one unauthenticated Space and its separate shell on Linux.

The authenticated two-Space Linux run subsequently selected both persisted entries using accessibility bounds on the native sidebar. The catalog stayed unchanged. A completed reauthentication and pairing. B signed in, then the harness timed out waiting for B's product Space in the pairing selector. Rejection of stale authority and explicit regrant after restart have yet to pass in the same run.

The checked-in Linux lookup helper also passed a separate process-restart check on the release candidate with bare Xvfb and a private D-Bus session. It located Create local Space by name, then located the persisted Space button in the active shell window after restart. A trusted click activated the correct profile, as verified through the focused browser's reported on-disk profile path. Exit 0.

### Chromium tab dragging across ordinary profile windows

The staged release candidate (Chrome SHA-256 `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`) ran with Xvfb at 1680 × 1050 and Openbox on December 2. Two ordinary profiles, Default and Profile 1, opened distinct windows and synthetic local documents. XTest dragged a second tab from the first profile toward the second profile's tab strip. Chromium detached the source tab into a new window belonging to the first profile. The source document, target ID and browser context stayed the same. The destination tab and its context stayed unchanged. No confirmation or URL-reopen flow appeared.

A same-profile control drag reversed the order of two tabs, preserving both target IDs, their browser context and their window. Clicking either row selected the corresponding document, which then reported focus. These results establish Chromium's behavior for ordinary profiles. An equivalent gesture between product-created Spaces requires separate verification.

### Automatic reattachment and renewed agent control

On December 2, the authenticated Linux restart journey observed B's native binding rotate after fresh owner sign-in. Its native instance and channel changed, the runtime generation advanced and the on-disk Space ID stayed the same. The authenticated product service reported a human owner lease. The old channel and the previous agent command were denied. After an explicit regrant, the agent listed the pages, observed B's current page through accessibility and received an applied receipt for its next navigation. The run timed out while checking the title on that final destination.

A direct HTTP request confirmed that the test server returned 404 for `/after-browser-restart`. The repaired fixture returns HTTP 200 with the expected title and page marker. TypeScript checking passed. The full browser run with the repaired destination is tracked separately.

### Complete authenticated Linux two-Space run

On December 2, the approved Linux machine completed the authenticated two-Space journey with Chromium SHA-256 `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`. The repaired destination and automatic reattachment checks are published at outer revision `e51c552`. The passing test ran in the agent’s isolated checkout with its AT-SPI helper and a private D-Bus session. The public harness has a separately verified active-window lookup. With the private Dex test environment configured, the command was `dbus-run-session -- env ACCESSIBILITY_ENABLED=1 bun tests/integration/native-login-smoke.ts --two-space-smoke`. Exit 0.

The same invocation verified two browser-created local profiles, isolated accounts, trusted OS input in A, SDK navigation in B, and focus continuity. Native takeover fenced B’s queued navigation and a direct stale command without navigating. After a real browser process restart, both persisted profiles reopened through their named sidebar buttons. Memberships and profile cookies survived. Reauthentication rotated the native binding, the old channel and agent were denied, and B returned to a human owner lease. The owner explicitly regranted control. The agent obtained a fresh accessibility observation and navigated B to the repaired destination, where the actual browser reported the expected title. The hosted Mac needs its own result.

### Viewer input at compact worker viewport sizes

On December 2, the release-candidate viewer's initial trusted click reached the worker's download anchor, then the fixture reloaded. The viewer had received a visible frame. Worker instrumentation reported a trusted pointer and click on the anchor. The run timed out waiting for the text input to gain focus and exited 1.

A separate real layout check rendered the acceptance fixture in the release-candidate Linux browser at 469 × 303 and 484 × 303. At both sizes, the primary input point and the paste-field point hit the download anchor. At 800 × 600 and 1025 × 753 the same points hit their intended targets. Constraining the fixture's paste field and download link widths kept the three hit targets distinct. After the change, Chromium's hit testing identified the primary text field, paste field and download link at their respective test coordinates at all four sizes. Exit 0. The combined viewer journey requires its own rerun with the corrected fixture.

A clean checkout of the public revision `e51c552` repeated the full authenticated two-Space test using the checked-in X11 accessible-button helper. All three groups passed on the same staged browser. Exit 0, with empty sanitized stderr. [Command, revision, binary fingerprint and results](native-input-linux/2026-12-02-authenticated-restart.json).

### Dragging a tab between two product-created local Spaces

Two named Spaces created through the native sidebar opened distinct HTTP fixture documents on the Linux release candidate. An XTest drag from A toward B's tab strip repositioned A's window. Dropping toward B's Space selector also produced no confirmation or URL-reopen flow. Both captures had exactly the same two target IDs before and after the gesture. Each target retained its window, browser context, URL and title. Cross-Space adoption was prevented. The specified explicit reopen or move interaction is still missing.

With the corrected compact fixture served, the separate Linux client then passed trusted click, text, wheel, resize, history, and clipboard isolation. Seven inputs measured p50/p95 of 637/710 ms to visible pixels. The run stopped before upload because no file-chooser event arrived. A post-timeout hit test showed the local file control at the expected point. The harness now brings the viewer forward and waits for the file control to be enabled, visible and under the pointer before clicking. The chooser and the remainder of this combined run still require verification.

### Standalone Linux viewer with foreground file control

On December 2, 2026, a clean public checkout at `eee5b7d` ran `bun tests/integration/native-login-smoke.ts` on Linux x64. The native client and local worker both used browser SHA-256 `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`, with real Dex sign-in and a pinned TLS control-plane origin. The intercepted native chooser delivered the selected file. The worker received the exact bytes and the downloaded file also matched. Trusted pointer, keyboard, scrolling, resize, synchronized history, clipboard isolation, revocation after navigation, warm reconnect and sign-out all passed.

The run exited 1. Seven inputs took 689, 804, 1950, 652, 609, 615 and 704 ms to produce the expected visible frame. Median/p95 was 689/1950 ms against the 1000 ms p95 budget. Dispatch, renderer-title and viewer-title p95 were 180, 302 and 634 ms respectively. The run did not exercise a cross-host tunnel, a visible macOS file dialog or a cold worker restart.

A second run on the same host and binary used the same command with the viewer animation-frame gap diagnostic added in this revision. It again passed the file transfers, input, reconnect and sign-out checks. Visible frame times were 636, 490, 987, 1015, 656, 912 and 679 ms (p50/p95 679/1015 ms, exit 1). The longest gap between consecutive viewer animation callbacks during the 1015 ms sample was 97 ms. The worker title changed at 225 ms and the viewer title changed at 464 ms in that sample. This rules out a single one-second pause in the viewer animation observer for that sample. It does not isolate worker capture, transport or decoding time.

A diagnostic checkout of `a5aa764` repeated the same Linux command, adding only wall-clock start and end timestamps around each capture command to the worker and test log. No capture settings or thresholds changed. In the slowest sample, the worker title changed at 193 ms, viewer title at 523 ms and visible pixels at 2089 ms. A capture started at +39 ms and requested its screenshot before the worker title changed. The next started at +589 ms and exhausted its 750 ms capture deadline without completing the post-screenshot frame and viewport checks. The following capture completed those checks at +2024 ms. The longest viewer animation callback gap for this sample was 93 ms. The journey again passed both file transfers and functional checks, then exited 1 on p95. This trace identifies a discarded capture on the worker during the slow sample. The post-capture document checks protect against sending an image from the wrong document.

Two diagnostic configurations repeated the same standalone native viewer command on December 2 at `0a84b6a` with the same staged browser. Overlapping the worker's existing isolated-world paint wait with its initial frame/viewport checks produced 1042 ms p95, exit 1. In two further runs the unmodified worker code used a browser launcher that added only `--disable-gpu` to the worker binary. Both completed the functional checks. The first recorded 654/877 ms visible p50/p95 and exited 0. The repeat recorded 631/1284 ms and exited 1. Neither adjustment consistently demonstrated the required latency. The production worker configuration remains under evaluation.

A separate-client run observed a resize click reaching a disabled viewer button. The public harness now waits for each viewer control to be enabled, visible and under its intended click point. On the approved Linux host, the public checkout based on `0f3828a` plus this change repeated the standalone command with the normal worker rendering configuration. All functional checks passed, including scroll/resize/history, exact-byte upload/download and logout. Visible times were 477, 681, 966, 816, 757, 758 and 733 ms, p50/p95 757/966 ms. Exit 0. This same-host result does not resolve the higher latency seen in other runs or the separate-client resize observation.

### Reconnect after TLS gateway interruption

On December 2, the approved Linux host used the standalone native viewer command, actual Go Dex and the same release candidate documented above. After a successful viewer connection, the harness restarted only the per-test TLS gateway container. The native browser cleared the visible frame and remote tab title and offered reconnect. Once the gateway returned, the same browser session could still access its product Space. Clicking reconnect established a fresh WebSocket and restored the visible fixture title and original Space/page/runtime identifiers. The first run recovered in 842 ms from the reconnect click, measured 962 ms input-to-pixel p95 and exited 0.

A second run added an explicit assertion that the stream generation shown in the native viewer increased across the outage. This check and the original identity checks passed, with recovery in 573 ms. The full command exited 1 on a separate latency measurement (1024 ms input-to-pixel p95 against 1000 ms). Both runs were based on `91f5af6` plus the standalone gateway restart changes in this revision. These checks cover loss of the TLS connection while the browser runtime stays alive.

The next run from clean public `e3074e7` also restored the same target with a new stream in 931 ms. It completed the functional checks but exited 1 on visible-frame p95 of 1125 ms. On the same approved Linux host and fork binary, `5eff2ca` plus the per-test upload receipt changes in this revision repeated the standalone command. The worker's upload count stayed unchanged through oversized file rejection and incremented exactly once on valid submission. The received bytes matched. The Linux client recovered its original target with a fresh stream in 576 ms. Seven inputs measured 604/833 ms p50/p95. All functional checks passed and the process exited 0. The Mac fork harness also checks for an empty local selection and unchanged worker receipt count after canceling the real panel. It requires the hosted packaged-fork run.

### Worker resize during frame capture

On December 2, the approved Linux host used the same staged browser SHA-256 `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`. A 484 × 303 worker window with a vertical scrollbar reported a 469 × 303 content viewport. When the client stage was already 484 × 303, fitting the worker to it could not produce a new resize event. The public fixture now reports the worker's actual window dimensions after a trusted scroll, changes the client window size if necessary and records the stage dimensions at the trusted resize click.

A two-resize diagnostic based on `f478168` reproduced the matching-size case. One run passed both transitions, including a change to 590 × 369, completed the full journey and exited 0. Another observed a trusted click requesting 590 × 369 but the worker reverted to 484 × 303 and continued reporting 469 × 303 content. The resize assertion failed. On the final public harness the standard single-resize run passed resize, exact-byte file transfers and gateway recovery in 783 ms, then exited 1 on visible-frame p95 of 1124 ms.

A separate headless browser check set the worker viewport to 484 × 303, read back its inner dimensions, sent a viewport screenshot request and immediately sent a resize to 590 × 369 on the same DevTools session. After both successful replies, the page still reported 484 × 303 on all eight iterations. The native `PageHandler::ScreenshotCaptured` callback restores the emulation parameters saved at capture start. A candidate fix keeps a later client resize in force. Linux verification results follow below.

A private client also reported a connected viewer showing pixels while the product's interactive flag was false. A trusted click on that canvas did not reach the worker. The public harness now waits for the current blue fixture frame and the product's interactive flag before the first click and after reload. At `0ef0d56` plus this change, the standalone check passed trusted input, resize, exact-byte transfer and gateway reconnect in 807 ms. Visible-frame p50/p95 was 655/784 ms and the run exited 0. This readiness check preserves the product's document and surface revision fences.

On the approved x86_64 Linux host on December 2, the new native test issued both commands before inspecting the viewport. Using the original release component, the runner reported 484 × 303 instead of 590 × 369 and exited 1. With the corrected component, the same test and all four screencast cadence, repaint and backpressure tests passed with exit 0. Both executions used `testing/xvfb.py out/WP07-R1-Coherent/content_browsertests --no-sandbox --test-launcher-jobs=1 --test-launcher-retry-limit=0` with the selected capture test filter. The independent eight-iteration protocol check on the staged release retained 590 × 369 every time when only its content component was replaced. The fix records the client metrics revision when a capture begins and checks it before restoring the saved viewport.

The public native source tree including the regression is `b6cb1f80eafb05c7ae6dbbb2a284391142348de3` over pin `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`. The locally rebuilt content component has SHA-256 `dfe784487d8e58f5b8903f85b318085fba74bbd7fe4b93853d268df601087b7a`. The test executable has SHA-256 `5c8a6d66fe06486ec6fda14fca81f2fd1e4ef139040af1bdc1e19b896a91d3bc`. The Linux verifier records all five native test results in `capture-results.json`.

The authenticated two-resize diagnostic then ran against the staged app with the corrected component bind-mounted in a private mount namespace. Both trusted clicks produced the requested worker dimensions, first 484 × 303 and then 590 × 369. Exact-byte upload and download passed, and the same Space recovered in 777 ms after gateway reconnect. The overall command exited 1 because the seven visible-frame samples had a p95 of 1103 ms against the 1000 ms target.

The full Linux regression at outer revision `bd930a3` ran `bash scripts/verify-linux.sh "$evidence"` with real Go Dex, strict atomic move, and the same locally rebuilt content component mounted over the staged bundle. The only untracked test source at startup was the standalone WebRTC diagnostic. TypeScript checking passed. The outer suite passed 227 cases, skipped 21 and made 1,231 assertions. All 38 real Chromium cases passed with 473 assertions, and both Go Dex integration cases passed with 171 assertions. All four verification commands and the wrapper exited 0 on December 2. The five native capture cases above ran separately.

## Concurrent OS input and native SDK navigation

On December 2 the Linux X11 client ran `bun tests/integration/native-login-smoke.ts --two-space-smoke` with an isolated profile directory, the private Go Dex issuer and Chromium executable SHA-256 `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`. The two modified tracked fixture files had combined Git diff SHA-256 `6c4c08c459354edc0ce2ce3ea257824a578021e04c1109684f274f871ebbce8b`. The new fixture test had SHA-256 `f3b339c1c0edc45ba324531e556a4271d7bf704a41df0c741ec4ce2db945c26d`.

Expected and observed, exit 0. Space B's fixture received a real SDK-initiated top-level request and held its response. While its receipt was pending, Space A retained foreground window identity and received trusted OS keyboard events. The test read the window identity before and after typing, without refocusing A after dispatch. Releasing the response produced an applied receipt, the expected page title in B, and an advanced document generation for the same SDK page ID. Browser-only restart and subsequent authorized SDK navigation also passed. Private stdout and stderr were retained on the approved machine in `/data/s2-concurrent-preflight-20261202-focus/`.

An earlier passing run brought A forward after dispatching B. Only the corrected run above establishes the foreground-window result. The packaged macOS journey remains open.

## Paired SDK read access and revocation

On December 2, the approved Linux machine ran `bun tests/integration/native-login-smoke.ts --two-space-smoke` with X11, the private Go Dex issuer and the `c0a0df62…a0c8` native binary identified above. Test source was outer `428d5b3` plus Git diff SHA-256 `8cca1e7c13ad892098f06200fc2cf87ec286cf6f5c3c9e9bdb3d02a2a069f852`.

Expected and observed, exit 0. B's agent listed B and obtained accessibility nodes from its ordinary page. Its Space list omitted A and its request to list A's pages returned HTTP 403 `NOT_AUTHORIZED`. SDK page evaluation and a direct raw protocol command returned HTTP 400 `INVALID_ARGUMENT`. After human takeover, the former agent's B snapshot returned a failed `NOT_AUTHORIZED` receipt. The corrected concurrent-input and browser restart checks also passed. Private run logs were retained at `/data/s2-negative-proof-20261202-final/`. An earlier attempt timed out at local profile sign-in. Two subsequent complete runs passed. The matching packaged Mac journey remains outstanding.

After the Mac drag journey and scoped SDK assertions were integrated, `bun run typecheck` passed. On December 2, `bun test ./packages ./services ./apps ./tests` on Linux passed 229 tests with 21 skipped and zero failures (250 tests in 75 files, exit 0). The test sources were those at `c47dc5b`. These outer checks carry no packaged Mac or hosted worker acceptance credit.

## Popup closed during an SDK navigation

On December 2, the approved Linux machine launched the verified `c0a0df62…a0c8` fork. A fixture opened a real popup and withheld a subsequent navigation response. Once the HTTP request arrived, the opener closed its popup while the SDK command was pending. On the prior runtime the receipt missed the test's two-second limit. With the runtime change, the SDK received `REF_STALE` within the limit. The surviving tab kept its original URL and document generation.

With `CLOUD_CHROME_TEST_CHROME_BINARY` set to the verified fork and a short private temporary path, `bun test tests/integration/chromium-popup-dialogs.test.ts services/control-plane/test/chromium-runtime-multitab.test.ts` passed all three tests, exit 0. TypeScript checking passed. The baseline was `d689123`; the fix and regression are in the commit adding this section.

## Worker SDK accessibility snapshots

On December 2, the approved Linux x86_64 machine ran the documented CLI example against the real worker fork (binary SHA-256 `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`). The expected result was the requested page identity and a named button. Against the previous service the CLI exited 0 with a completed status but no value. A first regression attempt also failed to start Chromium with a long Unix socket path. Repeating under a short temporary directory reproduced the missing button assertion.

Against the updated service, the real CLI subprocess returned the page identity and accessible button name. The fixture verified that the other tab, iframe contents, text input value and editable note contents stayed out of both the SDK and CLI output. Checks before and after the renderer read rejected stale authority, and an earlier document generation returned `REF_STALE`. Output is limited to 200 nodes, depth 12 and names of 256 Unicode code points. The worker's main-frame snapshot does not issue clickable references.

The first complete `bash scripts/verify-linux.sh` run passed typechecking, the outer suite, and both Go Dex tests. The browser suite recorded 38 passes and one failure. Its CLI process test adapter discarded the real transport's authority callback, so the snapshot correctly returned `NOT_AUTHORIZED`. The updated adapter forwards the callback. Baseline outer commit `ec9e807`, with SHA-256 `f52f2869d11c6ebfa64e7bd4b79cd8c84a3e4e83facbfdf2b3b3ea3550fd5308` of the binary Git diff for the contract, runtime, integration tests, example and Linux verification script. Private run summaries and red/green logs are under `/data/cc-dec02-incremental.XB5RB1/worker-semantic-snapshot.mITXii/`.

The final `bash scripts/verify-linux.sh "$evidence/verified-linux-final"` run used Bun 1.4.2, the fork binary above, a short private TMPDIR, strict conditional tab closure, and the fixture Dex issuer with its private credentials file and CA. All four checks exited 0. TypeScript checking passed. The outer suite passed 227 cases and skipped 22 environment-dependent cases. The separate real-browser suite passed 39 cases, including the snapshot, documented CLI and subprocess restart. Both Go Dex identity tests passed. Native sidebar browser_tests were outside this invocation.

## Rendering the requested tab while another tab stays selected

On December 2 the Linux x86_64 worker ran the verified `c0a0df62…a0c8` fork and outer service at `99cb0ae`. A separate foreground tab stayed selected while a viewer requested an authenticated tagged JPEG from its background sibling. On the baseline the session returned HTTP 201 and the service reported the target title, but no matching frame arrived within six seconds. The browser test exited 1. Hidden Chromium tabs suspend the animation callbacks that the worker awaited before taking each screenshot.

The worker now captures the addressed background surface directly. Its existing checks still verify the document, loader and viewport around the screenshot. In the regression, a green tab stayed selected while the viewer decoded a red background tab. The viewer navigated its target to a blue page and received blue pixels with a new document generation. The green tab remained selected. After explicitly activating the viewer target, resize, stale input rejection and a fresh click all passed. This reproduces a cause of missing frames independently of the earlier private fixture timeouts.

With `CLOUD_CHROME_TEST_CHROME_BINARY` set to the verified fork and a short private TMPDIR, `bun run typecheck` exited 0. `bun test services/control-plane/test/chromium-viewer-frame-scope.test.ts services/control-plane/test/chromium-viewer-controls-real.test.ts` passed four tests and 54 assertions, exit 0. The runtime and test diff on `99cb0ae` had SHA-256 `4687c6d51a73244ba3e31c881d19d40f5788492efd85213553ca2a7da8eba68f`. Logs are retained under `/data/cc-dec02-incremental.XB5RB1/background-viewer.zssYtH/`.

## Keyboard focus on tabs and the resize handle

On December 2 the approved Linux x86_64 machine launched the verified `c0a0df62…a0c8` fork with a fresh profile and `--force-renderer-accessibility` under Xvfb, Openbox and a disposable D-Bus session. XTest sent native key events while AT-SPI independently read the selected and focused accessibility states. F6 moved focus to the address bar and a second F6 reached the selected tab. Shift+F6 returned to the address bar. Ctrl+Shift+Tab selected the first fixture tab and Ctrl+Tab restored the second tab.

With focus on the tab, successive Tab presses reached Close, New Tab and the vertical strip resize slider. AT-SPI reported the slider focused. Pressing Right left the tablist width at 240 pixels and the slider at x=240, contrary to the expected resize. This check is a partial failure. An earlier attempt to select a focus target directly through AT-SPI returned success without an observed focus change. The logs for native traversal are retained at `/data/cc-v1-sidebar-runtime/c0-focus-traversal-5.log` and `c0-focus-traversal-6.log`. Native keyboard resizing remains open.

## Composed text in the registered viewer

On December 2 the approved Linux x86_64 machine ran `bun tests/integration/native-login-smoke.ts` with Bun 1.4.2, the `c0a0df62…a0c8` native client and worker, a disposable Xvfb display, and the real Go Dex issuer. The test used Chromium's input-method protocol to set provisional text in the local viewer field, cancel it, compose again and commit “日本”. The remote fixture retained its previous value until Send. After Send the remote page reported its original text plus exactly one “日本” through a trusted input event. No provisional text reached the final remote field. This exercises the Chromium composition path; selection from a physical operating-system IME candidate menu remains unverified.

Typechecking and the integrated journey both exited 0 at outer `86ca78b` plus test diff SHA-256 `366fd20a3838bd5ca01df780dd69970fdd77fb5884568e270a15f6aa8a9e547b`. The seven visible-frame input samples measured 724/812 ms p50/p95 before the composition check. The gateway restart reconnected in 785 ms. Explicit sign-out and departure from the trusted viewer revoked the session. Private output is under `/data/cc-dec02-incremental.XB5RB1/ime.rnKTBI/`. The packaged Mac workflow uses this same composition check.

Both arrow directions failed on the focused resize handle at 240 pixels, between the configured 126- and 400-pixel limits. The candidate forwards Left and Right from the focused handle to the existing direction-aware resize handler. Its regression sends native key events, verifies expansion and shrinkage, then checks collapse and restoration. The changed Linux view and test translation units compiled successfully using the observed WP07 compiler commands and private outputs. After merging with the cross-Space drag regression, the combined test translation unit also compiled (exit 0). The complete combined source replays onto the pinned fork as Git tree `a634039efa8084a65f6a0be8be766e17fe969c24`, patch SHA-256 `532f9f98953b9573671c3f06a6378699c3f3283d8973c97bf59fa3f303c917e3`. The linked browser, physical resizing, and full native suites remain to be verified. [Apple Silicon candidate compile](https://github.com/W3DevTech/cloud-chromium/actions/runs/46872782483).

The subsequent full Linux build failed when compiling `tab_drag_controller.cc`. The sole-tab branch qualified the existing free function `GetBrowserViewForContext` as a member of `BrowserView`. The narrower sidebar test compile did not include that translation unit. The compiler exited 1 with 13,069 actions remaining. The corrected drag candidate calls the existing free helper and reuses the already built Linux outputs. Its source tree is `6809be5bc24e247b57b4e87cd837723d2c12a6b6`. Applying the keyboard fix gives combined tree `fca654dddcd514995f97a3e5a181be527f19756d`, patch SHA-256 `9416fe2fdac6377bec7685bc8018d1f601d8255f9c868deebdb42b8d00ba48a3`. Replaying the corrected composite against the pinned fork produced that exact tree. The obsolete Apple Silicon candidate probe was cancelled, and its replacement checks all six affected C++ translation units. [Corrected Apple Silicon compile](https://github.com/W3DevTech/cloud-chromium/actions/runs/46874411545).

### Corrected drag and keyboard source on Apple Silicon

On December 2, the Linux full build of the preceding drag candidate exited 1 after 3 h 46 min. The compiler rejected `BrowserView::GetBrowserViewForContext` in `tab_drag_controller.cc`; this fork declares a free function with that name. The initial Mac preflight was cancelled after the Linux diagnostic. The corrected candidate combines that fix, the Space drop handling and the focused-handle keyboard resize change. It applies to fork `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1` as tree `fca654dddcd514995f97a3e5a181be527f19756d`. The patch SHA-256 is `9416fe2fdac6377bec7685bc8018d1f601d8255f9c868deebdb42b8d00ba48a3`. [Candidate source and workflow](https://github.com/W3DevTech/cloud-chromium/tree/9501f95f6b839fd57cbed48305cafbaeb7fa374c).

GitHub-hosted macOS 26 on Apple Silicon compiled all six selected translation units at outer revision `9501f95f6b839fd57cbed48305cafbaeb7fa374c`, using Xcode 26.6 (17F113) and SDK 26.5. The job applied the patch to an independent Git index, checked the expected tree ID and checked the corresponding working files. It ran `gn gen out/CloudChrome` with the development package arguments, then `autoninja -C out/CloudChrome` on all six object paths. At 12:29:56 UTC, `file` identified each output as a Mach-O 64-bit arm64 object. The job succeeded at 12:31:18 UTC. [Compiler output and exact commands](https://github.com/W3DevTech/cloud-chromium/actions/runs/46874411545/job/143436717353).

| Changed area | Compiled object |
| --- | --- |
| Native tests | `space_sidebar_browsertest.o` |
| Browser window | `browser_view.o` |
| Vertical tab strip | `vertical_tab_strip_region_view.o` |
| Space sidebar | `space_sidebar_host_view.o` |
| Space buttons | `space_selector_view.o` |
| Tab drag | `tab_drag_controller.o` |

On Linux x86_64 the four window, sidebar, selector and drag objects also compiled with private outputs using the corrected source blobs. Of their 437 direct headers, 435 matched the source checkout and the other two were supplied from the candidate tree. Linux also compiled the resize view and merged test as described above. Packaged browser execution, measured keyboard resizing and physical drag with Cancel and Yes remain open.

### Accessible control labels during authenticated takeover

On December 2 the Linux x86_64 fork showed the current owner of B in the sidebar of A's active window throughout a signed-in two-Space journey. The test read B's display name from the persisted Chromium catalog, located its showing AT-SPI push button by exact name, and required the previous holder's label to disappear. After trusted OS typing in A it recorded A's focused X11 window. The same window remained focused at each observation.

| Product action | B's control label in A's window |
| --- | --- |
| Initial signed-in human session | human control |
| Owner delegated B to the agent | agent control |
| Owner took over B with SDK navigation queued | human control |
| Owner explicitly regranted control | agent control |

The integrated check ran from public base `90f74c7` with journey diff SHA-256 `5a0f882edbd0feffdcb9732b0b2829d9081160dbba44037b413f44809f1038b8`. The real Linux executable had SHA-256 `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`. With a fresh browser profile, private Go Dex fixture, Xvfb and session accessibility bus, `dbus-run-session -- bun tests/integration/native-login-smoke.ts --two-space-smoke` exited 0. The run also passed stale command rejection, persisted profiles across browser restart and the next authorized SDK navigation. The local log SHA-256 was `6e7290a36077e2b0c5dd086d33d38cc0c8d4105228d7b57a35cd7814387c5ca3`. TypeScript checking passed. An earlier scratch run without a session D-Bus failed to locate the accessible Create Space button. The packaged Mac journey exercises the same holder transitions through macOS Accessibility.

### Public checkout after the viewer and sidebar changes

On December 2 at 13:17:39 UTC, a fresh public checkout of `be751e0b1b420ca13e3dba7f775b5c9096fa5f1c` ran `bash scripts/verify-linux.sh "$evidence"` on the approved x86_64 Linux machine with Bun 1.4.2, strict atomic move, a private Go Dex fixture and Chromium 155.0.8052.0 (executable SHA-256 `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`). The expected result was exit 0 for each stage. The typecheck passed. The outer suite passed 227 cases, skipped 22 and made 1,231 assertions. The real-browser suite passed all 39 cases with 515 assertions, and the two real Dex cases passed with 171 assertions. All four stages and the wrapper exited 0. The checkout was clean before and after the run. The separate native viewer and sidebar results have their own evidence above.

### Continuous pointer motion during a cross-Space drag

On December 2 the Linux candidate at native tree `6809be5bc24e247b57b4e87cd837723d2c12a6b6` linked `chrome` (SHA-256 `40ead9a4df671e5817fc208c1f0d3759db9c0f1ab128d0d35f11a33b31133808`) and `browser_tests` (`24eed34f7c868653d4c2a2400ee809d2770dd51fa019e7896fc96575d253085a`). The sidebar and input-handler suites passed ten native executions in 285 seconds, including the PRE case and `CrossSpaceDropRequestsUrlReopenWithoutAdoptingTab`. The launcher exited 0 and its JSON summary had SHA-256 `5c900cd6845787e79d542adf6d6d7b0f3ee3923ea34def4134c3475563e912a6`.

A separate XTest run used two registered local Spaces in a fresh profile. Moving the pointer directly from the source tab to the other Space row opened the native confirmation. Cancel preserved the targets. Confirming Yes opened the fixture in the destination browser context and retained the original in its own context. A continuous 35-step gesture from the tab at (143,470) to the row at (110,126) crossed the empty section of the vertical sidebar. The multi-tab source detached the dragged tab into a new window before the pointer reached the destination. That gesture failed its acceptance criterion. Continuous same-window dragging and ordinary detach/reorder need physical retesting on the next candidate.

### Reordering and closing tabs inside a registered Space

On December 2, the approved Linux machine ran `dbus-run-session -- bun tests/integration/native-login-smoke.ts --registered-tab-smoke` with Xvfb, XTest, private Go Dex, and a fresh profile. The public base was `48cbd913719b052b9d1b6c58cb79e37e25ee3567`, the journey patch SHA-256 was `bc9de168de9c044a1e3425f682b6a8d68ba8c86aeb40465a0c243cd659fd560c`, and the packaged Chromium executable SHA-256 was `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`. Expected and observed, the pointer physically reversed two tabs in paired Space A and Ctrl+W closed the disposable tab. A retained its original target and exact URL. B retained its own target, URL, window and profile. Exit 0. The private run log SHA-256 was `9f04bb471e672612dfcbaf80b9cf0794190046be44978ef01c3c1525520ed547`.

Earlier runs exposed a foreground-window issue before Ctrl+T and a race reading the just-paired browser-owned profiles. The passing run brought A forward and waited for both saved bindings. An earlier Linux run that ended after tab reordering was discarded as cross-Space evidence. The hosted Mac cross-Space test requires the native confirmation dialog and both Cancel and Yes.

### Signed-in SDK access after a Space takeover

On December 2 the approved Linux host ran outer revision `3889c13814330f52a5105afb94980611a193dc80` with the packaged fork (executable SHA-256 `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`), fresh local Go Dex issuer, Xvfb, and a private session accessibility bus. `dbus-run-session -- bun tests/integration/native-login-smoke.ts --two-space-smoke` exited 0. After the human took over B, the former agent’s snapshot request returned `NOT_AUTHORIZED`. The two additional requests for page evaluation and raw `Runtime.evaluate` each returned HTTP 400 with `INVALID_ARGUMENT`, as expected for unsupported commands. A retained focus during the concurrent SDK operation in B. After a browser restart the old channel and credential were rejected. A fresh grant enabled observation and navigation. The private log SHA-256 was `92149d738e131c4e41fc0ae09c19a6257fed127a44ee9cb01af55631874d8f2b`.

Earlier setup attempts failed before the new assertions. One lacked the worker's DevToolsActivePort file with a long temporary profile path. A second reached sign-in but failed to connect to the shared accessibility bus. The passing run used a short private TMPDIR and a mode-0700 XDG_RUNTIME_DIR inside it, plus a separate D-Bus session.

### Sidebar gap candidate on Apple Silicon

On December 2 the hosted arm64 compiler checked tree `c926a61dc44b0099c5ea04524cf79929b73df253`. Five of six native translation units compiled. The new sidebar geometry assertion failed in `space_sidebar_browsertest.cc:968` because `views::View` resolved to the product namespace. Exit 1. Qualifying the global type as `::views::View` changed one line. Reapplying the corrected composite patch (SHA-256 `8d7aa93168b526c23c2f1fc7b7e352efac85a035c0a762d85ffc28ab17d74fb1`) to the pinned fork reproduced tree `89cdb5974ab133db014848d359ccde9a24c4d66f`. The new hosted run checks all six objects again. [Compiler failure](https://github.com/W3DevTech/cloud-chromium/actions/runs/46902160386/job/143534434439) · [Corrected compiler run](https://github.com/W3DevTech/cloud-chromium/actions/runs/46919122714).

### Hosted Mac tab closure and accessible keyboard activation

On December 2 the Apple Silicon host ran `bun tests/integration/macos-native-input-smoke.ts` at `4d4855b` against its installed Chrome. Quartz physically reordered the two tabs. Clicking New Tab hid the prior page, then Command+W restored that page in the same window. File open/save cancellation and retry also passed in the independent picker check. The new accessibility check found the named New Tab button and requested focus. Sending a physical Space key did not open a tab. That step exited 1. Earlier attempts found no matching web-content button in the exposed accessibility tree and could not confirm the browser's system-wide focused element after requesting focus on its native control. [Arm64 job](https://github.com/W3DevTech/cloud-chromium/actions/runs/46923901590/job/143612990906).

The pinned Chromium source gives Mac buttons the platform's accessible-only focus behavior. The Views focus manager consults the Mac keyboard-navigation setting before focusing these controls. The next hosted run enables keyboard navigation on the disposable Mac and repeats the physical activation assertion. The packaged Space check separately requires Return on the named destination to activate its already-existing window. [Keyboard-navigation retry](https://github.com/W3DevTech/cloud-chromium/actions/runs/46924238959).

Two earlier arm64 jobs never acquired a runner. An Intel job failed the fixture parent startup before the input step. With more time for the test parent and child to start, both the fixture and actual Chromium SIGKILL recovery checks passed on Intel. The Intel input check later timed out waiting for a trusted click and Return, and its picker check timed out at the trigger. [Arm64 capacity](https://github.com/W3DevTech/cloud-chromium/actions/runs/46912257004) · [Intel recovery and input results](https://github.com/W3DevTech/cloud-chromium/actions/runs/46922417427/job/143607420135).

On the first retry with macOS keyboard navigation enabled, the accessibility focus request still failed to produce a new tab when Space was pressed. Exit 1. The input driver then switched to Chrome’s physical next-pane shortcut (Command+Option+Down) and Tab. It uses macOS Accessibility to identify when the requested button actually has focus before sending the activation key. The Apple Silicon job at `c28485f` ran `bun tests/integration/macos-native-input-smoke.ts` against installed Chrome on December 2. At 16:34:03 UTC, pressing Space on the keyboard-focused New Tab button hid the prior page in the same window, as expected. Quartz drag/drop, tab reorder, Command+W, the profile guard and the independent file picker tests also passed. Job exit 0. Public main includes the verified driver at `457014a`. [Failed focus request](https://github.com/W3DevTech/cloud-chromium/actions/runs/46924238959/job/143614313538) · [Passing physical keyboard run](https://github.com/W3DevTech/cloud-chromium/actions/runs/46925737706/job/143619911173).

The native sidebar test candidate was also updated to check accessibility focusability and the actual focused view. On Mac, Chromium's ordinary buttons default to accessible-only focus, and its in-process browser test fixture already enables full keyboard access. The Create button now receives a native Space key press and release. A separate Space-selection check still sends Return. The new test-only delta yields Chromium tree `33aa46384b19efd017c05d8c3d8734e5d10454cc` on clean patch replay. The composite patch SHA-256 is `2e3e8c35dd0d29a96d7d9f0736efba1cb7d4171f40461688d81e283e132e25a7`. The updated native tests and packaged Space-window journey are pending. [Native compiler run](https://github.com/W3DevTech/cloud-chromium/actions/runs/46927155334).

### Sidebar drag controller and geometry assertion on Apple Silicon

On December 2 at 17:06 UTC, the hosted macOS 26.7.2 job verified native tree `89cdb5974ab133db014848d359ccde9a24c4d66f` and compiled the six selected object targets. The compile step exited 0. The `file` command identified each output as a Mach-O 64-bit arm64 object. They covered the sidebar browser test, browser view, vertical tab strip region, sidebar host, Space selector and tab drag controller. This resolves the earlier compiler error in the geometry assertion. [Compiler job](https://github.com/W3DevTech/cloud-chromium/actions/runs/46919122714/job/143595352103).

Release candidate `41bc432` uses that production code with a further change to the browser test. The test checks accessibility focusability and exercises the Create button through a native Space key. The composite patch SHA-256 is `2e3e8c35dd0d29a96d7d9f0736efba1cb7d4171f40461688d81e283e132e25a7`. Its native result verifier requires the cross-Space drop case on Linux and Mac. On Linux, replaying the verifier against a saved native suite passed. Removing only that case from the saved results caused the verifier to exit 1 and name the missing test. The paired package build uses the original hosted checkpoints and independently checks the patch transition on each platform. [Final test-source compiler job](https://github.com/W3DevTech/cloud-chromium/actions/runs/46927155334) · [Paired package build](https://github.com/W3DevTech/cloud-chromium/actions/runs/46931809572).

On December 2 at 18:10:56 UTC the final compiler probe at outer revision `a660ca2f4c5edc20eccd098d2e1c105c0fe5ac54` finished its compile step with exit 0. The job checked that `git write-tree` matched `33aa46384b19efd017c05d8c3d8734e5d10454cc`, the native tree used by the paired package build. On macOS 26.7.2 with Xcode 26.6 it produced all six Mach-O 64-bit arm64 objects listed above, including the updated keyboard browser test. The browser test still needs to run in the full package job. [Final compile log](https://github.com/W3DevTech/cloud-chromium/actions/runs/46927155334/job/143625055829).

### Space B starts signed out after Space A signs in

On December 2 the approved Linux x86_64 machine ran `dbus-run-session -- bun tests/integration/native-login-smoke.ts --two-space-smoke` at outer revision `33262047df233bb0611ed2bced510dbeb0902023`. It used a fresh Go Dex issuer, an isolated Xvfb display and the staged Chromium executable with SHA-256 `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`. The two registered Spaces had distinct browser-created profiles. After A set its first-party HttpOnly fixture cookie, B opened the same origin's read-only account page. The expected and observed title was `Fixture account none`. B then signed into its own fixture account. Revisiting the account page in each Space returned `Fixture account a` and `Fixture account b` respectively, both before and after the browser restart.

The full signed-in journey exited 0, including native SDK fencing and post-restart navigation. Private run log SHA-256: `9287bf2e312db81f18bf4afa725ca5f8da6cef074447ad95ecc446d49662dff7`. `bun run typecheck` exited 0. The packaged Mac journey uses the same assertion.

### Generated version headers in the Linux sidebar build

The private Linux build of the `41bc432` native patch uses a source overlay on the approved machine. Two ignored version headers generated during Chromium dependency setup were missing from this overlay. The Skia header reports dependency revision `9173baaaac106d448124cef44080da04ae904512`; the restored header matched the synced checkout byte for byte (SHA-256 `470fe67842ac3719fce86a86914bd4aa4227eee9915da019513bb6b26443f980`).

On December 2 at 17:20 UTC the subsequent `siso ninja -C out/WP07-R1-Coherent browser_tests chrome` invocation exited 1 when `gpu_internals_ui.cc` could not include `gpu/config/gpu_lists_version.h`. Failure log SHA-256: `34497a854048baa0d3fb93b1829eec11f5d725f5f87705ab86eca0ec3899cf34`. The pinned `build/util/lastchange.py --source-dir <fork-checkout> --revision-id-only -m GPU_LISTS_VERSION --header gpu/config/gpu_lists_version.h` generated the fork revision `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`. Its SHA-256 `cf6464987f0034469d899841232f95d33ce1ab2accb932b66c28fd679742a6a9` matched the synced checkout. Siso resumed with the same object directory and 24 local jobs. Physical gesture verification awaits the linked executables.

### Final drag-fix Linux build and source verification

On December 2, 2026 UTC, the approved Linux x86_64 machine linked `chrome` at 21:51 and `browser_tests` at 21:52. The pinned Chromium fork was `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`; the public native patch SHA-256 was `2e3e8c35dd0d29a96d7d9f0736efba1cb7d4171f40461688d81e283e132e25a7`. Independently comparing the postimage Git blob ID for each of the 122 files named by that patch with the bytes in the build's overlay and bound Blink tree yielded 122 matches, zero differences. The check covered those patch paths. The local staging tool came from the separate dirty outer checkout at `cbf3fb9667039843586f5af9e36d52fdf9644ebc`.

A previous build attempt encountered a missing generated `gpu/config/gpu_lists_version.h`. After restoring the generated inputs from the pinned source, `siso ninja -quiet -heartbeat_period=30s -local_jobs 24 -remote_jobs 0 -C out/WP07-R1-Coherent browser_tests chrome` finished with exit 0. GN version was `2561 (0625da07ece7)`. The staging command used `infra/worker-image/stage-fork-browser.py` with that output directory, its successful build exit file and a lower bound on the executable timestamp. It exited 0 with 5,296 runtime files (15,143,776,625 source bytes) and zero stripped files. Both the linked and staged executable had SHA-256 `f9c88b81ec971eac61ae9b817f616e573e550f18409c078733b4da9e02566373`. Running the staged `chrome --version` printed Chromium 155.0.8052.0, exit 0.

The bundle's provenance JSON has SHA-256 `109ab32d75c57e9c7d6803ff1579a365efb500f228771cfd57a1ed755fb1bb6f`; the checksum manifest has SHA-256 `e98fbe1464955b71066cd9f9296c3cf70b1774d8231c5a5c36c3c560180343fb`. The two GitHub release package jobs have separate build identities and acceptance requirements.

### Keyboard resize failure on the final drag-fix build

The freshly linked `browser_tests` ran under Xvfb/Openbox on the approved Linux machine at 22:02–22:07 UTC on December 2. The command selected `SpaceSidebarBrowserTest.*:SpaceInputEventHandlerBrowserTest.*` with `--test-launcher-jobs=1 --test-launcher-retry-limit=0`. It ran ten cases including the restart setup. Eight passed, including URL-only cross-Space drop handling, persistent local Space creation/reopening, restart presentation and four per-Space input cases. Google Test skipped `OSDispatchedInputIsGatedPerSpace` because its isolated-X11 helper was missing. The JSON launcher status was `SUCCESS`, but its `result_parts` recorded `type: skip` and the test log confirmed the skip. This native drop-controller check has separate coverage from the continuous physical drag.

`SpaceSidebarBrowserTest.SpaceWindowsUseVerticalTabNavigationByDefault` failed at line 261. After requesting keyboard focus, the native window's focus manager still reported a different view. The following Right key did not expand the sidebar. The suite exited 1 after 303 seconds; summary SHA-256 `fee52a2e165a22c934dfcb4352c4e565881e2e39ee659e85d55e68e810a50655`. The resize area was configured as accessibility-only. Ordinary keyboard focus in Views requires the always-focusable setting. The required correction and its verification remain open for this result.

### Continuous cross-Space pointer drag on Linux

On December 2, 2026, the approved Linux x86-64 host ran the staged Chromium executable with SHA-256 `f9c88b81ec971eac61ae9b817f616e573e550f18409c078733b4da9e02566373`. The test used Xvfb, Openbox and XTest pointer events. Two local Spaces were created in the product sidebar and loaded distinct local fixture pages. With the pointer button held, 35 successive movements spaced 35 ms apart crossed the gap from the source tab chip to the destination Space row before release. Expected outcomes were an explicit confirmation, no destination change on Cancel and a separate reopened URL on Yes. The original source tab should remain intact.

| Gesture | Observed outcome |
| --- | --- |
| Sole-tab source, Cancel | The confirmation appeared and the original source tab and URL survived. In one overlapping-window trial the source moved from (20, 20) to (−18, −340) and stayed there after Cancel. With destination origin (350, 20), the same gesture preserved both window positions. A second replay with the original overlapping geometry, source (20, 20) and destination (30, 30), also preserved both positions. The cause of the one displacement remains unverified. |
| Sole-tab source, Yes | The destination gained a separate tab at the fixture URL. The original tab remained in its source window at (20, 20). |
| Two-tab source, Cancel and Yes | Cancel preserved both source pages and the destination page. Yes added the URL in the destination while retaining both source pages. The source window stayed at (20, 20). |
| Drag to reorder within the source Space | The two visible tab chips exchanged order. No confirmation appeared and the window stayed in place. |
| External drag in an ordinary profile | A sole tab moved its window. With two tabs, dragging the fixture page out created a distinct window and left the other tab in the original window. |

These observations came from a graphical session with explicit pointer input, window bounds and page-target checks. There was no aggregate test exit code. The private evidence includes pointer paths and before/after screenshots. This run covers Linux and uses the build preceding the keyboard-focus fix. The packaged Mac gesture and account-isolation checks remain separate.

### Linux regression on the staged drag-fix fork

On December 2, the approved Linux x86-64 host ran `bash scripts/verify-linux.sh <private-evidence-directory>` from clean outer revision `6525a207081b2b0805931074967ada7d7543542b` with Bun 1.4.2, the private Go Dex issuer and the staged Chromium executable `f9c88b81ec971eac61ae9b817f616e573e550f18409c078733b4da9e02566373`. The process set `CLOUD_CHROME_TEST_REQUIRE_ATOMIC_MOVE=1`. All four enabled stages exited 0, as did the command. The outer suite passed 231 tests with 24 skipped (1,241 assertions). The real-browser suite passed 40 with zero failures (518 assertions). Both Dex suites passed (196 assertions). TypeScript checking passed separately. The optional native C++ suite has its own results below.

The OS-dispatched input case omitted from the earlier combined suite was rerun on the same pre-focus-change native test binary (SHA-256 `15dd28bdd63980ec93d4b24819ab8f909c3ef6442d176662245e10668190a4f9` before and after). Attempts from the staged browser directory failed in renderer startup because that directory lacked the generated test font configuration. Using the original output directory, its generated font configuration, isolated Xvfb and the compiled XTest helper, `browser_tests --no-sandbox --gtest_filter=SpaceInputEventHandlerBrowserTest.OSDispatchedInputIsGatedPerSpace` passed in 38 seconds, exit 0. The Google Test log records one pass and the launcher result has zero skip parts. The separate keyboard resize regression still awaits its rebuilt binary.

### Keyboard-focus correction compiles on Linux

On December 2 at 22:49 UTC, the approved Linux x86-64 host compiled the changed translation unit from public revision `4ac35b1`. The source SHA-256 `afd34919452fb73d43fe0083665f4a58bbeee6685cecb81f45e51e334cedad77` matched both the canonical build tree and the independently replayed Chromium patch. The command came from `ninja -t commands -s obj/chrome/browser/ui/ui/vertical_tab_strip_region_view.o` in the active output directory. Only the object and dependency-file destinations were redirected into a private directory. Clang exited 0 with no diagnostics and emitted an x86-64 ELF object with SHA-256 `896c02aa1ededa1052f1618602495ce92b8fbe9c1d29754f2ef60818fc599593`. The linked browser test must still verify that Right and Left change the sidebar width through ordinary keyboard focus.

## Linked Linux keyboard resize and initial tab selection

On December 3, 2026 the approved Linux x86-64 host finished linking `chrome` and `browser_tests` for native tree `1481b2ab642bcb3296763e8927f687dec594a663`, based on fork `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`. Repeating `siso ninja -local_jobs 16 -remote_jobs 0 -C out/WP07-R1-Coherent chrome browser_tests` exited 0 with no pending steps. The Chrome executable SHA-256 was `82b98f677316be411aaeae87e473809979b0d83571d6ed7649c9f874432405a9`; the browser-test executable was `344665845dd5722021e10ae2ec873935472f100ec100887a5a78d58801403883`.

The Linux Xvfb run used the XTest helper, `--gtest_filter=SpaceSidebarBrowserTest.*:SpaceInputEventHandlerBrowserTest.*`, a single launcher job and retries disabled. The resize control received ordinary focus. Right increased the width, Left reduced it, and Right restored the expected width. The test subsequently created a background tab and failed at `space_sidebar_browsertest.cc:375`: the accessibility tree search found no tab explicitly reporting an unselected state. The remaining keyboard steps for that tab did not run. The test process exited 1. Its JSON summary SHA-256 was `352e9aace5d38e3a69f7f84a5715405b72fa77beafcb8c03c6bcde4e6225a5c9`.

All five Space input cases passed, including OS-dispatched input gating and concurrent Space isolation. The sidebar create/reopen, restart restoration (both phases) and cross-Space drop cases also passed. The launcher reported nine successful executions and one failure including the pre-restart phase. This result verifies keyboard resizing on Linux; the background-tab keyboard case and packaged Mac tests are still open.

On December 3 the source correction removed the equality shortcut in `TabView::SetSelection`. When attached to the widget, a tab reads its model selection and now publishes that value to accessibility even when the initial value is false. Replaying the complete patch on the pinned fork produced native tree `a4085d6ab4f28f4f7498d0cfe536c03c010ee542` (patch SHA-256 `c66afa477edf39326f4fe65513a5cff340b596a85c1912f9ae247d7f348de317`). The original assertion remains in the browser test. Its rerun on this tree is pending.

### Detecting skipped native cases in Chromium launcher summaries

On December 3, 2026 on Linux x86-64, revision `3204a50` tightened the shared sidebar summary verifier and the Linux capture summary verifier. The real pre-focus launcher record for `OSDispatchedInputIsGatedPerSpace` reported `status: SUCCESS` alongside a `skip` result part. To test the verifiers, we placed that recorded outcome under a required case in a control summary, then replaced it with the recorded successful cross-Space drop outcome. Both verifiers exited 1 for the skipped outcome and 0 for the successful outcome. These are parser checks. The original OS input and cross-Space runtime results are reported separately above.

`CLOUD_CHROME_TEST_CHROMIUM_SOURCE=/data/code/cloud-chromium/deps/chromium python3 infra/ci/test-chromium-build-checkpoint.py` passed all four tests, including the real GN/Siso miniature, with exit 0. Comparing the complete committed Mac checkpoint recipe from both `4ac35b1` and `41bc432` with `3204a50` passed the compatibility check. Hosted package verification will require each named sidebar case to execute without a skip.

## Linked Linux candidate with initial tab selection and guarded tab closure

On December 3, 2026 the approved Linux x86-64 host built native tree `a4085d6ab4f28f4f7498d0cfe536c03c010ee542`, corresponding to outer source `acb8ecf5be066d9c629eb2a8243dfc9dd5769896`, Chromium fork `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1` and patch SHA-256 `c66afa477edf39326f4fe65513a5cff340b596a85c1912f9ae247d7f348de317`. A separate mount prevented the initial patch application from updating `Target.pdl`. A private read-only mount of the target Git blob supplied that file. All 22 changed paths then matched the postimages, the other 72 untracked inputs were unchanged, and the reconstructed Git tree matched the expected tree. A first GN launch outside the source root exited 1. Running from the source root fixed the launch.

`gn gen out/WP07-R1-Coherent --check` exited 0 and generated 36,936 targets. Starting at 03:37 UTC, `siso ninja -local_jobs 16 -remote_jobs 0 -C out/WP07-R1-Coherent chrome browser_tests content_browsertests` completed 3,288 steps in 1h10m47s, exit 0. A follow-up dry run completed with zero pending steps. The build-log SHA-256 was `42b331ff2621a5b20da19f6306734eeb5fe392461d0ab65a4447491e471e572e`.

| Linked artifact | SHA-256 |
| --- | --- |
| chrome | `0a62cf9368d7aa08cc61fe887a6139dbeefdd5a655a295ed44605fa8ff1c0c74` |
| browser_tests | `6eb872b731c981d0c5bd993422a8a890ab2e58dade040ee2333a114ecf87e329` |
| content_browsertests | `830bebdf69f886118f04c21d668b4b2ceb80fe6965adccc12db8c57aef55ce95` |
| libcontent.so | `905bb20891c0a6ad8781f7428757efaf23d6dcc4fadceeaae90abea0a4b76012` |

`stage-fork-browser.py` copied 5,296 GN runtime dependencies. The 5,299-entry SHA-256 manifest, including provenance and supporting files, passed verification; its digest was `cc25c5504cf7afba9c1e0df502127dc31b4fdb14e911eb4df5d27f41d9ceccdb`. The two test executables stayed in the complete build output. The first attempts to execute their tests exited 127 before Chromium started because the Xvfb wrapper could not find `vpython3`. These results establish Linux build and staging identity.

### Focused test results on the linked Linux fork, December 3

With depot_tools on PATH, the Xvfb launcher ran the linked test executables on Linux x86_64. The commands used `testing/xvfb.py out/WP07-R1-Coherent/{browser_tests,content_browsertests}` with the indicated gtest filters, a single launcher job, no retry and the root test host's `--no-sandbox` flag. Each filter required all of its named cases to succeed.

| Executable and filter | Actual result | Launcher summary SHA-256 |
| --- | --- | --- |
| content_browsertests, `DevToolsProtocolTest.CloseTargetIfUnchanged*` | Exit 0. Both browser-document identity and beforeunload retention passed. Both launcher records show SUCCESS with no skipped result parts. | `72a2cdad4ef3c78a08c9918d77097452ecdba64deab743bbc1d77ed639d410de` |
| browser_tests, `NativePageRuntimeBrowserTest.SourceCloseWaitsForWebContentsDestroyed` | CRASH. Synchronous source tab removal destroyed the objects referenced by the caller's resolved page. | `6e14befcc6969d2399f9813ebbf0b7966bfa7a7fff8eda12829c7c5aa85062e5` |
| browser_tests, `SpaceSidebarBrowserTest.SpaceWindowsUseVerticalTabNavigationByDefault` | TIMEOUT, exit 1. Right/Left/Right produced a final width of 340 instead of 290. The test located the unselected tab, but focus stayed on another view and the tab activation wait timed out. | `5ea361f4e886aad6818b3530b428c5f9caf8aff546e13002b7bdfa35a221b60d` |

The signed-in `--local-move-ui-smoke` product run on the same staged browser also failed. The smoke process recorded exit 1 and reported a closed CDP socket. Its separate cleanup command returned 0. The passing [three-case CLI journey](R3-beforeunload-linux-2026-12-03.md) exercises a different entry point.

### Linux regression on the guarded source, December 3

The approved Linux x86_64 host ran the staged Chromium 155.0.8052.0 bundle identified above against clean outer revision `68b163145e92c639a472db328313f2d9d8d850c9` using Bun 1.4.2, starting 04:58 UTC. The runtime manifest verified before launch. The harness started a fresh local Go Dex issuer, selected the staged fork with `CLOUD_CHROME_TEST_CHROME_BINARY`, required native transfer with `CLOUD_CHROME_TEST_REQUIRE_ATOMIC_MOVE=1`, and ran `bash scripts/verify-linux.sh "$evidence"`. The expected outcome was a zero exit for each enabled suite.

| Check | Result | Private log SHA-256 |
| --- | --- | --- |
| TypeScript | Exit 0 | |
| Outer suite | 240 passed, 24 skipped, exit 0 | `ddd0fea959ff77901b867a659bdf3f634b9f32cf02efff804484a312be4164d6` |
| Real-browser suite | All 40 passed across 16 files, exit 0 | `1ea0e5efedf84a0724e21257f5921b0f5f25ba31fb6dd88f80a5dd910861ded7` |
| Go Dex identity and cross-team authorization | Both passed, exit 0 | `4cb31e2ad6038de07a7ac67f600be807f63cc6676331b272e7cd127a46a84e54` |

The verifier exited 0. Its summary SHA-256 is `db54c0e38757d5bd3d15731b01df20369ecc910e3bcedf7d1372713928a892db`. The harness stopped the Dex container and removed its temporary credential directory. The native Views browser tests ran separately with the outcomes above.

### Corrected Linux build and ten native input and capture tests, December 3

On the approved Linux x86_64 host, outer revision `cf3294b5e23a9879514b6ea720b8bf09afe20d89` and patch SHA-256 `741b9146f538e5fab188796e7bfd458a38fae5470ff74da405ac389fa2cfce53` produced native tree `202647bfef8095940248e366719d1677ac0d1ed6`. The initial source check failed before modifying files because its private Git index lacked the base tree. With that index initialized from the pin, all 130 preceding and 131 candidate postimages matched their respective trees. GN generation with `--check` exited 0.

`siso ninja -local_jobs 16 -remote_jobs 0 -C out/WP07-R1-Coherent chrome browser_tests content_browsertests` completed all 30 actions in 2m56.73s and exited 0. The dry run reported zero remaining actions. Four object hashes changed, covering the page runtime, sidebar browser test, resize region and tab view. Linked Chromium SHA-256 was `97738d7df24c6e66ffc6e2aaa9ea33713f617a0d6713d64f989c146f7faf52f0` and browser_tests was `da04096af89394ae55da0020c4f4a54c97085341a8914b1d62e4a36315d86ff7`. The unchanged content_browsertests SHA-256 was `830bebdf69f886118f04c21d668b4b2ceb80fe6965adccc12db8c57aef55ce95`. Build log SHA-256 was `5d66983f96bd3116ef51dc9d65a84f11982e757ea3fed411d8f4bd10f4b1edf0`.

Between 05:28 and 05:32 UTC, a private wrapper ran the input and capture sections of the committed `scripts/verify-linux.sh` using the linked binaries from this output. It compiled the XTest helper and ran `testing/xvfb.py --use-xvfb` with `SpaceInputEventHandlerBrowserTest.*` for physical input. The content browser tests used the five committed CaptureScreenshotTest filters. Both suites used one launcher job and zero retries. The expected result was SUCCESS for every required named case with no skipped result parts.

| Gate | Actual result | Launcher summary SHA-256 |
| --- | --- | --- |
| Native Space input and selection | All five passed, including OS-dispatched input, human/agent isolation, concurrent capture and popups, and existing-window sidebar selection. | `16be1d9a363da90f12f36fdf7dc5a4f997e613bbc5619f324a51f90f7d7517af` |
| Native capture | All five passed, covering concurrent resize, final repaint, unchanged surfaces, paced backpressure and idle capture. | `6149f25b196951e72776dade4c328985cae06d2dadb2dcc3d80075c5b5e13d1c` |

The helper build, both test launchers and both named-case validators exited 0. The summary SHA-256 was `95b5a08c00ab5bdf333db2ad863502b2c5edc948f198cc1571dd17058e94ece9`.

### Linked sidebar and close tests on the corrected source

The verified `202647bf` runtime bundle contains 5,296 GN runtime files and passed its full SHA-256 check. The manifest digest is `00b30c8f6314590cf90f8f42f5489bb0e0c698e8a9c5a5122c1242a1b2ab8ecd`. Running the browser returned Chromium 155.0.8052.0. A first wrapper invocation from outside the Chromium root returned 127 before loading the test executables. With the working directory corrected, the focused sidebar test and both DevTools conditional-close cases passed with no skipped result parts.

On Linux, `testing/xvfb.py out/WP07-R1-Coherent/browser_tests --no-sandbox --gtest_filter=SpaceSidebarBrowserTest.* --test-launcher-jobs=1 --test-launcher-timeout=90 --test-launcher-retry-limit=0` ran all five sidebar cases. The restart preparation and restoration cases, default vertical keyboard navigation and window activation, local Space creation/reopen, and cross-Space drop all passed. The launcher and `scripts/verify-sidebar-results.py` exited 0. The suite summary SHA-256 is `5d139ad754e513af07b5a9782719dd1312bd9be1cd695d8183f671a88a68cc01`. The two DevTools cases produced summary SHA-256 `3b85c865a543fb44aba9869179d8ff4cfcd09544ec7ab7c3b4e27fef504d80b4`.

The native close gtest progressed past the earlier lifetime crash. It verified ordinary source destruction, accepted the native beforeunload prompt and observed destruction of the confirmed source. The next assertion expected the transfer panel to remain foreground after Chromium had activated the prompt's source tab. It failed at line 200 and teardown timed out. The launcher exited 1, summary SHA-256 `ea443528cff19355be9e5b088c012bcec72ccfbf92973abe8027c502c2aa15bb`. The next close decision in the product UI begins after the operator returns to the transfer panel.

### Regression with the published gateway and rebuilt runtime

On December 3, the clean `372dadd` gateway checkout ran `bash scripts/verify-linux.sh "$evidence"` with Bun 1.4.2, the verified `202647bf` runtime, strict native atomic transfer and a fresh Go Dex issuer. TypeScript exited 0. The outer suite passed 240 tests with 24 skipped, and all 40 real-browser tests passed across 16 files. Their log digests are `704b623521eacb25c8ab63983428ab181f0e589ae0078121abc9d5aee6a53314` and `3ce5aabd7781bbcd9484890931720bb1da14b1666fb7378abc170eb77d0d8a24`.

The first identity stage failed with “Missing CLI authorization URL” during concurrent native sign-in on the fixed callback port 49152. Its cross-team test passed. The verifier exited 1, summary SHA-256 `2ae31f4322ffce3ef1f56a5a4a46d32ae1ebcd7e527e09305ec691ff687d5a57`. A serial rerun from the same clean checkout and bundle used a fresh issuer and a free callback port. `bun test ./tests/integration/dex-product-identity.test.ts ./tests/integration/dex-cross-team-space-authorization.test.ts` passed both tests with 196 assertions in 69.28 seconds, exit 0. Retry log SHA-256 is `da666b1f8e1264bc3b46e5fc6b0b64d3662105edf7ea7f14bbdfa181c7ea00f2`. The test stopped the issuer and removed its temporary credentials.

### Native close across confirmation, dismissal and lease change

On the approved Linux host, the test-only tree `a80aa7b314a87a700582b6d79d4a4dcb1d8a4759` restored the transfer panel before each independent move. Its first wrapper invocation exited 127 from the wrong working directory. Running from the Chromium root progressed through the test body, then timed out during `InProcessBrowserTest::QuitBrowsers`. The intentionally retained test page still had its fixture beforeunload handler when the test framework attempted to close the browser.

The final source disarms the fixture after asserting the stale lease error, retained source URL, live tab membership and tab count. It replayed to tree `1f4d588215b68777f5b201d40241e198093b45d3`, SHA-256 `bd77b0c323095540631f0ea81fe155e2adf243731ca51302750f7e04804afa78`. The detached verification checkout was `bc4dc67`, published with the same patch at `d9e4579`. Only the browser-test source changed relative to the verified `202647bf` production runtime.

GN generation with `--check` exited 0. Siso built the same three targets in two actions, recompiling the changed browser-test translation unit and relinking the test executable. The dry run had zero remaining actions. The Chromium runtime, content browser test executable and staged runtime manifest retained their verified hashes. The entire staged runtime passed `sha256sum -c SHA256SUMS`.

From the Chromium source root, `testing/xvfb.py out/WP07-R1-Coherent/browser_tests --no-sandbox --gtest_filter=NativePageRuntimeBrowserTest.SourceCloseWaitsForWebContentsDestroyed --test-launcher-jobs=1 --test-launcher-timeout=110 --test-launcher-retry-limit=0` ran the named case in 34.091 seconds. The expected outcome was verified ordinary and confirmed closure, retention on dismissal, and a veto when the lease changes while the prompt is open. The launcher exited 0, with one SUCCESS and no skipped result parts. Launcher summary SHA-256 is `61c1f52223cebee2bee2e745d4980673bb0211d03c1bdc61a119e6b4f0ac7210`.

### Space profiles and native SDK on the final Linux test binary

On December 3, 2026, from 06:01 to 06:06 UTC, the approved Linux x86_64 host ran the profile-manager, DevTools action-executor and snapshot-reference suites on native tree `1f4d588215b68777f5b201d40241e198093b45d3` from published revision `d9e4579`. The linked browser test executable had SHA-256 `02a3692851b6cec2ae733b1f67041f929b583be08a7a4d7fa46e26f2a89c8eb5`.

```sh
testing/xvfb.py out/WP07-R1-Coherent/browser_tests --no-sandbox \
  '--gtest_filter=SpaceProfileManagerBrowserTest.*:DevToolsActionExecutorBrowserTest.*:SnapshotRefsBrowserTest.*' \
  --test-launcher-jobs=1 --test-launcher-timeout=110 --test-launcher-retry-limit=0 \
  --test-launcher-summary-output="$evidence/summary.json"
```

All ten executions passed in 286 seconds, exit 0. The log shows the restart preparation passing. The launcher folds it into the restart case in its JSON summary. All nine reported cases had SUCCESS and no skipped result parts.

| Suite | Observed behavior |
| --- | --- |
| Space profiles | Separate Spaces kept their profiles and canonical windows. The manager rejected invalid IDs, rebound a destroyed profile with a new lease epoch, and preserved isolated origin storage across browser restart and profile unload/reopen. |
| Native action executor | Navigation, screenshot capture, evaluation and accessibility-based click and fill passed. |
| Snapshot references | References became invalid after document and same-document navigation. |

Launcher summary SHA-256 was `39303893f821dafe49e21525e38372fb93f23cd43a7dc33a0ac02ee9e4969cb1`. Log SHA-256 was `2987048084d661720f5c9d905d1b4f3d0a4cdc177215ab931ea84ea91b6b34da`. The hosted Mac verification runs these suites independently against its own executable.

### Final sidebar and transfer objects on Apple Silicon

On December 3, 2026, the GitHub-hosted arm64 runner selected Xcode 26.5.0 and macOS SDK 26.5. The verifier at `1988dfb8099dff7355176898e8bb7bda48e4b72f` applied the release patch to the pinned fork index, checked its tree against `1f4d588215b68777f5b201d40241e198093b45d3`, and compared each patched path against the source checkout. It generated the production GN configuration and ran `autoninja -C out/CloudChrome` for the five objects listed in the attached result. The expected and observed exit was 0. Each object had its own SHA-256 digest and `file` identified all five as 64-bit arm64 Mach-O objects. The source verification and compile step ran from 06:11:00 to 06:46:46 UTC. The read-only sccache statistics recorded five misses, zero hits, zero successful writes, five write errors and zero compilation failures.

The outputs cover the native page runtime, its close test, the sidebar test, the vertical tab strip region view, and the tab view. F2 still requires linking and launching the packaged Mac app and loading the smoke page. [Five object digests](final-mac-compile-2026-12-03.json) · [Hosted build log](https://github.com/W3DevTech/cloud-chromium/actions/runs/47046711301/job/144048201833).
