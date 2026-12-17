#!/usr/bin/env bash
# Stamp the release identity into a main-branch macOS package, then re-sign it.
#
# The release reuses the package a main-branch build made, so the app cannot
# know its release tag at compile time. This writes
# CloudChromium.app/Contents/Resources/cloudchromium-release.json, re-signs the
# bundle ad hoc (the same way build-macos-fork.sh does) and rewrites the zip and
# its .sha256 in place. The browser's updater reads that file; a bundle without
# it never updates itself.
#
# Usage: stamp-macos-release.sh <artifact-dir>   (runs on macOS)
# Env:   RELEASE_TAG, GITHUB_SHA
set -euo pipefail

input="$1"
[[ "$RELEASE_TAG" =~ ^v[0-9]{4}-[0-9]{2}-[0-9]{2}$ ]] || { echo "invalid release tag: $RELEASE_TAG" >&2; exit 2; }
[[ "$GITHUB_SHA" =~ ^[0-9a-f]{40}$ ]] || { echo "invalid commit: $GITHUB_SHA" >&2; exit 2; }
zip_name="CloudChromium-macOS-arm64.zip"
archive="$input/$zip_name"
(cd "$input" && shasum -a 256 -c CloudChromium-macOS-arm64.sha256)

work="$(mktemp -d)"
ditto -x -k "$archive" "$work"
app="$work/CloudChromium.app"
test -d "$app"
printf '{"tag":"%s","commit":"%s","platform":"macos-arm64"}\n' "$RELEASE_TAG" "$GITHUB_SHA" \
  > "$app/Contents/Resources/cloudchromium-release.json"
codesign --force --deep --sign - --timestamp=none "$app"
codesign --verify --deep --strict --verbose=2 "$app"

rm -f "$archive"
(cd "$work" && ditto -c -k --sequesterRsrc --keepParent CloudChromium.app "$archive")
(cd "$input" && shasum -a 256 "$zip_name" | awk -v n="$zip_name" '{print $1 "  " n}' > CloudChromium-macOS-arm64.sha256)
rm -rf "$work"
echo "Stamped $RELEASE_TAG into $zip_name"
