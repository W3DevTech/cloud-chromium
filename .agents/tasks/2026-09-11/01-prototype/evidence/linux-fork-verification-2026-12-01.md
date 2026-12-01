# Linux verification with the rebuilt Chromium fork

The run started at 23:39:34 UTC on December 1, 2026 on the approved Linux machine. The host ran Ubuntu 24.04 LTS, x86_64, kernel 6.8.0-136-generic and Bun 1.4.2.

The outer checkout was clean at `94f2c8aa8bd2e8b16dbdd6a1ec8502d6b2af6322`. The external local build reported Chromium 155.0.8052.0. Its executable SHA-256 was `ecf77577bb68fa60c90d59299fd3bd551aafc98b3302a5f0997f1b3f17a766ca`. The public checkout's gitlink and patch identify the hosted build inputs separately. [Local fork build and atomic-close evidence](WP-08-native-atomic-close-linux-2026-12-01.md).

With the Go Dex test issuer, test account file, and issuer CA configured as described in the auth-server README, the command was:

```sh
CLOUD_CHROME_TEST_REQUIRE_ATOMIC_MOVE=1 \
  CLOUD_CHROME_TEST_CHROME_BINARY="$fork_output/chrome" \
  bash scripts/verify-linux.sh /tmp/cc-dec02-full-rebuilt-94f2c8a
```

| Check | Expected | Observed | Exit |
| --- | --- | --- | --- |
| TypeScript | Typecheck the outer workspace | Passed | 0 |
| Outer suites | Pass the enabled package and integration tests | 206 passed, 21 skipped, 1,079 assertions | 0 |
| Linux browser suites | Exercise real profiles, CLI Tasks, frame references, files, viewer input, URL transfer and crash recovery | 34 passed across 15 files, 464 assertions. The CLI moved the active tab to a separate browser over pinned HTTPS. After a forced exit the manager reopened isolated profiles and fenced the old generation. | 0 |
| Product identity | Enforce per-Space membership, cross-team isolation and logout with real Dex sessions | 2 passed, 117 assertions | 0 |

All browser processes in this run were on Linux. The registered Mac viewer, native sidebar and cross-host journey have separate acceptance checks.
