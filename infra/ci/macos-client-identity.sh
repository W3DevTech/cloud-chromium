#!/usr/bin/env bash
# Verify and execute the Mach-O slice selected for this acceptance run.
set -euo pipefail
binary=${1:?expected a browser executable}
architecture=${2:?expected arm64 or x86_64}
case "$architecture" in arm64|x86_64) ;; *) exit 2 ;; esac
test "$(uname -sm)" = "Darwin $architecture"
test -x "$binary"
lipo "$binary" -verify_arch "$architecture"
slices=$(lipo -archs "$binary")
version=$(arch "-$architecture" "$binary" --version)
test -n "$version"
digest=$(shasum -a 256 "$binary" | cut -d' ' -f1)
jq -n --arg architecture "$architecture" --arg slices "$slices" --arg version "$version" --arg sha256 "$digest" \
  '{architecture:$architecture, slices:($slices | split(" ")), version:$version, executableSha256:$sha256}'
