# Paired native source transfer gateway

Ran on the approved x86-64 Linux worker on December 3, 2026 (CET). Outer revision `f4470229281cf2ed2629d298b0e6af91c2ce6ef0`. Bun 1.4.2.

| Command | Expected result | Actual result | Exit |
| --- | --- | --- | --- |
| `bun run typecheck` | All outer sources and tests typecheck | Passed | 0 |
| `bun test ./services/control-plane/test/chromium-transfer.test.ts ./services/control-plane/test/native-control-ack.test.ts` | Authenticated native polling and the transfer coordinator preserve the selected source and confirm a ready destination before close | 35 passed, 287 assertions | 0 |

The gateway test signs in with a deterministic identity provider and exchanges the transfer, command poll and acknowledgement payloads with the product handler. The browser peer and worker tabs in this test are simulated. The source URL originates in the authenticated browser's selected-document snapshot. A second start shares the existing transaction. Cancellation, document change, privileged URL, binding replacement and a lost close acknowledgement each have a regression test. The lost acknowledgement test recovers the completed transfer using a matching closed-document receipt. Both internal transfer commands are rejected by the ordinary SDK command endpoint.

The existing local-source CLI smoke and the existing attached-viewer move start from different interfaces. Acceptance still requires the packaged product UI to select an ordinary tab in a paired local Space, reopen it on the Linux destination, verify readiness and close the original document. The Mac journey must exercise that UI over the private worker connection.

## Full Linux regression

A clean checkout of outer `6da177b83108c9eea16a21ef78e798b60165e832` ran `CLOUD_CHROME_TEST_REQUIRE_ATOMIC_MOVE=1 bash scripts/verify-linux.sh <private-evidence-directory>` starting at 23:58:06 UTC December 2. The approved x86-64 Linux worker used Bun 1.4.2, a disposable Go Dex issuer and staged Chromium 155.0.8052.0 with SHA-256 `f9c88b81ec971eac61ae9b817f616e573e550f18409c078733b4da9e02566373`. TypeScript, outer, real-browser and identity stages each returned 0 as expected. The outer stage passed 238 tests, skipped 24 and recorded 1,334 assertions. The real-browser stage passed 40 tests with 518 assertions, including the conditional source close and independent destination account. The two Dex suites passed with 196 assertions. The staged Linux binary predates the ordinary-tab selection UI.

## Out-of-order cancellation and the native UI candidate

Gateway revision `1232b23` reserves the selected document when Cancel reaches the server before Start. On the approved Linux host, the focused transfer and native-control suites passed 36 tests with 295 assertions and TypeScript checking returned 0. The out-of-order regression verified zero destination allocations and zero close commands, including after replaying Start.

At 00:29 UTC December 3, the Apple Silicon verification workflow started on outer candidate `677055e3992bb5eeacc8859ee0e2561db2cfaf29`. Its native tree is `fd0e832034b591cefcf6f5aa29742f448cc8b11d`. The combined native patch has SHA-256 `589d4ce28e80225a0d9b95a0c72da3ea57eb5a4c4896b91cfd7e13b2ea0a502f`. On Linux, replaying the patch from the pinned fork produced that tree and matched the working source blobs on every path changed by the UI candidate. The workflow compiles the browser handler, conditional-close code, beforeunload test and WebUI. Compiler results and packaged execution are pending. [Hosted Apple Silicon compilation](https://github.com/W3DevTech/cloud-chromium/actions/runs/47003656848).

## Navigation after a dismissed close prompt

The corrected native candidate invalidates a late closure confirmation if a different primary document or URL commits before the selected tab closes. Its test covers an ordinary close, a confirmed beforeunload prompt and a dismissed prompt followed by navigation. Replaying the combined patch on gitlink `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1` produced native tree `0bff3ac0258d22a243b13b60ac84887597f84395` twice, and all 14 changed paths matched the candidate working sources. Patch SHA-256 `3d00ee222f84fe53aac900af0770ee967a92b019a2ace9b9330ad0a7e7fa398b`. [Exact-source Apple Silicon compile](https://github.com/W3DevTech/cloud-chromium/actions/runs/47005451148).

At outer candidate `90027c4`, the Mac and Linux verification commands require `NativePageRuntimeBrowserTest.SourceCloseWaitsForWebContentsDestroyed` to execute and pass. The result check accepted success and rejected missing, skipped, empty and failed results. On the approved Linux host, the actual pinned Siso regression suite (`CLOUD_CHROME_TEST_CHROMIUM_SOURCE=<pinned-checkout> python3 -B infra/ci/test-chromium-build-checkpoint.py`) passed all four cases, exit 0. The package recipe comparison also accepted the exact post-build test addition from the live jobs' committed recipes at `4ac35b1` (Mac) and `114d5a9` (Linux). These checks verify the build continuation and result handling.

On December 3, the approved Linux worker exercised the hosted journey's prerequisites with Bun 1.4.2, a private Go Dex issuer and the earlier staged fork binary `f9c88b81ec971eac61ae9b817f616e573e550f18409c078733b4da9e02566373`. The command was `bun tests/integration/native-login-smoke.ts --local-move-ui-smoke`, harness revision `205d76b`. The expected outcome was an explicit failure on the old binary. Native product sign-in and pairing passed. The SDK seeded account B in the active, human-held cloud destination. The source opened the same website as A, and a physical click established the browser activation required for beforeunload. The command then timed out looking for the ordinary-tab transfer panel, which the older fork lacks. Actual exit 1. The corrected fork must still run this journey through its product UI, destroy the selected source and show the existing B account in the moved tab.
