#!/usr/bin/env bash
# Test the exact Linux archive that ships: unpack it into a new directory,
# check the files against SHA256SUMS, then the `cloudchromium` program (present and
# running while infra/machine/release-switch.txt says `on`, absent while it says
# `off`), compute the highest glibc version the files need, then open the unpacked
# browser under xvfb and prove a page renders and that every process exits
# (infra/ci/smoke-packaged-browser.py), and ask it for its version.
#
# It runs what the package holds, so release.yml gives the job that runs it no
# secrets and no write token.
#
# Usage: check-linux-package.sh <final.tar.gz> <report-dir>
# Writes <report-dir>/linux-glibc.txt (the bare highest GLIBC version),
# smoke-report.json and, on failure, the browser log.
# Env:   CLOUDCHROMIUM_SMOKE_ARGS  extra launcher arguments (tests only)
#        CLOUDCHROMIUM_MACHINE_SWITCH  another switch file (tests only)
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

# shellcheck source=machine-program-switch.sh
source "$here/machine-program-switch.sh"
machine_switch="$(machine_program_switch "$here")"
if [[ "$machine_switch" == off ]]; then
  [[ ! -e cloudchromium && ! -L cloudchromium ]] || { echo "FAIL: the package has a cloudchromium program, which is not released yet" >&2; exit 1; }
else
  # Listed, so that an install notices a damaged one, and able to say which release it is beside.
  test -x cloudchromium || { echo "FAIL: the package has no cloudchromium program" >&2; exit 1; }
  grep -qE '^[0-9a-f]{64}  (\./)?cloudchromium$' SHA256SUMS || { echo "FAIL: cloudchromium is not listed in SHA256SUMS" >&2; exit 1; }
  tag="$(python3 -I -c 'import json; print(json.load(open("cloudchromium-release.json"))["tag"])')"
  # The program gets none of this environment.
  said="$(env -i HOME="$work" PATH=/usr/bin:/bin timeout 30 ./cloudchromium version)" || { echo "FAIL: cloudchromium does not run" >&2; exit 1; }
  [[ "$said" == "$tag" ]] || { echo "FAIL: cloudchromium says it is $said, the package is $tag" >&2; exit 1; }
fi

python3 -I "$here/check-linux-glibc.py" "$work/package" --write "$reports/linux-glibc.txt"

command -v xvfb-run >/dev/null || { echo "FAIL: xvfb-run is not installed" >&2; exit 1; }
# shellcheck disable=SC2086
python3 -I "$here/smoke-packaged-browser.py" --exe "$work/package/CloudChromium" --root "$work/package" \
  --xvfb --no-sandbox --label linux --report "$reports/smoke-report.json" --save-crashes "$reports/crashes" \
  ${CLOUDCHROMIUM_SMOKE_ARGS:-}
env -i HOME="$work" PATH=/usr/bin:/bin timeout 30 "$work/package/CloudChromium" --version \
  || { echo "FAIL: CloudChromium --version fails" >&2; exit 1; }
echo "Linux package check passed: glibc $(cat "$reports/linux-glibc.txt") needed, page rendered, all processes exited"
