#!/usr/bin/env bash
# Check that scripts/chromium/macos-source.patch applies strictly to the
# fork revision pinned by deps/chromium (the gitlink), without a full checkout.
# Runs from any directory inside the repository. Needs git and python3 only.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(git -C "$here" rev-parse --show-toplevel)"
patch="$repo/scripts/chromium/macos-source.patch"
url="$(git config -f "$repo/.gitmodules" --get submodule.deps/chromium.url)"
rev="$(git -C "$repo" rev-parse HEAD:deps/chromium)"
[[ "$rev" =~ ^[0-9a-f]{40}$ ]] || { echo "deps/chromium is not a gitlink at HEAD: $rev" >&2; exit 2; }
[[ "$url" == https://github.com/W3Dev/chromium.git ]] || { echo "unexpected fork url: $url" >&2; exit 2; }
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
echo "Pinned fork revision: $rev"
"$here/fetch-sparse.sh" "$url" "$rev" "$work/chromium" "$patch"
test "$(git -C "$work/chromium" rev-parse HEAD)" = "$rev"
manifest="$patch.manifest"
[[ -f "$manifest" ]] || { echo "missing $manifest; create it with: python3 scripts/chromium/patch-check.py manifest scripts/chromium/macos-source.patch --write $manifest" >&2; exit 2; }
summary=()
if [[ -n "${GITHUB_STEP_SUMMARY:-}" ]]; then summary=(--summary "$GITHUB_STEP_SUMMARY"); fi
python3 "$here/patch-check.py" strict "$patch" "$work/chromium" --manifest "$manifest" ${summary[@]+"${summary[@]}"}
