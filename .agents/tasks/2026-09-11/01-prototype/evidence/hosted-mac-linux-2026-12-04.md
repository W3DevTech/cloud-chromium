# Packaged Mac and Linux acceptance, December 4, 2026

The full workflow ran on public main at `c54f231e18fc2588f0f5d0111bd63dda855d0ad4`, with fork pin `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`. It used Mac build 47420414380 and Linux build 47049699028. Both Actions runners connected outbound through the disposable WireGuard relay on the approved Linux machine. The Mac verified the Ubuntu SSH host key. The relay and both temporary GitHub environment secrets were removed after the run. [Workflow and jobs](https://github.com/W3DevTech/cloud-chromium/actions/runs/47429835695).

The command was `gh workflow run mac-linux-acceptance.yml -R W3DevTech/cloud-chromium --ref main -f build_only=false -f worker_network=native-wireguard -f network_change_check=true -f viewer_network_profile_check=true -f mac_build_run_id=47420414380 -f linux_build_run_id=47049699028`. The expected outcome was six passing journeys plus route, visible latency and worker measurements. The Mac job exited 1. The Linux verification and hosted worker jobs passed.

| Mac client journey | Exit | Observation |
| --- | ---: | --- |
| Native viewer and worker restart | 1 | Browser sign-in and the authenticated surface succeeded. The initial remote fixture title timed out. The latency, route change and restart checks were not reached. |
| Atomic local-to-worker move | 0 | A normal move completed and replayed. A protected source retained its draft and account, and the destination had one copy. Cancellation during destination navigation preserved the source and replayed. |
| Product HTTPS acceptance | 0 | The Mac client passed Dex PKCE, ACL denial, two-Space account isolation, task execution with Keychain, takeover, worker token expiry, runtime replacement with cookie persistence, WSS reconnect and logout revocation. |
| Native cross-Space drag | 1 | Native pairing did not report an initial control acknowledgement. |
| Two native Spaces and browser restart | 1 | Same pairing timeout before the two-Space control and restart assertions. |
| Registered native local-to-cloud transfer | 1 | Same pairing timeout before native move confirmation and dismissal. |

The approved Linux machine independently hashed the checked reports ZIP from artifact 15892734068. Its SHA-256 matched GitHub's `ec29c602575b62e576b1ff9d3d56081d48b7d95a1cbe9b891a86952b30cca5fc`. The receipt identifies the arm64 executable `8fc85b82564f813d107f077647c1eb4dda7fed1caf9d1ad9acfffb7283ecaddb`. The 55 worker samples peaked at 32 Chromium processes and 5,316,712 KiB summed RSS, which can count shared pages more than once. The hosted worker also passed its team isolation, headless/Xvfb comparison and Space volume checks. [Mac job](https://github.com/W3DevTech/cloud-chromium/actions/runs/47429835695/job/145382406788) · [Worker job](https://github.com/W3DevTech/cloud-chromium/actions/runs/47429835695/job/145382406801).

The placement job failed separately because its GitHub CLI rejected ANSI escape sequences in the job log stream. Replaying `GITHUB_REPOSITORY=W3DevTech/cloud-chromium bash infra/ci/record-hosted-location.sh 47429835695 1 JOB` on approved Linux returned exit 0 for each job and recovered MacCloud westus for the Mac and Azure southcentralus for Ubuntu. No fixture credentials, browser content or raw job logs are included here.

## Second full run

The same dispatch command and package IDs ran on revision `c537fed00babdace3bb14f9a5503bf44c92c95eb`. The placement job succeeded and identified GitHub-hosted MacCloud westus and AWS us-west-2 Ubuntu. The hosted Linux verification and worker jobs passed. The Mac job exited 1. Approved Linux independently downloaded the checked reports ZIP (artifact 15894622774) and verified its SHA-256 `14914e6745125bb4b791ad9546b67774092071684ac7817a60de21be6139c7b5`. [Full run](https://github.com/W3DevTech/cloud-chromium/actions/runs/47433119347) · [Mac log](https://github.com/W3DevTech/cloud-chromium/actions/runs/47433119347/job/145393713228).

| Journey | Exit | Last verified result or failure |
| --- | ---: | --- |
| Native viewer and worker restart | 1 | On the registered Mac viewer, seven visible input samples gave 512 ms p50 and 601 ms p95 against the ordinary 1,000 ms threshold. Trusted composition passed. Explicit clipboard paste and buffer clearing timed out before the shaped-link and restart phases. |
| Atomic local-to-worker move | 0 | All CLI transfer, retention and replay checks passed again. |
| Product HTTPS acceptance | 0 | Signed-in identity, worker authority, two-Space isolation, reconnect and revocation passed again. |
| Native cross-Space drag | 1 | Reordering and closing a tab preserved the other profile and target. The drag did not produce the expected accessible confirmation. |
| Two native Spaces and browser restart | 1 | The run reached the post-restart profile selection at line 1082. The earlier awaited S2, S3 and A3 assertions had completed. Opening the expected on-disk profile through the sidebar timed out. |
| Registered native local-to-cloud transfer | 0 | The signed-in Mac confirmed a protected move and closed only the selected source. Dismissing a second move preserved the tab, unsaved draft and original account. Each move opened exactly one tab under the destination's account. |

**Key results established.** S2 observed trusted human input in A concurrent with an SDK operation in B and checked foreground focus. S3 held a B command in flight, took B over, then released and rejected the queued command. A continued receiving trusted input, and B's explicit regrant used a fresh observation. A3 denied the other Space, raw protocol and evaluate requests and fenced the former agent. Separate Mac native tests verified the OS input gate. These assertions run sequentially before the restart call. R3 passed both the CLI and the registered native UI journeys. The later sidebar failure leaves restart acceptance open. [Executed two-Space assertions](https://github.com/W3DevTech/cloud-chromium/blob/c537fed00babdace3bb14f9a5503bf44c92c95eb/tests/fixtures/native-two-space-journey.ts#L284-L635) · [Native Mac input evidence](native-build-checkpoints-2026-12-02.md#hosted-mac-native-suite-passes-on-december-4).

## Signed identity-token rejection on approved Linux

On December 4 the approved x86-64 Linux worker ran `bun test ./packages/identity/test` at revision `1f483ed2fe34644057696034421d4c5c934657b3` with Bun 1.4.2. The OIDC adapter was expected to reject a correctly signed synthetic ID token from another issuer and a correctly signed token whose expiry had passed. Both cases returned `LOGIN_CODE_INVALID`. The two-file suite passed all four tests with 71 assertions, exit 0. `bun run typecheck` exited 0. These are adapter-level checks. The hosted runs above exercised browser sign-in and the separately provisioned Dex issuer.

## Third full run

GitHub Actions ran the same two packages and six journeys at `75cc85001fec731e67a780512fccb696dd36e307`. The approved Linux machine verified artifact 15896857004 against GitHub's SHA-256 `762952d333816acce4ff6760beabdbef910acfe52aff76e29f146fc142cc48cc`. All six rows match the dispatched revision. The Linux verification, hosted worker and placement jobs succeeded. The Mac job exited 1. [Run and artifacts](https://github.com/W3DevTech/cloud-chromium/actions/runs/47438129765) · [Mac job](https://github.com/W3DevTech/cloud-chromium/actions/runs/47438129765/job/145410688892).

**R2 passed.** Selecting remote text kept the Mac clipboard sentinel intact. Explicit copy placed the expected bytes on the Mac clipboard, and explicit paste delivered the typed text to the worker while leaving the Mac clipboard unchanged. The worker observed no host clipboard copy/paste events. The native file chooser uploaded the selected file byte-for-byte, the download panel saved the expected bytes at the selected path, and changing documents cleared the chooser and revoked the prepared download URL. These checks complement the Linux fork's per-Space cookie, file-size and same-origin download checks, and the hosted two-team denial of foreign file downloads. [Mac file checks](https://github.com/W3DevTech/cloud-chromium/blob/75cc85001fec731e67a780512fccb696dd36e307/tests/integration/native-login-smoke.ts#L1330-L1441) · [Per-Space download assertions](https://github.com/W3DevTech/cloud-chromium/blob/75cc85001fec731e67a780512fccb696dd36e307/tests/integration/chromium-file-download.test.ts#L116-L135) · [Hosted team isolation](https://github.com/W3DevTech/cloud-chromium/blob/75cc85001fec731e67a780512fccb696dd36e307/tests/integration/dex-hosted-cloud-space-isolation.test.ts#L158).

The registered viewer passed the 1,000 ms ordinary visible-input gate with 501 ms p95. The bandwidth profile measured 472 ms p50 and 622 ms p95 at 1,024 kbit/s, 50 ms added delay and 0.5% configured loss. The traffic counters recorded 1,537 packets and five drops. The adjacent unshaped p95 measurements were 446 ms and 516 ms.

The atomic move, product HTTPS and registered native move journeys again exited 0. The viewer journey exited 1 after the file checks when Quartz rejected a sidebar click coordinate. Cross-Space drag exited 1 without a visible confirmation; neither original profile window was frontmost at timeout. The two-Space journey reopened both matching on-disk profiles after restart, then exited 1 waiting for A's pairing acknowledgement. The viewer route change and restart phases remain unverified.

## Operator-configured Dex accounts on approved Linux

On December 5 (Europe/Berlin), the local issuer source published at `f097559` ran on the approved x86-64 Linux machine with a private operator-supplied account file. Two invocations of `bash services/auth-server/start-local.sh <fresh-state-dir>` with the same issuer URL and account returned identical owner subjects across a container stop/restart. The native `tests/integration/native-login-smoke.ts` run exited 0 after browser sign-in, a state-checked callback, registered viewer access and explicit logout. The real Dex product identity suite passed 117 assertions. [Local issuer and reproduction instructions](../../../../../services/auth-server/README.md).

The native client in this compatibility check was an earlier Linux build with executable SHA-256 `67501d00398848076a6dce45c3fcb1fc13c26aa1db901f037e8044a8cd99c28a`. The private native and identity test logs have SHA-256 `4d88620171f2cd5bbb64ca785c4a3db6089b0d3638a15bf0045c79c3d03123ce` and `1ee4cb81bbfd3dd2ccc97f4b5b7c2406b49d80188e63c88ee8f87ca3dc35e2fd` respectively. The test used the local project issuer. Production account storage and issuer deployment remain open.

## Fourth full run

GitHub Actions ran the six signed-in journeys at `c6a9a69ec77be5852f8e87b2f3b10ba64c365728` with the same verified packages. The Mac in MacCloud westus reached Ubuntu in Azure centralus over WireGuard. The approved Linux machine matched the six-file results ZIP against GitHub's SHA-256 `f7809985be7fd36298327397f31691ffc6cc54c87dc53d595eb9adcca2b3f387` and the placement ZIP against `10fe28cec9ee514cd20fd25317f49f6f712b7c320b1d8d35f8a7bc79337a9dd4`. Linux verification, hosted worker and placement passed. The Mac job exited 1. [Full run](https://github.com/W3DevTech/cloud-chromium/actions/runs/47441892451) · [Mac log](https://github.com/W3DevTech/cloud-chromium/actions/runs/47441892451/job/145423923031).

| Signed-in journey | Exit | Observed outcome |
| --- | ---: | --- |
| Native viewer and worker restart | 0 | Sidebar switching isolated local and remote input. Human takeover fenced the SDK. Switching WireGuard routes restored the same page and runtime in 2,544 ms, and a trusted click reached it. Restarting the worker fenced the prior generation. Fresh login restored viewer input. |
| Atomic local-to-worker move | 0 | Move, protected-source retention, cancellation and replay passed. |
| Product HTTPS acceptance | 1 | The guest saw a nonempty Space list after the preceding viewer and restart journey. Team visibility after restart requires diagnosis. |
| Native cross-Space drag | 1 | Reordering and closing within A passed. During the cross-Space drag, the source tab detached into another window and the destination confirmation was absent. |
| Two native Spaces and browser restart | 1 | Two-Space control, takeover and regrant passed. Both profiles reattached, but the owner pages command for A returned a failed receipt. |
| Registered native local-to-cloud transfer | 0 | Confirm and dismiss both operated on the selected source and used the destination account. |

**R1 passed.** Seven ordinary visible-input samples measured 443 ms p50 and 608 ms p95 against the 1,000 ms threshold. With 1,024 kbit/s bandwidth, 50 ms added delay and 0.5% configured loss, p50 was 606 ms and p95 was 637 ms. The two adjacent unshaped trials measured 560 ms and 624 ms p95. The resource report contains 100 samples with a peak summed browser-process RSS of 2,757,952 KiB. C4 remains open until the Mac also passes product isolation after the viewer restart.

### Fourth-run follow-up

The hosted HTTPS guest used the same principal that the preceding viewer journey had explicitly granted Space access. Logging out of the viewer preserved that grant as designed. At `0945689`, the viewer journey explicitly revoked its temporary grant and checked the Space disappeared from the agent's list. The HTTPS journey still requires an empty list for the unassigned principal. A fresh Go Dex and native Linux viewer run completed with exit 0 on the approved machine after the correction. The updated Mac restart check at `d30cf2f` uses each profile's reauthenticated session and observes current-generation control authority before issuing the original command and checking its actual pages. [Hosted isolation and restart rerun](https://github.com/W3DevTech/cloud-chromium/actions/runs/47446645285).

The fix at `53d7f530d647a0743f06527a2ad33c5dc741b8fa` keeps a native drag target active as the pointer crosses the empty part of the Space sidebar. Only another local Space row is eligible to accept the drop. The focused browser test covers the gap, exiting the sidebar and the row's eligibility. The full native patch SHA-256 is `a68a7aa26253c18d8098f3837542b95a7ffcd7dc7719047481c918e4b0463a25`. An ordinary apply and reverse check passed against the pinned fork's touched paths on approved Linux, and the staged source tree was `5d8d329c78a839c5ff3c0f9a6036e07fbaafb7c0`. These source checks precede native verification. [New Mac and Linux package builds](https://github.com/W3DevTech/cloud-chromium/actions/runs/47446954874).

## Fifth full run

GitHub Actions exercised the verified Mac and Linux packages at outer revision `d30cf2f`. Four of six Mac journeys passed. The Linux verification, hosted worker and placement jobs succeeded. The approved Linux machine verified the reports ZIP against GitHub's SHA-256 `b1f2d41710249596164d9cc1434dfa57bbc954ccabe5d8eac74b24aeff665cae`. [Full run](https://github.com/W3DevTech/cloud-chromium/actions/runs/47446645285) · [Mac log](https://github.com/W3DevTech/cloud-chromium/actions/runs/47446645285/job/145439580767).

| Mac journey | Exit | Observed outcome |
| --- | ---: | --- |
| Native viewer and worker restart | 0 | Visible-input latency was 800 ms p95 on the ordinary route and 654 ms p95 under shaping. Switching private routes restored the same page in 2,549 ms. After a worker restart, the viewer accepted fresh sign-in and trusted input. |
| Atomic local-to-worker move | 0 | Move, protected-source retention, cancellation and replay passed. |
| Product HTTPS acceptance | 0 | The viewer released its temporary SDK membership. The unassigned principal saw no Spaces. Two worker profiles kept separate same-origin accounts. Replacement preserved cookies and rejected the old worker credential. Removing membership closed a live stream. |
| Native cross-Space drag | 1 | On the earlier package, the tab detached into a third window before the confirmation appeared. The new browser source has its own pending build and gesture check. |
| Two native Spaces and browser restart | 1 | Both sessions saw restored control authority. A's first pages command returned `NOT_AUTHORIZED`. |
| Registered native local-to-cloud transfer | 0 | Confirmation and dismissal preserved destination account scope. |

**C4 passed.** The Mac ran in GitHub MacCloud westus and the Ubuntu worker in AWS us-west-2. The placement archive SHA-256 was `762064e93431fdc83e00ef10533c53e3a1270e747290c1a9fdebfedb80be902b`. Five independent route checkpoints and 106 worker resource samples passed validation. Peak summed browser RSS was 5,408,148 KiB, peak browser process count 33, and peak summed CPU time 36.73 s. The separate render archive verified headless sandboxed rendering (800 × 600, twelve distinct frames). The volume check accepted both matching Space volumes, rejected swapped volumes and reopened both after restoration. Render and volume archive SHA-256 values were `492403815f1ad23768067c81be75bed64db16a4dc6f43f6c2413d37484fb7b3f` and `d7da6b5415f6ab7ad7a599570d059d67e72d7d6e54e36db06277cecc29d2d957`.

### Restored profile authority on approved Linux

On December 5, the approved x86-64 machine ran `dbus-run-session -- bun tests/integration/native-login-smoke.ts --two-space-smoke` with Xvfb, the real Go Dex operator issuer and the published Linux executable `65538d1ec85307a8189252b354f0a9f7feee4141d835fe7315a991259cd5c6f2`. The two-Space journey source SHA-256 was `949a36746382738227860423c1288ca03c504701955a256f5d84bb2daeb7a5b7` (published at `8e23bab`). The first invocation omitted the private issuer CA and failed discovery. Once the CA was trusted, the next attempt read Local State before the two native bindings were persisted. The corrected check waited for those same two bindings.

The final run exited 0. Both human-owned profiles received trusted input after restart and the agent-only SDK command was denied. The authorized user then explicitly restored B's agent lease. A fresh accessibility observation and subsequent SDK navigation succeeded in B while A remained isolated. The private success log SHA-256 was `f9b6aa26dd0dedf7424f42c3e07be312cdbb794ef74ff1fd06b31a771a62a696`. Hosted macOS must still execute the corrected journey.
