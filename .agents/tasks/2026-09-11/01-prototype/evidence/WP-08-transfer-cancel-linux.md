# Cancelling a move during destination navigation

On December 1, 2026 UTC, the Linux x86_64 development worker ran two isolated Chromium profiles with a synthetic HTTP site. The destination profile's site response was held while a separate Bun CLI process requested cancellation through the authenticated control-plane endpoint. The executable SHA-256 was `d82389eab03a3e113c1b83b96a9081c01a52794942d7ee1461017617ad5279a3`. The control-plane revision and tests are in the commit containing this record.

| Command | Expected and observed | Exit |
| --- | --- | --- |
| `CLOUD_CHROME_TEST_CHROME_BINARY=<fork executable> bun test ./services/control-plane/test/standalone-transfer-http.test.ts` | 1 test passed, 35 assertions. Stale source epoch returned HTTP 409. The valid cancellation returned a retained-source receipt. The source page still existed after destination navigation resumed. The in-flight request, a replay and a receipt read after service restart returned the same cancellation. | 0 |
| `bun test ./services/control-plane/test/chromium-transfer.test.ts ./services/control-plane/test/transfers.test.ts` | 25 tests passed, 103 assertions, including refusal to acknowledge cancellation once the source close has started. | 0 |
| `bun test ./apps/cli/test/main.test.ts` | 7 tests passed, 21 assertions, including a required transfer ID and nonzero exit when a completed move receives a cancellation request. | 0 |
| `bun run typecheck` | TypeScript check passed. | 0 |

This Linux run verifies cancellation before source closure. Packaged Mac-to-Linux transfer and atomic source closure still require their own evidence.
