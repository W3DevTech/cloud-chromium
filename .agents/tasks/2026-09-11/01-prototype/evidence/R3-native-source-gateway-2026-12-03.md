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
