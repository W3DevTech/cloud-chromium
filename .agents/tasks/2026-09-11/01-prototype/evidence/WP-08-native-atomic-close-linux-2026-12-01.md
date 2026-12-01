# WP-08 native atomic source close: Linux

- Date: 2026-12-01 (Europe/Berlin)
- Platform: Ubuntu 24.04, x86_64, Linux 6.8.0-136-generic
- Chromium source revision: `865762b814787c735817046177fc5ba300674b8a`
- Dirty source identity: `git diff HEAD --binary` SHA-256 `bd9cc6c701859d04f4ef64ff87e2ba9e7973ee579c3c9ad7730301f230246fd6`; sorted untracked-file content manifest SHA-256 `7b56191afd030d1a8f9fd172fceb89fba0fe0184b3ca72e0285c2d6a1b79fc40`.
- Build artifact: `deps/chromium/out/WP07-R1-Coherent/content_browsertests`, linked 2026-12-01 23:01 CET.

## Build

The shared Siso `content_browsertests` build completed successfully. The final incremental build after the test synchronization edit used:

```sh
third_party/siso/cipd/siso ninja -quiet -heartbeat_period=30s -local_jobs 16 -remote_jobs 0 -C out/WP07-R1-Coherent content_browsertests
```

Exit status: `0`.

## Test

Expected: stale document identity and mismatched URL do not close the target; the matching browser document identity and committed URL close it atomically.

```sh
xvfb-run -a deps/chromium/out/WP07-R1-Coherent/content_browsertests --no-sandbox --gtest_filter=DevToolsProtocolTest.CloseTargetIfUnchangedUsesBrowserDocumentIdentity --test-launcher-jobs=1
```

Actual: `1` test passed, `0` failed, exit status `0` (3.2 s test time; 4.7 s launcher time). Xvfb supplied an isolated display. `--no-sandbox` was required because this runner executes as root.

The first run against the newly linked binary failed at the final close because `Target.createTarget` still had a pending `about:blank` navigation entry. The atomic primitive correctly rejected that state. The browser test now waits for the created target's load to stop before checking the exact-close case; the rerun passed. A separate launch without `--no-sandbox` exited before the test because Chromium refuses root without that flag.

## Evidence limits

This verifies the browser-side `Target.getDocumentIdentity` and `Target.closeTargetIfUnchanged` protocol primitive on Linux. It does not verify the TypeScript coordinator's end-to-end close against a patched Chrome, nor the macOS native input or hosted Mac flow.

An independent rerun used the same binary and filter with `--test-launcher-retry-limit=0` and `--test-launcher-summary-output`. One case passed, exit 0. The Linux native verification script now requires that exact case to appear and succeed in each iteration. A check using an absent case failed as expected, exit 1. [Redacted launcher result](native-atomic-close-result.json).

## Two-browser product transfer on the rebuilt Linux fork

December 1, 2026 UTC, Linux x86_64, Bun 1.4.2. The rebuilt Chromium executable SHA-256 was `ecf77577bb68fa60c90d59299fd3bd551aafc98b3302a5f0997f1b3f17a766ca`. Before the fix, the CLI returned a partial receipt for the only source tab with reason `transfer_source_last_tab_retained`. The real HTTPS control run on outer revision `44920ea` reproduced this with the browser's document identity present. Bun 1.4.2 also replaced a receipt field with an asymmetric matcher inside a test assertion. The regression test now checks the phase directly.

With the fixes in the commit containing this record, run:

```sh
CLOUD_CHROME_TEST_CHROME_BINARY=/path/to/rebuilt/chrome CLOUD_CHROME_TEST_REQUIRE_ATOMIC_MOVE=1 \
  bun test services/control-plane/test/standalone-transfer-http.test.ts \
    services/control-plane/test/chromium-transfer-real.test.ts \
    services/control-plane/test/standalone-remote-move-real.test.ts
```

All three suites passed, 73 assertions, exit 0. The CLI moved the only local tab to a second real browser over pinned HTTPS. After destination readiness, the source atomically closed the selected document and kept its Space open with one new blank tab. The other cases verified independent destination identity, preservation on cancellation, receipt replay, and navigation and takeover fencing. On the older compatibility executable (`d82389eab03a3e113c1b83b96a9081c01a52794942d7ee1461017617ad5279a3`), the coordinator and separate-browser HTTPS suites passed 34 assertions, exit 0, with source retention as required. Hosted Mac-to-Linux transfer is pending.
