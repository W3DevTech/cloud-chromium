#!/usr/bin/env bash
# Informational packaged-app check for the unstamped zip a build just made.
# Run it as its own workflow step AFTER the package has been uploaded (never
# inside the build script, whose time budget it would eat). It cannot fail the
# job: any failure or timeout becomes a warning. The release job's stamp-macos
# step repeats the check on the shipped zip and blocks there.
#
# Usage: macos-package-check-informational.sh <zip> <report-dir> [timeout-seconds]
# Env:   CLOUDCHROMIUM_TEST_SCRIPT overrides the checker (tests only)
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
zip="$1"; reports="$2"; limit="${3:-1200}"
checker="${CLOUDCHROMIUM_TEST_SCRIPT:-$here/test-macos-package.sh}"
CLOUDCHROMIUM_REQUIRE_RELEASE_STAMP=0 bash "$checker" "$zip" "$reports" &
pid=$!
( sleep "$limit" </dev/null >/dev/null 2>&1; echo "::warning title=Packaged macOS app check timed out::stopped after ${limit}s" >&2; kill "$pid" 2>/dev/null ) &
dog=$!
if wait "$pid"; then
  echo "Packaged macOS app check passed"
else
  echo "::warning title=Packaged macOS app check failed::the zip did not pass infra/ci/test-macos-package.sh; the release job blocks on it. Reports are in $reports"
fi
kill "$dog" 2>/dev/null || true
wait "$dog" 2>/dev/null || true
exit 0
