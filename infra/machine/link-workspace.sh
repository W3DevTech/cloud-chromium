#!/usr/bin/env bash
# Lets a clean checkout compile `cloudchromium` without installing anything:
# links this repository's own packages where `bun build` looks for them. The
# program holds no other package. If it ever imports one, the release fails
# instead of shipping whatever version a registry gives that day (bun.lock is
# not in the repository, so `--frozen-lockfile` pins nothing).
#
# One file it reads names `openid-client`, for the hosted sign-in, and nothing of
# that is used, so the compiler leaves it out: the bundle is the same with the
# real package. An empty stand-in takes its place; the compiler warns that it
# has none of the names.
#
# Usage: link-workspace.sh   (release.yml; at home `bun install` does this)
set -euo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
[[ ! -e "$repo/node_modules" ]] || { echo "node_modules is already there; this is for a clean checkout" >&2; exit 1; }
mkdir -p "$repo/node_modules/@cloud-chrome"
for manifest in "$repo"/packages/*/package.json "$repo"/services/*/package.json; do
  name="$(python3 -I -c 'import json, sys; print(json.load(open(sys.argv[1]))["name"])' "$manifest")"
  [[ "$name" =~ ^@cloud-chrome/[a-z-]+$ ]] || { echo "unexpected package name in $manifest: $name" >&2; exit 1; }
  ln -s "$(dirname "$manifest")" "$repo/node_modules/$name"
done
stand_in="$repo/node_modules/openid-client"
mkdir "$stand_in"
echo '{"name":"openid-client","type":"module","main":"index.js","sideEffects":false}' > "$stand_in/package.json"
echo 'export {};' > "$stand_in/index.js"
