#!/usr/bin/env bash
# Test the exact Linux archive that ships: unpack it into a new directory,
# check the files against SHA256SUMS, compute the highest glibc version it
# needs, then open the unpacked browser under xvfb and prove a page renders and
# that every process exits (infra/ci/smoke-packaged-browser.py).
#
# Usage: check-linux-package.sh <final.tar.gz> <report-dir>
# Writes <report-dir>/linux-glibc.txt (the bare highest GLIBC version),
# smoke-report.json and, on failure, the browser log.
# Env:   CLOUDCHROMIUM_SMOKE_ARGS  extra launcher arguments (tests only)
set -euo pipefail

archive="$1"
reports="$2"
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
test -s "$archive" || { echo "FAIL: $archive is missing or empty" >&2; exit 1; }
mkdir -p "$reports"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
mkdir "$work/package"
tar -xzf "$archive" -C "$work/package"
cd "$work/package"

(sha256sum --strict --check --quiet SHA256SUMS) || { echo "FAIL: files do not match SHA256SUMS" >&2; exit 1; }
test -f cloudchromium-release.json || { echo "FAIL: the package carries no release identity" >&2; exit 1; }
test -x CloudChromium || { echo "FAIL: CloudChromium is not executable" >&2; exit 1; }

python3 -I "$here/check-linux-glibc.py" "$work/package" --write "$reports/linux-glibc.txt"

command -v xvfb-run >/dev/null || { echo "FAIL: xvfb-run is not installed" >&2; exit 1; }
# shellcheck disable=SC2086
python3 -I "$here/smoke-packaged-browser.py" --exe "$work/package/CloudChromium" --root "$work/package" \
  --xvfb --no-sandbox --label linux --report "$reports/smoke-report.json" --save-crashes "$reports/crashes" \
  ${CLOUDCHROMIUM_SMOKE_ARGS:-}
echo "Linux package check passed: glibc $(cat "$reports/linux-glibc.txt") needed, page rendered, all processes exited"
