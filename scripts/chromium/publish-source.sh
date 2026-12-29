#!/usr/bin/env bash
# Publish only the source defined by a committed CloudChromium layout.
# Usage: publish-source.sh /absolute/path/to/chromium [--publish]
set -euo pipefail
[[ $# == 1 || ( $# == 2 && $2 == --publish ) ]] || {
  echo "usage: $0 CHROMIUM_CHECKOUT [--publish]" >&2
  exit 2
}
fork=$(cd "$1" && pwd -P)
here=$(cd "$(dirname "$0")" && pwd -P)
cd "$(git -C "$here" rev-parse --show-toplevel)"
project=$(git rev-parse HEAD)
url=https://github.com/W3Dev/chromium.git
die() { echo "$*" >&2; exit 1; }
chromium() { git -C "$fork" "$@"; }
layout() { python3 "$here/source-layout.py" "$@" --layout-rev "$project"; }
layout check --pin
base=$(layout base)
version=$(layout base --field version)
clean="refs/heads/cloudchromium/$version"
target="$clean-patched"
git check-ref-format "$target"
[[ $(chromium remote get-url origin) == "$url" ]] || die 'Unexpected Chromium origin'
[[ $(chromium rev-parse "$base^{commit}") == "$base" ]] || die 'Missing base'
remote_tip() {
  local result
  result=$(chromium ls-remote --refs "$url" "$1") || return 1
  printf '%s' "${result%%[[:space:]]*}"
}
[[ $(remote_tip "$clean") == "$base" ]] || die 'Clean branch differs from pin'
old=$(remote_tip "$target")
parent=$base
if [[ -n $old ]]; then
  chromium fetch --no-tags --no-recurse-submodules origin "$target"
  chromium merge-base --is-ancestor "$base" "$old" || die 'Unexpected branch ancestry'
  parent=$old
fi

# All new objects stay private until the explicit push. Git reads unchanged
# objects from the base checkout. Never stage or check out local files.
mkdir -p dist/build
tmp=$(mktemp -d "$PWD/dist/build/publish-source.XXXXXXXX")
trap 'rm -rf -- "$tmp"' EXIT
tree=$(layout tree --fork "$fork" --object-dir "$tmp/objects")
objects=$(chromium rev-parse --path-format=absolute --git-path objects)
generated() {
  GIT_OBJECT_DIRECTORY="$tmp/objects" GIT_ALTERNATE_OBJECT_DIRECTORIES="$objects" \
    git -C "$fork" "$@"
}
echo "Source $project, base $base, tree $tree, target $target"
generated diff --shortstat "$parent" "$tree"
generated diff --no-ext-diff --no-textconv --no-renames -U0 "$base" "$tree" > "$tmp/diff"
if grep -Eq '^\+.*(BEGIN ([A-Z0-9]+ )*PRIVATE KEY|gh[pousr]_[0-9A-Za-z]{36}|AKIA[A-Z0-9]{16}|AIza[0-9A-Za-z_-]{35}|xox[baprs]-[a-zA-Z0-9-]{15,})' "$tmp/diff"; then
  die 'Possible credential in generated changes'
fi
generated diff --name-only "$base" "$tree" > "$tmp/files"
if grep -Ei '(^|/)(out|dist|\.env[^/]*|\.github|node_modules|.*\.(zip|pem|key|exe|so|tar|gz|p12|pfx|o|log))(/|$)' "$tmp/files"; then
  die 'Unexpected source path'
fi
if [[ $old && $(chromium rev-parse "$old^{tree}") == "$tree" ]]; then
  echo "Already published at $old"
  exit 0
fi
[[ ${2:-} == --publish ]] || { echo 'Preview only'; exit 0; }
[[ $(git branch --show-current) == main && $(git rev-parse HEAD) == "$project" ]] ||
  die 'Publish from main at the reviewed revision'
[[ $(git ls-remote --refs origin refs/heads/main | cut -f1) == "$project" ]] ||
  die 'Publish only the current origin/main'
if [[ $old && $old != "$base" ]]; then
  # First publication used separate paragraphs for the two provenance lines.
  previous=$(chromium show -s --format=%B "$old" | sed -n 's/^CloudChromium-Source: //p')
  [[ $previous =~ ^[0-9a-f]{40}$ ]] && git merge-base --is-ancestor "$previous" "$project" ||
    die 'Unrecognized or newer publication, review branch history'
fi
commit=$(generated -c user.name=CloudChromium -c user.email=cloudchromium@users.noreply.github.com \
  commit-tree "$tree" -p "$parent" -m "Apply CloudChromium to Chromium $version" \
  -m "CloudChromium-Source: $project
Layout-Fingerprint: $(git show "$project:chromium/FINGERPRINT")")
[[ $(remote_tip "$target") == "$old" ]] || die 'Branch changed during generation'
generated push --no-follow-tags --recurse-submodules=no "$url" "$commit:$target"
[[ $(remote_tip "$target") == "$commit" && $(remote_tip "$clean") == "$base" ]] ||
  die 'Remote ref verification failed'
chromium fetch --no-tags --no-recurse-submodules origin "$target"
[[ $(chromium rev-parse "$commit^{tree}") == "$tree" ]] || die 'Remote tree mismatch'
echo "Published and verified $commit ($tree)"
