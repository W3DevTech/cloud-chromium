# S3 post-takeover human input — Linux

## Result

After the native browser acknowledged human takeover of Space B, the signed-in
two-Space journey delivered a new physical keyboard suffix to Space A's
already-focused input field. The test required A's OS window and DOM input to
remain focused, the fixture title/value to contain the exact suffix, every new
input event to be trusted, and B's title and URL to remain unchanged. The full
journey passed, including regrant and browser-process restart.

This is Linux evidence only. It does not claim macOS execution.

## Identity and environment

- Date: 2026-12-03 UTC.
- Outer harness base: public commit `253ba45`.
- Outer implementation commit: `06f1d29532ea237b39c66df6d3ff1ab749d26961`.
- Platform: Linux x86_64; Bun 1.4.2.
- Native executable: `/data/cc-dec02-incremental.XB5RB1/cross-space-verified-075502/bundle-focus/chrome`.
- Native executable SHA-256: `82b98f677316be411aaeae87e473809979b0d83571d6ed7649c9f874432405a9`.
- Staged build provenance: target `//chrome:chrome`, GN `2561 (0625da07ece7)`, fork `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`, tracked fork diff SHA-256 `9bb24538eed75acac9bcdf34f0d2a92801455b6cb93ae0c0e73c2a25da88028f`, untracked native feature source SHA-256 `df98c4f8455c8e10a17676dfb54bb5145ae75cd942ea5f2a62511f457a5a8889`. Its provenance records outer source `cbf3fb9667039843586f5af9e36d52fdf9644ebc` plus tracked and untracked dirty-source fingerprints; this is the approved staged Linux bundle, not a clean build of this evidence commit.
- Dex: fresh temporary fixture on `https://127.0.0.1:49821/dex`; credentials and certificate remained under `/tmp/cc-s3-posttakeover-run/dex` and were not copied into evidence.
- Browser profile and Xvfb display: created by the native-login test in its mode-0700 temporary directory; the X11 driver was compiled and invoked by `spaceWindowInput` for trusted OS input.

## Change

`exerciseNativeTwoSpaceJourney` now records B's title/URL, confirms A's field
still contains the earlier physical text and remains `document.activeElement`,
checks that A remains the focused OS window, then types `-s3-after-takeover`
without a CDP focus operation, click, or DOM value reset. It checks the exact
resulting A title/value, that newly recorded input events are trusted, and that
B's title/URL and A's OS focus are unchanged. The caller's PASS line now names
this post-takeover check.

## Validation

1. `bun run typecheck` — exit 0.
2. `git diff --check` — exit 0 before commit.
3. Signed-in native journey:

   ```sh
   dbus-run-session -- env \
     CLOUD_CHROME_TEST_CHROME_BINARY=/data/cc-dec02-incremental.XB5RB1/cross-space-verified-075502/bundle-focus/chrome \
     CLOUD_CHROME_TEST_DEX_ISSUER=https://127.0.0.1:49821/dex \
     CLOUD_CHROME_TEST_DEX_CREDENTIALS=/tmp/cc-s3-posttakeover-run/dex/credentials.json \
     CLOUD_CHROME_TEST_DEX_CA=/tmp/cc-s3-posttakeover-run/dex/issuer.crt \
     NODE_EXTRA_CA_CERTS=/tmp/cc-s3-posttakeover-run/dex/issuer.crt \
     bun tests/integration/native-login-smoke.ts --two-space-smoke
   ```

   Expected: native Dex sign-in, two local profiles, concurrent A input and B
   SDK navigation, acknowledged takeover, stale B rejection, trusted A input
   after takeover with B unchanged, explicit regrant/fresh AX observation, and
   browser-process restart. Actual: all passed; exit 0.

   Retained sanitized stdout: `S3-post-takeover-human-input-linux-2026-12-03.log`,
   SHA-256 `dac00725d206b72a5ded63408ff451913d40d08e9b1169395e1ab3baac7a1811`.

An initial run without `dbus-run-session` exited 1 during local Space creation
because AT-SPI could not connect to a session accessibility bus. It stopped
before the new assertion. Re-running inside a private D-Bus session activated
AT-SPI and completed successfully; this was harness setup, not a product test
failure.
