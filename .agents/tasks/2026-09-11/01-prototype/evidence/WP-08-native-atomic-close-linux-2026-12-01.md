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
