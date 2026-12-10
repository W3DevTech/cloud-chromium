# Implementation status

Updated December 5, 2026. **All 25 prototype key results are verified.**
The final signed-in Apple Silicon client passed all six journeys against a
separate hosted Ubuntu worker over WireGuard. Both local Space profile windows
restored after restart. A physical cross-Space drag preserved the source on
Cancel and reopened the URL in the destination profile on confirmation.
[Run and measured outcomes](evidence/mac-linux-acceptance-2026-12-05.md) ·
[GitHub Actions](https://github.com/W3DevTech/cloud-chromium/actions/runs/47523699153).

The Mac package passed 15 native browser tests. The approved Linux machine
checked both packages, ran the signed-in Linux regressions and verified cleanup
of the disposable relay. The selected Go Dex issuer also passed its separate
hosted login, Keychain and logout checks.
[Mac native results](evidence/V3-handoff-2026-12-05.md#mac-native-suite-passes-on-the-drag-margin-revision) ·
[Linux drag and restart](evidence/V3-handoff-2026-12-05.md#signed-in-linux-checks-for-the-drag-margin-fix) ·
[Issuer evidence](evidence/I1-hosted-operator-dex-2026-12-05.md#hosted-mac-acceptance-of-the-prototype-identity-provider).

## Current score

| Module | Verified key results | Count |
| --- | --- | ---: |
| Foundation | F1, F2, F3 | 3/3 |
| Spaces | S1, S2, S3, S4, S5 | 5/5 |
| SDK | A1, A2, A3, A4 | 4/4 |
| Identity | I1, I2, I3 | 3/3 |
| Cloud | C1, C2, C3, C4 | 4/4 |
| Remote tabs | R1, R2, R3 | 3/3 |
| Validation | V1, V2, V3 | 3/3 |
| **Total** | | **25/25** |

The [evidence by key result](evidence/mac-linux-acceptance-2026-12-05.md#evidence-by-prototype-key-result) combines the final hosted run with the per-platform, identity, SDK, isolation and failure-recovery suites. Distribution signing and
notarization, production identity hosting and production cloud budgets remain
open. The worker evidence measures resource consumption. Enforcement of production worker-count, idle-time, storage and cost limits remains a separate cloud runtime item. The development packages and known product limits are documented in
the [handoff](evidence/V3-handoff-2026-12-05.md) and
[support matrix](evidence/prototype-support.md).

## Work packages beyond the scored key results

These rows do not change any key-result count or the overall score above.

| Work package | Status | Evidence |
| --- | --- | --- |
| [WP-11 Command bar](implementation/command-bar.md) (flagged Cmd+T / sidebar "+" bar) | in_progress | Linux verified. The Labs toggle (`cloud_chrome.browsing_enabled`) is the only user switch: `kCloudChromeCommandBar` and `kCloudChromeCommandBarCloudRows` default to enabled and are developer overrides that can force the bar or its placeholder rows off. The bar was previously unreachable: `EmbedderBrowserWindowFeatures` never registered itself as unowned user data, so `From()` was always null (this was the QA-03 "bar does nothing" cause, together with the disabled-by-default feature gate). On Linux, all 19 `CommandBarBrowserTest.*` browser tests pass (17 previously failed/crashed on a null model), plus 4 new Labs-only tests (pref on → Cmd+T/"+" opens the bar; pref off → stock new tab; incognito → stock new tab; cloud/Move rows shown honestly disabled with stable reasons) and all 9 `SpaceLayoutBrowserTest.*`; `cloud_chrome_command_bar_unittests` passes 275 of 275. The Cmd+T key equivalent/menu dispatch, the real Labs page flow and any macOS behavior remain UNVERIFIED without a hosted Mac. Cloud tab data, Take over and Move stay disabled placeholders blocked by WP-12 (browser-side product session, not started). [Port and re-verification](evidence/WP-11-command-bar-origin-port-linux-2026-12-06.md) · [Evidence files](evidence/WP-11-command-bar-linux-2026-12-06.md) · [QA-03 evidence](../../2026-12-10/01-qa-followups/evidence/QA-03-command-bar.md) |
| [QA-01 macOS icon and bundle identity](../../2026-12-10/01-qa-followups/items/QA-01-icon-not-shipped.md) | in_progress | Linux source evidence only. The cloud `app.icns`, the `CFBundleIconName` removals, `MAC_BUNDLE_ID=dev.cloudchromium.CloudChromium` and the removal of the macOS `Assets.car` bundle target are folded into the single `scripts/chromium/macos-source.patch` (binary hunk with full index), which applies cleanly to the pinned fork. The Linux build is current and all nine `SpaceLayoutBrowserTest.*` tests pass. Finder/Dock/About icon, the shipped `CFBundleIdentifier` and the profile non-migration remain UNVERIFIED until a macOS build; the release note now records that `org.chromium.Chromium` profiles do not carry over. [QA-01 evidence](../../2026-12-10/01-qa-followups/evidence/QA-01-icon.md) |
| [QA-02 product name strings](../../2026-12-10/01-qa-followups/items/QA-02-product-name-strings.md) | in_progress | Linux source evidence only. The en-US `chromium_strings.grd`/`settings_chromium_strings.grdp` rename `IDS_PRODUCT_NAME`/`IDS_SHORT_PRODUCT_NAME`, the window-title formats, macOS app-menu/helper names, and About/relaunch/update text to "CloudChromium"; project attribution and out-of-scope copy keep "Chromium". The built en-US pak has no `- Chromium` title hit, other locales fall back cleanly, and the new `CloudChromiumProductNameBrowserTest` plus all nine `SpaceLayoutBrowserTest.*` tests pass on Linux. mac-only strings and the actual title bar/app menu/About/helper names remain UNVERIFIED until a macOS build. [QA-02 evidence](../../2026-12-10/01-qa-followups/evidence/QA-02-product-name.md) |
| [QA-03 Cmd+T command bar under Labs](../../2026-12-10/01-qa-followups/items/QA-03-command-bar-inactive.md) | in_progress | Linux verified. Labs is the only user switch: the command-bar features now default on and are dev overrides that can force the bar/rows off; `EmbedderBrowserWindowFeatures` now self-registers as unowned user data so the per-window model is reachable (the old always-null `From()` was the bug). All 19 `CommandBarBrowserTest.*` pass (17 failed/crashed before), 4 new Labs-only browser tests pass (pref-on Cmd+T/"+" opens the bar, pref-off and incognito keep stock tabs, cloud/Move rows shown honestly disabled), `cloud_chrome_command_bar_unittests` 275/275, `SpaceLayoutBrowserTest.*` 9/9. macOS Cmd+T key-equivalent/menu dispatch and the real Labs page flow remain UNVERIFIED until a hosted Mac. [QA-03 evidence](../../2026-12-10/01-qa-followups/evidence/QA-03-command-bar.md) |
| [QA-04 cloud browsing guide and status page](../../2026-12-10/01-qa-followups/items/QA-04-cloud-browsing-guide-and-status.md) | in_progress | Linux source/build/test evidence only. The Labs page carries an honest guide: what turns on (Spaces layout, overview, Alt+S, Space-aware command bar), what is not available yet (sign-in, cloud-hosted Spaces, cloud tabs — rows stay disabled with reasons), the relaunch note, a docs link to `https://cloudchromium.w3dev.app/get-started/` and a `chrome://cloud-chrome-status` link. The new trusted page `chrome://cloud-chrome-status` renders one native checklist from existing state (Cloud browsing; Relaunch; Sign-in; Control plane; Active Space with name, runtime generation, lease holder/epoch; Command bar; Last error). Rows without a native datum show "unknown" and say why instead of inventing a second status model; the Space display name is shown, never a raw Space id. With Labs off the page is not registered (`WebUIConfigMap::GetConfig` null) and no badge or hint exists. The Space sidebar gains a "Cloud browsing: on" badge opening the status page in the same window, plus a dismissible three-step first-run hint (local-state pref `cloud_chrome.status_hint_dismissed`). `cloud_chrome_status_unittests` 16/16 (pure mapping), browser tests `CloudStatus*` 6/6 including a forced `CloudChromeCommandBar` failure reflected as a Command-bar fail row, and all 9 `SpaceLayoutBrowserTest.*` still pass. The self-test button (item step 3) is not built; macOS UI and the live docs URL remain UNVERIFIED. [QA-04 evidence](../../2026-12-10/01-qa-followups/evidence/QA-04-guide-status.md) |

## Earlier verification runs

Each entry records the outcome and open checks at the cited revision.

The fourth hosted run completed the full native viewer journey (R1), including trusted input across a WireGuard route change and worker restart. Three of six journeys passed. Guest Space visibility after restart, cross-Space drag and restored profile command delivery still failed. [Fourth-run evidence](evidence/hosted-mac-linux-2026-12-04.md#fourth-full-run).

The V2 negative and recovery checks passed, including closing a tab during a pending navigation in the packaged Linux fork, preserving another live tab, recovering from a worker crash and revoking viewer access during control. [V2 evidence](evidence/V2-negative-and-recovery-2026-12-04.md).

The third full run verified clipboard isolation and byte-exact file transfer across the packaged Mac and Ubuntu worker (R2). The constrained network measured 622 ms p95 for visible input. The outstanding failures are a viewer sidebar click, cross-Space drag and reattachment after both local profile windows reopen. [Third-run evidence](evidence/hosted-mac-linux-2026-12-04.md#third-full-run).

The second full packaged run verified concurrent human and agent control (S2), scoped takeover and regrant (S3), native SDK access denial (A3) and Mac-to-cloud transfer (R3). Three of six complete journeys passed. The outstanding failures are explicit clipboard paste, cross-Space drag confirmation and sidebar profile selection after restart. The ordinary viewer input gate passed at 601 ms p95. [Results by journey and key result](evidence/hosted-mac-linux-2026-12-04.md#second-full-run).

The first full packaged Mac-to-Linux run passed two of six signed-in journeys over WireGuard. The atomic CLI move and product HTTPS journeys passed. The native viewer timed out on its first remote navigation, and three journeys timed out at profile pairing. Linux package, team isolation, rendering and volume verification passed. [Journey exits, placement and resource evidence](evidence/hosted-mac-linux-2026-12-04.md).

The hosted Apple Silicon runner built Chromium 155.0.8052.0, passed the headless smoke check and passed all 15 named native test cases, including scoped input in both owner and child windows. Two additional restart setup stages also passed. The approved Linux machine verified the report ZIP and every case outcome. The six signed-in Mac-to-Linux journeys require separate evidence. [Native suite and verified package](evidence/native-build-checkpoints-2026-12-02.md#hosted-mac-native-suite-passes-on-december-4).

On the packaged Mac, selecting B from A’s sidebar activated B’s existing profile window, and selecting A from B activated A’s. The two profiles remained distinct and both transitions preserved the window set and Space catalog. [Native Mac window selection](evidence/native-build-checkpoints-2026-12-02.md#selecting-each-local-space-activates-its-own-mac-window).

A separate hosted Mac launched the extracted arm64 app. Trusted foreground input, tab reordering and keyboard activation passed. The native Open and Save panels passed selection, cancellation and exact-byte checks with local fixtures. [Packaged Mac UI evidence](evidence/native-build-checkpoints-2026-12-02.md#foreground-input-and-native-file-dialogs-in-the-packaged-mac-app).

The final sidebar and native transfer sources compiled on Apple Silicon with macOS SDK 26.5. The hosted runner verified the patched tree and all five arm64 object files. [Final Mac compile](evidence/native-client-linux-2026-12-02.md#final-sidebar-and-transfer-objects-on-apple-silicon).

All five Linux sidebar browser tests passed, including default keyboard navigation, activation of the selected Space’s window and persistence across restart. Five native input cases, five capture cases and both DevTools conditional-close cases passed. The native close gtest now also passes ordinary destruction, confirmed closure, dismissal, and rejection after a lease change while the dialog is open. The tested Chromium runtime was byte-identical across the final test-only revisions. The remaining cross-host run requires hosted packages of the published source. [Sidebar results](evidence/native-client-linux-2026-12-02.md#linked-sidebar-and-close-tests-on-the-corrected-source) · [Native close and lease change](evidence/native-client-linux-2026-12-02.md#native-close-across-confirmation-dismissal-and-lease-change).

The native transfer picker required a display name that the gateway omitted. The authenticated Space list now exposes the Space ID as the display label. The rebuilt Linux fork passed signed-in confirmation and dismissal against the published gateway. Each transferred URL opened under the destination account, and dismissing preserved the original local tab and draft. [Published gateway and rebuilt UI results](evidence/R3-beforeunload-linux-2026-12-03.md#published-gateway-and-rebuilt-native-ui).

On the approved Linux machine, taking over B fenced its queued agent navigation while A continued accepting trusted keyboard input in its already-focused field. B’s page title and URL stayed unchanged. The packaged Mac journey now checks the same behavior. [Signed-in two-Space result](evidence/S3-post-takeover-human-input-linux-2026-12-03.md).

On the staged Linux fork a refused source close now keeps its active viewer connected. The original implementation ended the stream on a stale URL. The fixed test received two fresh frames on the same connection. [Linux transfer regression](evidence/R3-beforeunload-linux-2026-12-03.md#keeping-a-source-viewer-connected-after-a-refused-close).

The final hosted Ubuntu package passed TypeScript, outer tests, real-browser tests and Go Dex identity checks. An independent download on the approved Linux machine matched GitHub’s artifact digest and all 4,754 entries in the package manifest. Both platform packages are available for the six signed-in journeys. [Hosted package verification](evidence/native-build-checkpoints-2026-12-02.md#final-hosted-linux-package-passed-verification-on-december-3).

On hosted Ubuntu the packaged fork passed all 75 team-isolation assertions with two Go Dex users. Both rendering modes produced 12 distinct frames and verified kernel sandboxing for all five sampled renderers. [Hosted rendering and isolation](evidence/native-build-checkpoints-2026-12-02.md#rendering-and-team-isolation-on-hosted-ubuntu).

A GitHub-hosted Ubuntu worker also rejected both swapped Space volumes before launching Chromium. After restoring the original volumes, both Spaces recovered their own cookie and local storage. [Hosted volume recovery](evidence/WP-06-product-worker-space-isolation-2026-12-01.md#hosted-ubuntu-named-volume-replay).

The approved Linux machine ran the hosted worker package in both rendering modes. In each mode all four sampled renderers had an additional seccomp filter and no-new-privileges enabled. A Docker worker using the same browser rejected both exchanged profile volumes before launch. Restoring the two original mounts recovered each Space’s own cookie and local storage. [Renderer sandbox measurements](evidence/native-build-checkpoints-2026-12-02.md#renderer-sandbox-measurements-on-the-approved-linux-worker) · [Wrong-profile check](evidence/WP-06-product-worker-space-isolation-2026-12-01.md#distinct-named-profile-volumes-across-cold-worker-starts).

The guarded Linux build linked Chromium and both native test executables. The sidebar test found the background tab after the accessibility fix, then failed on width restoration and tab focus. A separate native UI close test crashed. Both DevTools conditional-close cases passed. The same staged fork passed the TypeScript check, 240 outer tests with 24 skipped, all 40 real-browser tests and both Go Dex tests. [Native UI and DevTools results](evidence/native-client-linux-2026-12-02.md#focused-test-results-on-the-linked-linux-fork-december-3) · [Guarded Linux regression](evidence/native-client-linux-2026-12-02.md#linux-regression-on-the-guarded-source-december-3).

The unattended CLI transfer checks for an explicit beforeunload handler on the source tab and its active child frames. Its native regression covers retained sources and ordinary document closure. The guarded Linux fork passed the three-case CLI journey: normal transfer and retry, beforeunload refusal with live draft/account retention and one destination copy, then cancellation with receipt replay. The older Linux binary remains a negative control because it closed the protected source. The hosted Mac packaged journey remains pending. [Source, native validation and Linux journey](evidence/R3-beforeunload-linux-2026-12-03.md#unattended-cli-close-guard) · [Three CLI transfers](evidence/R3-beforeunload-linux-2026-12-03.md#three-cli-transfers-in-the-hosted-journey).

The hosted Apple Silicon runner compiled the ordinary-tab transfer UI and eight native objects, including its browser-test object. The packaged browser still needs to run that test and the authenticated transfer journey. [Apple Silicon compiler result](evidence/R3-beforeunload-linux-2026-12-03.md#apple-silicon-compilation-of-the-native-transfer-ui).

The native source patch includes an ordinary-tab picker in the paired local Space and a guarded tab-close operation. A close prompt rechecks the selected document and human lease after confirmation. The hosted journey exercises confirmation and dismissal with separate drafts and verifies the destination's account. The linked candidate fork still needs to pass that journey on Linux and macOS. A clean Linux regression using the earlier staged fork passed 240 outer tests, 40 real-browser tests, two Dex suites and TypeScript checking. [Gateway and Linux regression results](evidence/R3-native-source-gateway-2026-12-03.md) · [Native implementation and input evidence](evidence/R3-beforeunload-linux-2026-12-03.md).

The existing conditional-close path on Linux removed a background source tab without showing its beforeunload prompt. A physical Ctrl+W on the focused source displayed the prompt and kept the tab until confirmation. On a hosted Apple Silicon Mac, physical Cancel preserved the original draft and Leave closed only the source in installed Chrome. The native transfer fix and packaged fork test remain open. [Background source and foreground control](evidence/R3-beforeunload-linux-2026-12-03.md).

All six changed native files, including the final keyboard test, compiled on Apple Silicon. Both hosted runners verified the transition from the original checkpoint to release candidate `41bc432` and resumed native build work. [Hosted checkpoint results](evidence/native-build-cache-2026-12-02.md#hosted-restoration-onto-the-release-patch). The candidate includes the updated keyboard test and mandatory cross-Space result check. The packaged Mac gesture and cross-host journeys remain open. [Compiler and build evidence](evidence/native-client-linux-2026-12-02.md#sidebar-drag-controller-and-geometry-assertion-on-apple-silicon).

The earlier Ubuntu and Apple Silicon continuations both reached their build budgets and returned 124. Ubuntu uploaded a 2.35 GB checkpoint and the Mac uploaded a 1.62 GB checkpoint. The Linux logs traced 12,451 repeated object builds to two regenerated buildflag headers. On the Mac, the checkout timestamp changed the Apple linker command and two regenerated headers accounted for 2,760 repeated objects. The checkpoint repairs passed on real hosted Mac GN and the Linux Siso regression suite. The release jobs subsequently reached their budgets. The next paired build uses both saved checkpoints and the sidebar keyboard-focus correction. [Release build results and continuation](evidence/native-build-checkpoints-2026-12-02.md#release-build-budgets-and-continuation). [Verified repairs](evidence/native-build-checkpoints-2026-12-02.md#verified-checkpoint-repairs-on-public-main). [Ubuntu checkpoint analysis](evidence/native-build-checkpoints-2026-12-02.md#why-the-linux-continuation-repeated-c-actions) · [Mac checkpoint analysis](evidence/native-build-checkpoints-2026-12-02.md#apple-linker-command-changes-across-runner-checkouts).

The authenticated Linux drag journey passed on the staged fork. Cancel preserved A’s original tab without adding a copy. Yes reopened the URL in B’s existing window and profile, where it used B’s website account. A’s original retained A’s account. [Linux drag evidence](evidence/WP-10-cross-space-drag-linux-2026-12-03.md).

The signed-in Linux viewer and worker on the staged fork passed the full authenticated smoke, including SDK takeover and restart. Visible-frame p95 was 736 ms across seven inputs during a concurrent native build. The earlier runs below exceeded the same threshold. [Staged fork latency and acceptance evidence](evidence/R1-transport-decision.md#signed-in-viewer-on-the-staged-linux-fork).

A separate instrumented signed-in Linux run recorded actual product-stream worker capture/encode/CDP time, packet wrapping, server send wait, renderer packet arrival, image decode and canvas draw. A follow-up added clock-independent ping/pong RTT on the same authenticated media WebSocket, measuring server-monotonic send to the matching browser control-frame pong. That full journey measured 1.715/2.958 ms p50/p95 RTT, while visible-frame p95 was 1,014 ms and failed the 1,000 ms gate. It cannot establish one-way or network-only delay. The earlier journey failed at 1,734 ms p95. Functional checks passed in both. The paired phase samples do not attribute each slow input to a particular frame or sum phases into the visible-update tail. [Stream phase observation](evidence/R1-stream-phase-observation-2026-12-03.md).

Worker tracing now separates successful Viz readback and native JPEG encoding. The corrected viewer probe recorded all five capture-to-draw stages for 27 frames. Visible p95 was 1,547 ms on that Linux run. The hosted Mac-to-Linux latency gate remains open. [Native frame-stage measurements](evidence/R1-native-frame-stages-2026-12-03.md).

On Linux, the signed-in owner watched the same cloud page change while an SDK agent held control. Owner takeover fenced the former agent and restored human control. The run exceeded the visible-frame budget at 1,660 ms p95. A separate clean checkout passed 230 outer, 39 real-browser and two real-Dex tests. [Owner observation and takeover](evidence/V1.5-owner-observer-linux-2026-12-02.md).

The hosted Apple Silicon desktop reported GPU compositing and rasterization enabled with the browser's default settings. The packaged journey now records those settings on its own client. A clean signed-in Linux run using its existing X11 software configuration passed handoff, file transfer, reconnect and sign-out, but measured 2,876 ms visible-frame p95. [Client graphics and latency](evidence/R1-transport-decision.md#client-graphics-in-the-acceptance-journey).

On Linux, B remained signed out after A signed into the fixture origin. Both Spaces then retained their separate accounts across browser restart. [Account isolation evidence](evidence/native-client-linux-2026-12-02.md#space-b-starts-signed-out-after-space-a-signs-in).

The authenticated Linux restart journey passed the former agent’s snapshot denial and rejected both page evaluation and raw protocol commands after takeover. [SDK scope result](evidence/native-client-linux-2026-12-02.md#signed-in-sdk-access-after-a-space-takeover).

The hosted Apple Silicon input check passed physical keyboard traversal, accessible control identification and Space-key activation of the installed browser’s New Tab button. The packaged fork still needs to activate B’s existing Space window with Return. [Hosted keyboard evidence](evidence/native-client-linux-2026-12-02.md#hosted-mac-tab-closure-and-accessible-keyboard-activation).

On Linux, two registered Spaces retained separate targets, windows and profiles while a physical drag reordered tabs in A and Ctrl+W closed the disposable tab. The authenticated run exited 0. [Registered-Space tab evidence](evidence/native-client-linux-2026-12-02.md#reordering-and-closing-tabs-inside-a-registered-space).

The Linux candidate passed its native cross-Space drop test and both confirmation choices with a direct pointer move. A continuous 35-step drag detached the tab while crossing an empty section of the sidebar. Physical drag acceptance remains open. [Gesture results](evidence/native-client-linux-2026-12-02.md#continuous-pointer-motion-during-a-cross-space-drag).

With 1,024 kbit/s bandwidth, 50 ms delay and 0.5% configured loss, the authenticated Linux viewer measured 2,416 ms input-to-visible-frame p95. The ordinary sample in the same run passed at 701 ms. The complete standalone smoke exited 0. [Measured latency and traffic](evidence/R1-transport-decision.md#authenticated-input-with-constrained-bandwidth-and-packet-loss).

The hosted Apple Silicon Mac switched between two WireGuard peers. Ubuntu observed the expected source address on each route, and both routes passed pinned SSH, TLS issuer discovery and PKCE sign-in. The packaged viewer still needs to demonstrate stream recovery and trusted input after the switch. [Two-route evidence](evidence/native-worker-network/README.md#two-wireguard-routes-from-the-hosted-apple-silicon-mac).

The authenticated Linux client measured 98.39% precision and 97.35% recall for synthetic text in the decoded viewer canvas. The one-pixel-shifted control failed the 95% threshold as expected. The private-network journey passed through native sidebar selection, worker restart and session revocation. [Canvas text and latency measurements](evidence/R1-transport-decision.md#text-in-the-authenticated-viewer-canvas).

The native vertical sidebar on Linux selected an ordinary local tab and then its signed-in cloud tab. The same browser window retained focus and the restored cloud page accepted trusted input. The full client-only restart journey exited 0. [Local and cloud tab selection](evidence/native-login-restart-linux-2026-12-02.md#selecting-a-local-tab-and-a-connected-cloud-tab-in-the-native-sidebar).

The signed-in Linux client now opened a previously stopped worker Space before attaching. The full journey passed after checking that the intended service actually restarted. The old session and runtime generation were rejected and the recovered viewer accepted trusted input. [Stopped worker and restart evidence](evidence/native-login-restart-linux-2026-12-02.md#opening-a-persisted-stopped-worker-from-the-signed-in-client).

In the authenticated Linux journey, B’s visible sidebar label followed all four control states while A retained keyboard focus. The test passed through browser restart and the next authorized SDK navigation. [Sidebar label evidence](evidence/native-client-linux-2026-12-02.md#accessible-control-labels-during-authenticated-takeover).

The corrected drag and keyboard resize candidate compiled all six changed native translation units on hosted Apple Silicon. The linked browser still needs to demonstrate both interactions. [Mac compiler evidence](evidence/native-client-linux-2026-12-02.md#corrected-drag-and-keyboard-source-on-apple-silicon).

The hosted Apple Silicon Mac and separate Ubuntu runner independently signed in to the same loopback Go Dex issuer across the WireGuard route. Both jobs passed the identity comparison. The Mac also repeated sign-in over the worker’s constrained WireGuard interface and verified that packets traversed its queue. [Hosted traffic profile](evidence/native-worker-network/README.md#traffic-shaping-on-the-hosted-ubuntu-worker). Packaged browser sign-in remains open. [Hosted sign-in evidence](evidence/native-worker-network/README.md#apple-silicon-sign-in-through-the-native-worker-tunnel).

The documented CLI example returned a bounded accessibility snapshot from the real Linux worker. It preserved the requested page identity and excluded editable values, iframe contents and the other tab. [Linux SDK snapshot evidence](evidence/native-client-linux-2026-12-02.md#worker-sdk-accessibility-snapshots).

A Linux worker screenshot could undo a concurrent resize. The old size returned in eight of eight direct checks after both operations had replied successfully. The viewer test now distinguishes content width from window width and measures the requested size at the actual click. With the corrected Linux component, all eight resizes retained the requested dimensions. The new native regression test failed against the original component and passed with the correction. [Resize evidence](evidence/native-client-linux-2026-12-02.md#worker-resize-during-frame-capture).

The Linux viewer switched between two network interfaces during an authenticated session and recovered on the second path in 559 ms. A subsequent control-plane restart fenced the original generation. [Network change and restart](evidence/native-login-restart-linux-2026-12-02.md#moving-the-live-viewer-to-a-second-network-path).

The Linux viewer recovered from two actual TLS gateway interruptions. Reconnect restored the same Space, page and runtime in 842 and 573 ms. The second run also verified a new stream generation. Visible-frame p95 was 962 ms in the first run and 1024 ms in the second, against the 1000 ms limit. [Linux recovery and timing](evidence/native-client-linux-2026-12-02.md#reconnect-after-tls-gateway-interruption).

Runner-installed Chrome on Apple Silicon uploaded the five selected fixture bytes and cancelled a second upload picker. Canceling the Save panel also left the download unsaved. On retry the selected folder received the exact five bytes and the default folder stayed empty. [Mac cancel and retry result](evidence/native-input-macos.md#canceling-and-retrying-a-native-mac-download). The packaged fork has the same checks queued for acceptance. [Hosted Mac file-panel results](evidence/native-input-macos.md#selecting-a-mac-download-destination).

The complete authenticated two-Space journey passed on the approved Linux machine. Real Dex sign-in paired two browser-created profiles to distinct product Spaces. A kept keyboard focus while the SDK operated B. Taking over B fenced the queued navigation and denied the former agent. After a browser process restart, selecting the original shell profile and clicking the two persisted sidebar buttons reopened the correct on-disk profiles. Both accounts and memberships survived. B automatically reattached on fresh owner sign-in, with a new channel, runtime generation and human lease. The old channel and agent command were denied. Explicit regrant allowed a fresh accessibility observation and the next SDK navigation in B, whose destination title was verified. The integrated public harness repeated the full journey from a clean checkout of `e51c552` and exited 0. [Authenticated Linux restart results](evidence/native-client-linux-2026-12-02.md#complete-authenticated-linux-two-space-run).

Dragging a Space’s sidebar to a different width, collapsing it, and reopening it after restart also restored the correct profile-specific presentation. [Window and resize checks](evidence/native-client-linux-2026-12-02.md#dragging-and-restoring-the-native-sidebar-in-a-space-window).

On December 2, GitHub stopped the Ubuntu package job for revision `94f2c8a` after six hours. At the final logged step Siso had reached 33,909 of 69,689 actions. The job started at 23:39:06 UTC on December 1 and ended at 05:39:42 UTC on December 2 with conclusion `cancelled`. It produced no worker package. [Linux build log and timeout annotation](https://github.com/W3DevTech/cloud-chromium/actions/runs/46771771230/job/143086871026).

On December 2 both jobs at `45a3cea` reached the six-hour limit during native compilation. Linux recorded 2,416 compiler-cache hits (10.59%) and macOS recorded 1,819 (8.82%). Neither produced a package. The checkpoint-enabled build at `d689123` uses the same native patch and reserves its final hour for checkpoint creation and upload. [Build results](evidence/native-build-cache-2026-12-02.md) · [Checkpoint-enabled build](https://github.com/W3DevTech/cloud-chromium/actions/runs/46842326419).

An earlier pair of hosted Mac and Linux package builds uses public revision `8618728`, including the profile restart fix and the rendered Mac smoke check. It includes the browser-owned viewer requests and the command consumer for ordinary tabs in paired native profiles. The acceptance harness at `4d7eb4d` exercises two windows, OS input in A, authenticated SDK navigation in B, takeover during a queued command, and regrant. Hosted acceptance remains pending. [Paired package build](https://github.com/W3DevTech/cloud-chromium/actions/runs/46801482533).

The Linux worker fixture passed native registration on its first launch and after service restart in a separate sandboxed Debian VM. After the owner reopened the cloud Space, the HTTPS product suite passed eight groups, including live stream revocation and WSS reconnect. [Worker fixture results](evidence/native-worker-network/README.md#worker-first-launch-and-restart-with-native-registration).

The current Linux fork built and passed package checksum verification. Three sidebar tests passed, including per-Space presentation across restart. After fixing the database lock, the native test created, closed and reopened a local Space in three untraced runs with retries disabled. The child-window adoption and activation test also passed. Native Dex sign-in and trusted viewer input reached the rendered remote surface. The full local viewer journey verified clipboard isolation, exact-byte file transfer, same-runtime reconnect, explicit logout and revocation when leaving the viewer. After moving frame capture off the Space command queue, all seven inputs produced visible changes and p95 fell from 1,884 ms to 789 ms against the 1,000 ms limit. On the current release tree, all 19 Linux native executions passed in one run with retries disabled, including two restart setup cases and five input tests. [Linux native build and journey evidence](evidence/native-client-linux-2026-12-02.md).

The full Linux client-only native login and restart journey also passed against the checksummed release-candidate browser. It verified exact-byte file transfer, gateway reconnect in 678 ms, rejection of the old runtime generation after control-plane restart, fresh sign-in and trusted input after reopen, and logout revocation. Visible-frame p95 was 631 ms. The client and worker ran on the same host in an isolated test network; this is Linux-only evidence and does not replace hosted Mac acceptance. [Run identity and results](evidence/native-login-restart-linux-2026-12-02.md).

On the deferred-restoration build, all 38 real-browser tests (473 assertions) and both real Go Dex suites (171 assertions) passed with strict atomic transfer enabled. TypeScript checking and all 227 enabled outer tests passed. [Linux verification results](evidence/native-client-linux-2026-12-02.md#regression-on-the-deferred-restoration-build).

On Linux, trusted typing in A now passed while an SDK navigation in B waited for a real HTTP response. A retained foreground focus through the overlap. [Concurrent input evidence](evidence/native-client-linux-2026-12-02.md#concurrent-os-input-and-native-sdk-navigation).

| Module | Verified | Remaining acceptance |
| --- | --- | --- |
| Foundation | Pinned public Chromium source and Linux fork launch. A hosted Apple Silicon runner passed the capacity and Keychain checks. | F1–F3 passed. The hosted Mac built and launched the fork and rendered the test page. [F2 evidence](evidence/native-build-checkpoints-2026-12-02.md#f2-build-launch-and-test-page-evidence). |
| Spaces | Linux tests verified isolated accounts, sidebar keyboard selection, concurrent OS and SDK input, takeover and regrant without stealing focus. | Repeat the verified Linux cross-Space drag flow and the authenticated native journey on the packaged Mac. |
| SDK | Separate CLI processes resume Tasks. The same script passes against the local fork and a Linux worker. Nested iframe refs detect stale documents. A paired agent on Linux could read its own Space and lost snapshot access on takeover. Foreign Space reads and raw or evaluated commands were denied. [Native SDK evidence](evidence/native-client-linux-2026-12-02.md#paired-sdk-read-access-and-revocation). | Complete native authorization and end-to-end control coverage. |
| Identity | Go Dex with public-client PKCE, product membership, scoped worker tokens and session revocation passed Linux integration. | Verify browser-initiated sign-in and logout on the packaged Mac client. |
| Cloud | Linux fork profiles preserve state across replacement. Taking over one Space closed its agent viewer and stopped a queued browser navigation before the fixture received it. A human navigated the other Space throughout. | Run the Mac client against the Linux worker and verify reconnect and restart. |
| Remote tabs | The Linux fork renders a remote surface and routes scoped input and file operations. | Verify the packaged Mac interaction, file and transfer journeys against the hosted worker. |
| Acceptance | Public checkout passes the outer checks. A hosted Apple Silicon Mac reproduced the README download, checksum, extraction and GUI launch commands with the December 4 package. [Contributor launch evidence](evidence/native-build-checkpoints-2026-12-02.md#contributor-launch-of-the-december-4-mac-package). The public workflow provisions GitHub-hosted runners. | Complete and record the full Mac/Linux acceptance run. |

Selecting a Space activates its own profile-bound window. A background lease
change must preserve the user's focus. The integration issuer is Dex. The
root BSD-3-Clause license covers project-authored code.

On December 1, GitHub-hosted Intel macOS booted the Debian 13.8 worker VM
and verified its private HTTP response through the SSH forward. The Apple
Silicon browser and full authenticated client journey still require their
own passing run. [Hosted connectivity evidence](https://github.com/W3DevTech/cloud-chromium/actions/runs/46726709949).

The hosted Intel Mac also completed a PKCE sign-in against the private Debian
Dex issuer. Both operating systems independently obtained the same fixture
account identity. The native browser UI journey remains pending.
[Mac PKCE evidence](https://github.com/W3DevTech/cloud-chromium/actions/runs/46730151437).

The Linux verification used two separate profiles and a real sandboxed OCI worker. [Queue and live viewer results](evidence/WP-02-WP-06-queued-navigation-linux-2026-12-01.md). The first hosted run at native candidate 6187c8e was cancelled. [Hosted run](https://github.com/W3DevTech/cloud-chromium/actions/runs/46737562740).

[Mac build](https://github.com/W3DevTech/cloud-chromium/actions/workflows/macos-fork-build.yml) ·
[Mac and Linux acceptance](https://github.com/W3DevTech/cloud-chromium/actions/workflows/mac-linux-acceptance.yml) ·
[Worker and CLI setup](../../../../README.md).

The partial-credit increase covers I3 and C3 on the approved Linux worker. Both hosted Mac architectures also passed profile writer recovery with runner-installed Chrome. The packaged fork is still building. [Worker acceptance](evidence/WP-05-WP-06-worker-reattach-2026-12-01.md) · [Hosted Mac profile recovery](evidence/WP-02-macos-profile-guard-2026-12-01.md).

A2 increased from 0.97 to 1 after the real Linux fork passed all five SDK acceptance suites, including document-fenced waits. [SDK evidence](evidence/A2-sdk-verified-2026-12-01.md).

GitHub reported that arm64 capacity prevented [the first input-gate job](https://github.com/W3DevTech/cloud-chromium/actions/runs/46744484899) from acquiring a runner. The [replacement Mac build](https://github.com/W3DevTech/cloud-chromium/actions/runs/46747631246) acquired one. It requires the sidebar tests, profile isolation across a browser restart, native actions and stale-reference rejection. The [Linux build](https://github.com/W3DevTech/cloud-chromium/actions/runs/46745700315) uses the same native patch. Its original Mac artifact reference points to the cancelled run. These attempts were superseded by the paired native package build at a037536.

The hosted Apple Silicon session delivered a trusted keystroke into its foreground browser. [OS input evidence](evidence/native-input-macos.md).

The Mac input tests set the native lease directly. A signed-in SDK takeover updating the same sidebar window's native lease still needs end-to-end proof. The packaged Linux fork passed the strict two-browser CLI handoff and conditional source closure. A headed Linux source and separate sandboxed worker also verified independent accounts, idempotent retry and cancellation during destination navigation. The Mac-to-worker journey remains open. [Linux transfer results](evidence/native-client-linux-2026-12-02.md#conditional-tab-closure-and-linux-worker-rendering).


On December 3, the approved Linux worker passed all 75 cloud Space isolation assertions on the final staged runtime. Two Go Dex users had independent profiles and accounts, and restarting one Space preserved the other team's lease. The hosted Ubuntu job also requires this check after the Mac journeys. [Final Linux isolation result](evidence/i2-v2-cross-team-linux-2026-12-01/README.md#final-linux-runtime-and-two-go-dex-teams).

An exited worker now ends DevTools startup discovery on both fixed and ephemeral ports. The real Linux fork reproduced the startup failure and passed the writer recovery suite. [Worker exit evidence](evidence/i2-v2-cross-team-linux-2026-12-01/README.md#worker-exit-during-startup).

Linux also verified that closing one target during a document-identity lookup preserves atomic transfer support on the other live tabs. [Two-fork regression](evidence/i2-v2-cross-team-linux-2026-12-01/README.md#atomic-transfer-after-another-browser-target-closes).

WebRTC and WSS each decoded all 24 trusted click updates under independently verified Linux traffic shaping. One constrained trial failed scroll fidelity and a later one passed. The packaged JPEG viewer retains its separate latency gate. [Transport comparison](evidence/WP-07-webrtc-wss-loopback-netem-linux-2026-12-02.md).

The approved Linux machine linked both final drag-fix targets and staged Chromium 155.0.8052.0. All 122 patch paths matched the public native postimages. [Linux build and source identity](evidence/native-client-linux-2026-12-02.md#final-drag-fix-linux-build-and-source-verification).

On that build, eight of ten focused native executions passed. The OS-dispatched input test skipped because its XTest helper was missing. Keyboard resize failed because the slider did not receive ordinary keyboard focus. [Native results and expected behavior](evidence/native-client-linux-2026-12-02.md#keyboard-resize-failure-on-the-final-drag-fix-build).

The physical Linux pointer gesture reached the cross-Space confirmation for both single-tab and two-tab sources. Cancel preserved the source and Yes reopened the URL in the destination. The source moved partly offscreen once. Repeating the original overlapping-window setup preserved its position. [Gesture results and window geometry](evidence/native-client-linux-2026-12-02.md#continuous-cross-space-pointer-drag-on-linux).

The staged Linux fork passed TypeScript checking, 231 outer tests, 40 real-browser tests and both Go Dex suites with strict atomic transfer enabled. The previously skipped OS-dispatched input case also passed in a separate run. [Linux regression results](evidence/native-client-linux-2026-12-02.md#linux-regression-on-the-staged-drag-fix-fork).

A GitHub-hosted Apple Silicon Mac passed the product HTTPS and Keychain journey against a separate Ubuntu browser worker over WireGuard. The run covered same-origin account isolation, stale navigation after takeover, cookie persistence across runtime replacement and WSS reconnect. Ubuntu used installed Google Chrome. C4 still requires the packaged fork journey. [Hosted product evidence](evidence/native-worker-network/README.md#mac-product-client-and-linux-browser-over-wireguard).

The external Ubuntu client completed eight product checks through SSH forwards into a separate Debian 13.8 VM. The packaged Apple Silicon client still needs to complete that journey for C4. [Private worker preflight](evidence/WP-06-private-worker-preflight-2026-12-01.md).

The Linux content browser test passed the fork’s conditional-close primitive for a matching document and verified both rejection cases. The staged Linux source and destination browsers also passed the strict CLI transfer. Software-emulated Linux failed the fresh-worker preflight. The full workflow now also supports two native GitHub Actions runners connected by WireGuard. [Linux native close](evidence/WP-08-native-atomic-close-linux-2026-12-01.md) · [Worker networking evidence](evidence/WP-06-private-worker-preflight-2026-12-01.md).

I2 passed its specified cross-team boundary on Linux. Two Go Dex users operated their own real Chromium profiles in a shared backend. A Team B user who knew Team A’s Space ID could neither list nor attach to it, and all required observe, stream, act and export requests were denied. R3 now follows browser selection after a tab switch outside the SDK. The original broader Dex identity run failed during transfer. The verified fallback and strict-mode results are recorded below. [Cross-team and selected-tab evidence](evidence/i2-v2-cross-team-linux-2026-12-01/README.md).

The Intel Mac and native Ubuntu Actions jobs passed pinned SSH and verified HTTPS discovery of the Go Dex issuer over WireGuard across two Azure regions. The packaged Apple Silicon application still needs the full product run. [Hosted private network evidence](evidence/native-worker-network/README.md).

The replacement Apple Silicon build reached native compilation. The product viewer failed with TS2307 while resolving `chrome://resources/js/cr.js` in the generated TypeScript project. The job exited 1 before packaging or native tests. Both build workflows now compile the product WebUI resources first so this class of error surfaces earlier. [Apple Silicon compiler result](https://github.com/W3DevTech/cloud-chromium/actions/runs/46747631246).

The replacement source at `a03753622ee1ad277ee58623344e84164fdeaaf6` binds product sign-in through a scoped Mojo interface on the trusted viewer. Its native patch SHA-256 is `a989fdf5a189f7f016faf27d69e34653d8eeee4c8a56303c5713197f33bd8bbe`. The patch retained all 111 existing source paths, added the interface and its registration, and passed an apply/reverse check against the pinned fork revision. Both platforms started their cold package builds. The earlier unresolved-import builds were superseded. [Replacement package builds](https://github.com/W3DevTech/cloud-chromium/actions/runs/46761334593).

The Apple Silicon Mac in MacCloud westus reached the native Ubuntu worker in Azure westus3. Host-key verification, private forwarding, Dex TLS discovery and worker acknowledgement all passed. Both temporary peer secrets were revoked after the run. The same route is ready for the packaged app. [Apple Silicon network evidence](evidence/native-worker-network/README.md#apple-silicon-repeat).

The broad Dex suite now verifies what happens when an older source browser cannot supply document identity. It checks that the destination opened under its own account and that the source remained open with a partial transfer receipt. A fresh issuer run passed both identity suites with 109 assertions. Strict verification still requires atomic closure on the patched binary and rejects the older fork. [Dex transfer diagnosis and results](evidence/i2-v2-cross-team-linux-2026-12-01/README.md#transfer-follow-up-on-december-1).

The Linux outer verification at `6575174` passed typechecking and 204 tests with 1,066 assertions. The 21 environment-dependent cases were skipped in that invocation. Separate real-fork and Go Dex runs are listed above. The available older Linux browser-test executable crashed against the current build directory’s resources and omitted the new OS-input case. The rebuilt native suite must still pass with a matching binary and resources. [Native input report](evidence/native-input-linux/README.md).

A separate CLI process cancelled a move while the Linux destination was still opening its page. The source retained its original tab, and the same cancellation receipt survived replay and a service restart. The hosted Mac journey now exercises this timing across the private connection as well. Its result remains pending the packaged run. [Linux cancellation evidence](evidence/WP-08-transfer-cancel-linux.md).

The Linux fork delivered twelve changing 800 × 600 frames in both headless and Xvfb modes at approximately four packets per second on loopback. Hosted measurements and Mac presentation remain pending. [Worker rendering measurements](evidence/R1-worker-render-modes.md).

The rebuilt Linux fork passed the strict atomic transfer suites, including the last source tab moving to a separate browser over pinned HTTPS. The older compatibility fork retained the source as expected. [Two-browser transfer evidence](evidence/WP-08-native-atomic-close-linux-2026-12-01.md#two-browser-product-transfer-on-the-rebuilt-linux-fork).

The fork product now builds an executable named `CloudChromium` with no space on both platforms: the macOS app bundle is `CloudChromium.app` with `Contents/MacOS/CloudChromium`, and the Linux target emits `CloudChromium` with matching POSIX process constants. A regenerated Linux developer build reported `CloudChromium 155.0.8052.0`, passed a headless page smoke, staged a worker bundle containing `CloudChromium`, and passed the launcher and standalone-server tests. The hosted macOS arm64 and Linux release archives still need to be rebuilt and re-published by the release workflow. [CloudChromium rename evidence](evidence/cloudchromium-product-rename-linux-2026-12-06.md).

Release [v2026-12-07](https://github.com/W3DevTech/cloud-chromium/releases/tag/v2026-12-07) published both platform archives with the `CloudChromium` executable: the Linux runtime reports `CloudChromium 155.0.8052.0` and the macOS archive contains `CloudChromium.app/Contents/MacOS/CloudChromium`. Downloads verified against the per-platform checksums after publication. [Rename evidence](evidence/cloudchromium-product-rename-linux-2026-12-06.md)

Cloud browsing (Spaces, product sidebar, Space-aware command bar) is now off by default and must be enabled from the new `chrome://settings/labs` page; `--enable-cloud-browsing` keeps tests and automation unaffected. [Labs evidence](evidence/cloud-browsing-labs-linux-2026-12-09.md)

The [v2026-12-09 Linux release artifact](https://github.com/W3DevTech/cloud-chromium/releases/download/v2026-12-09/cloud-chromium-v2026-12-09-linux-x86_64.tar.gz) was verified to render the Labs page with the Cloud browsing toggle off by default; the macOS archive publishes from the same release run.

With Cloud browsing on, windows now use the Spaces layout: a full-height sidebar with pinned tiles and vertical tabs, a collapsed state with no rail, a toolbar Spaces button opening an in-window overview of every Space across profiles, Alt+S quick switching, and one visible window per Space with a seamless cross-profile swap. Labs off is stock again (the vertical-tabs default regression is fixed). Agent and cloud Spaces keep rendering while hidden (user decision). Ten new Linux browser tests pass; the 17 failing command bar tests fail identically on the unmodified fork (QA-03). macOS behaviour is unverified. [Spaces layout evidence](evidence/spaces-layout-linux-2026-12-10/README.md)
