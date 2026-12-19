#!/usr/bin/env bash
# Check that the chromium/ layout applies strictly to the fork revision pinned by
# deps/chromium (the gitlink), without a full checkout: static consistency and
# FINGERPRINT, then the branding rules (exact counts) and every patch (no offsets,
# no fuzz) on a sparse clone of the pinned revision, and a real apply of the tool.
# Runs from any directory inside the repository. Needs git and python3 only.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(git -C "$here" rev-parse --show-toplevel)"
layout="${CC_LAYOUT_DIR:-$repo/chromium}"
url="${CC_FORK_URL:-$(git config -f "$repo/.gitmodules" --get submodule.deps/chromium.url)}"
rev="$(git -C "$repo" rev-parse HEAD:deps/chromium)"
[[ "$rev" =~ ^[0-9a-f]{40}$ ]] || { echo "deps/chromium is not a gitlink at HEAD: $rev" >&2; exit 2; }
if [[ -z "${CC_FORK_URL:-}" && "$url" != https://github.com/W3Dev/chromium.git ]]; then
  echo "unexpected fork url: $url" >&2; exit 2
fi
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
echo "Pinned fork revision: $rev"
python3 "$here/source-layout.py" --layout "$layout" check
python3 "$here/source-layout.py" --layout "$layout" fingerprint --check >/dev/null
"$here/fetch-sparse.sh" "$url" "$rev" "$work/chromium" "$layout"
test "$(git -C "$work/chromium" rev-parse HEAD)" = "$rev"
# tree: strict branding counts and strict patches; any failure lists every affected rule or patch.
if ! tree="$(python3 "$here/source-layout.py" --layout "$layout" --fork "$work/chromium" --base "$rev" tree 2>"$work/err")"; then
  cat "$work/err" >&2
  if [[ -n "${GITHUB_STEP_SUMMARY:-}" ]]; then
    { echo "## The chromium/ layout does not apply strictly"; echo; echo '```'; cat "$work/err"; echo '```'; } >>"$GITHUB_STEP_SUMMARY"
  fi
  echo "FAIL: the layout does not apply strictly to $rev" >&2
  exit 1
fi
python3 "$here/source-layout.py" --layout "$layout" --fork "$work/chromium" --base "$rev" apply
python3 "$here/source-layout.py" --layout "$layout" --fork "$work/chromium" --base "$rev" apply | grep -q 'Already applied'
echo "OK: the layout applies strictly (no offsets, no fuzz, exact branding counts); tree $tree"
if [[ -n "${GITHUB_STEP_SUMMARY:-}" ]]; then
  echo "## The chromium/ layout applies strictly" >>"$GITHUB_STEP_SUMMARY"
  echo "Pinned fork \`$rev\`, git tree \`$tree\`, fingerprint \`$(python3 "$here/source-layout.py" --layout "$layout" fingerprint)\`." >>"$GITHUB_STEP_SUMMARY"
fi
