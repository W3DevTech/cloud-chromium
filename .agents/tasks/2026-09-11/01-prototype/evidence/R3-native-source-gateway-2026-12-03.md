# Paired native source transfer gateway

Ran on the approved x86-64 Linux worker on December 3, 2026 (CET). Outer revision `f4470229281cf2ed2629d298b0e6af91c2ce6ef0`. Bun 1.4.2.

| Command | Expected result | Actual result | Exit |
| --- | --- | --- | --- |
| `bun run typecheck` | All outer sources and tests typecheck | Passed | 0 |
| `bun test ./services/control-plane/test/chromium-transfer.test.ts ./services/control-plane/test/native-control-ack.test.ts` | Authenticated native polling and the transfer coordinator preserve the selected source and confirm a ready destination before close | 35 passed, 287 assertions | 0 |

The gateway test signs in with a deterministic identity provider and exchanges the transfer, command poll and acknowledgement payloads with the product handler. The browser peer and worker tabs in this test are simulated. The source URL originates in the authenticated browser's selected-document snapshot. A second start shares the existing transaction. Cancellation, document change, privileged URL, binding replacement and a lost close acknowledgement each have a regression test. The lost acknowledgement test recovers the completed transfer using a matching closed-document receipt. Both internal transfer commands are rejected by the ordinary SDK command endpoint.

The existing local-source CLI smoke and the existing attached-viewer move start from different interfaces. Acceptance still requires the packaged product UI to select an ordinary tab in a paired local Space, reopen it on the Linux destination, verify readiness and close the original document. The Mac journey must exercise that UI over the private worker connection.
