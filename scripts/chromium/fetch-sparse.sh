#!/usr/bin/env bash
# Fetch only the Chromium files the chromium/ layout reads or writes (patch targets,
# branding-rule files, overlay paths) from a Chromium repository.
#
# usage: fetch-sparse.sh REPO_URL REF DEST LAYOUT_DIR
#
# REF is a commit id or a ref such as refs/tags/159.0.8154.112. The fetch is
# shallow (depth 1) and blobless, so it downloads trees but no file contents;
# the sparse checkout then pulls just the touched files' blobs in one request.
# A full Chromium checkout needs tens of gigabytes and well over an hour.
set -euo pipefail
if [[ $# -ne 4 ]]; then
  echo "usage: $0 REPO_URL REF DEST LAYOUT_DIR" >&2
  exit 2
fi
url="$1" ref="$2" dest="$3" layout="$4"
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
[[ -f "$layout/layout.json" ]] || { echo "layout folder not found: $layout" >&2; exit 2; }
if [[ -e "$dest" ]] && [[ -n "$(ls -A "$dest" 2>/dev/null)" ]]; then
  echo "destination must be empty: $dest" >&2
  exit 2
fi
mkdir -p "$dest"
python3 "$here/patch-check.py" sparse "$layout" >"$dest.patterns"
test -s "$dest.patterns"
git init -q "$dest"
git -C "$dest" remote add origin "$url"
git -C "$dest" config advice.detachedHead false
git -C "$dest" sparse-checkout init --no-cone
git -C "$dest" sparse-checkout set --no-cone --stdin <"$dest.patterns"
for attempt in 1 2 3; do
  git -C "$dest" fetch --quiet --depth 1 --filter=blob:none --no-tags origin "$ref" && break
  [[ $attempt -lt 3 ]] || { echo "fetch of $ref from $url failed" >&2; exit 1; }
  echo "fetch attempt $attempt failed; retrying" >&2
  sleep $((attempt * ${FETCH_SPARSE_RETRY_DELAY:-10}))
done
# The checkout downloads the blobs (a second network phase), so it is retried too.
for attempt in 1 2 3; do
  git -C "$dest" checkout --quiet --detach FETCH_HEAD && break
  [[ $attempt -lt 3 ]] || { echo "checkout of $ref from $url failed" >&2; exit 1; }
  echo "checkout attempt $attempt failed; retrying" >&2
  sleep $((attempt * ${FETCH_SPARSE_RETRY_DELAY:-10}))
done
rm -f "$dest.patterns"
echo "fetched $(git -C "$dest" rev-parse HEAD) from $url ($(find "$dest" -path "$dest/.git" -prune -o -type f -print | wc -l) files)"
