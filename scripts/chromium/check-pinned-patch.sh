#!/usr/bin/env bash
# Check that the chromium/ layout applies strictly to its base Chromium commit (the
# "base" record in chromium/layout.json), without a full checkout: static consistency
# and FINGERPRINT, then the branding rules (exact counts) and every patch (no offsets,
# no fuzz) on a sparse clone of that commit, and a real apply of the tool. Finally the
# deps/chromium gitlink must be that same commit (`source-layout.py check --pin`).
# The commit is fetched from the fork first; while the fork does not have it yet (a new
# Chromium that the owner has not pushed), from upstream by its release tag - the
# commit id is the same, so the proof holds. CC_SKIP_PIN=1 skips only the final gitlink
# comparison (for use before the gitlink is moved; CI never sets it).
# Runs from any directory inside the repository. Needs git and python3 only.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(git -C "$here" rev-parse --show-toplevel)"
layout="${CC_LAYOUT_DIR:-$repo/chromium}"
url="${CC_FORK_URL:-$(git config -f "$repo/.gitmodules" --get submodule.deps/chromium.url)}"
rev="$(python3 "$here/source-layout.py" --layout "$layout" base)"
[[ "$rev" =~ ^[0-9a-f]{40}$ ]] || { echo "chromium/layout.json has no base commit: $rev" >&2; exit 2; }
tag="$(python3 "$here/source-layout.py" --layout "$layout" base --field tag)"
upstream="${CC_UPSTREAM_URL:-$(python3 "$here/source-layout.py" --layout "$layout" base --field upstream)}"
if [[ -z "${CC_FORK_URL:-}" && "$url" != https://github.com/W3Dev/chromium.git ]]; then
  echo "unexpected fork url: $url" >&2; exit 2
fi
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
echo "Layout base: $tag ($rev)"
python3 "$here/source-layout.py" --layout "$layout" check
python3 "$here/source-layout.py" --layout "$layout" fingerprint --check >/dev/null
if ! "$here/fetch-sparse.sh" "$url" "$rev" "$work/chromium" "$layout"; then
  echo "The fork $url does not have $rev (yet); using upstream $upstream, tag $tag." >&2
  rm -rf "$work/chromium" "$work/chromium.patterns"
  "$here/fetch-sparse.sh" "$upstream" "refs/tags/$tag" "$work/chromium" "$layout"
fi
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
pin=ok
if [[ -z "${CC_SKIP_PIN:-}" ]] && ! python3 "$here/source-layout.py" --layout "$layout" check --pin >/dev/null 2>"$work/pin"; then
  cat "$work/pin" >&2
  pin=mismatch
fi
if [[ -n "${GITHUB_STEP_SUMMARY:-}" ]]; then
  echo "## The chromium/ layout applies strictly" >>"$GITHUB_STEP_SUMMARY"
  echo "Layout base \`$tag\` \`$rev\`, git tree \`$tree\`, fingerprint \`$(python3 "$here/source-layout.py" --layout "$layout" fingerprint)\`." >>"$GITHUB_STEP_SUMMARY"
fi
if [[ "$pin" != ok ]]; then
  echo "FAIL: the deps/chromium gitlink is not the layout's base commit (see above)" >&2
  [[ -z "${GITHUB_STEP_SUMMARY:-}" ]] || echo "The \`deps/chromium\` gitlink is not \`$rev\`: move it to the layout's base after pushing that commit to the fork." >>"$GITHUB_STEP_SUMMARY"
  exit 1
fi
