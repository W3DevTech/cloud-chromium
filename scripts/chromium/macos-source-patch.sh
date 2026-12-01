#!/usr/bin/env bash
# Stage a reproducible snapshot without modifying either repository's index.
set -euo pipefail
repo="$(git rev-parse --show-toplevel)"
fork="$repo/deps/chromium"
base=f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1
scratch="$(mktemp -d)"
trap 'rm -f -- "$scratch/index" "$scratch/index.lock" "$scratch/source.patch"; rmdir -- "$scratch"' EXIT
export GIT_INDEX_FILE="$scratch/index"
git -C "$fork" read-tree HEAD
# Only Chromium product paths and the source/build dependencies they touch.
git -C "$fork" add -u -- chrome content third_party/blink/public/devtools_protocol tools/gritsettings
git -C "$fork" add -- chrome/browser/cloud_chrome/spaces/space_sidebar_browsertest.cc chrome/browser/cloud_chrome/identity chrome/browser/resources/cloud_chrome_remote chrome/browser/ui/webui/cloud_chrome_remote
git -C "$fork" diff --cached --binary --full-index "$base" > "$scratch/source.patch"
git -C "$fork" read-tree "$base"
git -C "$fork" apply --cached --check "$scratch/source.patch"
cat "$scratch/source.patch"
rm -- "$scratch/source.patch"
