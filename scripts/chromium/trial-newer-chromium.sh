#!/usr/bin/env bash
# Count how many edits of the chromium/ layout no longer apply to the newest
# Chromium stable and dev releases: per file, per feature patch, and which branding
# rules (product-name changes) no longer match their expected count. Failing edits
# and rules are the result, not an error:
# this exits non-zero only when a fetch, a version lookup or the counting itself
# is broken. The layout's own base commit (layout.json "base") is trialled first as a control
# and must show zero failures and no unmatched branding rule, which proves the counting agrees
# with the strict check. The control is fetched from the fork, or from upstream by the base's
# release tag while the fork does not have the commit yet.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(git -C "$here" rev-parse --show-toplevel)"
layout="${CC_LAYOUT_DIR:-$repo/chromium}"
check="$here/patch-check.py"
upstream="${CHROMIUM_UPSTREAM_URL:-https://github.com/chromium/chromium.git}"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

fork_url="$(git config -f "$repo/.gitmodules" --get submodule.deps/chromium.url)"
fork_rev="$(python3 "$here/source-layout.py" --layout "$layout" base)"
base_tag="$(python3 "$here/source-layout.py" --layout "$layout" base --field tag)"
versions="$(python3 "$check" versions)"
stable="$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["stable"])' "$versions")"
dev="$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["dev"])' "$versions")"
[[ "$stable" =~ ^[0-9]+(\.[0-9]+){3}$ && "$dev" =~ ^[0-9]+(\.[0-9]+){3}$ ]]
echo "Newest stable: $stable; newest dev: $dev"

trial() { # label url ref dir
  "$here/fetch-sparse.sh" "$2" "$3" "$work/$4" "$layout"
  python3 "$check" trial "$layout" "$work/$4" --label "$1" --json "$work/$4.json" --summary "$work/details.md"
}

if ! trial "Layout base ${base_tag} ${fork_rev:0:12} (control)" "$fork_url" "$fork_rev" control; then
  echo "The fork does not have $fork_rev (yet); using upstream, tag $base_tag." >&2
  rm -rf "$work/control" "$work/control.patterns"
  trial "Layout base ${base_tag} ${fork_rev:0:12} (control)" "$upstream" "refs/tags/$base_tag" control
fi
python3 - "$work/control.json" <<'PY'
import json, sys
r = json.load(open(sys.argv[1]))
if r["failed"] or r["shifted"] or r["new_file_collisions"] or r["binary_failed"] or r["branding_failed"]:
    sys.exit(f"control run is wrong: the layout must apply cleanly to its base, got {r['failed']} failed, "
             f"{r['shifted']} shifted, {len(r['new_file_collisions'])} new-file collisions, "
             f"{r['binary_failed']} changed binary edits, {r['branding_failed']} unmatched branding rules")
PY
trial "Stable $stable" "$upstream" "refs/tags/$stable" stable
trial "Dev $dev" "$upstream" "refs/tags/$dev" dev

python3 "$check" report "$work/control.json" "$work/stable.json" "$work/dev.json" >"$work/report.md"
cat "$work/report.md" "$work/details.md"
if [[ -n "${GITHUB_STEP_SUMMARY:-}" ]]; then
  cat "$work/report.md" "$work/details.md" >>"$GITHUB_STEP_SUMMARY"
fi
