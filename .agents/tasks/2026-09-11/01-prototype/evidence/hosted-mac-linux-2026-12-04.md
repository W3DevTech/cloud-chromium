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
