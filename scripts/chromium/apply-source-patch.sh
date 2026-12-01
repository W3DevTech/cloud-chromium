#!/usr/bin/env bash
# Apply the project's native changes to the exact public Chromium base.
set -euo pipefail
repo="$(git rev-parse --show-toplevel)"
fork="$repo/deps/chromium"
patch="$repo/scripts/chromium/macos-source.patch"
base=f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1
if [[ "$(git -C "$fork" rev-parse HEAD)" != "$base" ]]; then
  echo "Initialize deps/chromium at the revision recorded by the public repository." >&2
  exit 1
fi
if git -C "$fork" apply --reverse --check "$patch" >/dev/null 2>&1; then
  exit 0
fi
git -C "$fork" apply --check "$patch"
git -C "$fork" apply "$patch"
