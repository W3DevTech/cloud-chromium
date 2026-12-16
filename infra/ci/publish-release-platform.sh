#!/usr/bin/env bash
# Verify one platform's build artifact and attach it to the dated release.
#
# Each platform publishes independently so a slow or failed macOS build never
# holds back the Linux package. Re-running the failed platform job attaches its
# assets to the existing release later without re-tagging. Each platform has its
# own checksum file so the two jobs never rewrite each other's assets.
#
# Usage: publish-release-platform.sh <macos|linux> <artifact-dir>
# Env:   RELEASE_TAG, GITHUB_SHA, GITHUB_REPOSITORY, GH_TOKEN, RUNNER_TEMP
set -euo pipefail

platform="$1"
input="$2"
[[ "$RELEASE_TAG" =~ ^v[0-9]{4}-[0-9]{2}-[0-9]{2}$ ]] || { echo "invalid release tag: $RELEASE_TAG" >&2; exit 2; }

mac_asset="cloud-chromium-$RELEASE_TAG-macos-arm64.zip"
linux_asset="cloud-chromium-$RELEASE_TAG-linux-x86_64.tar.gz"
assets="$RUNNER_TEMP/release-assets-$platform"
rm -rf "$assets"
mkdir -p "$assets"

case "$platform" in
  macos)
    archive="$input/CloudChromium-macOS-arm64.zip"
    test -s "$archive"
    (cd "$input" && sha256sum --check CloudChromium-macOS-arm64.sha256)
    unzip -tq "$archive"
    asset="$mac_asset"
    ;;
  linux)
    archive="$input/linux-worker.tar.gz"
    test -s "$archive"
    bundle="$RUNNER_TEMP/linux-release-bundle"
    rm -rf "$bundle"
    mkdir -p "$bundle"
    tar -xzf "$archive" -C "$bundle"
    (cd "$bundle" && sha256sum --strict --check SHA256SUMS)
    test -x "$bundle/CloudChromium"
    "$bundle/CloudChromium" --version
    asset="$linux_asset"
    ;;
  *)
    echo "unknown platform: $platform" >&2
    exit 2
    ;;
esac

checksums="SHA256SUMS-$platform.txt"
cp "$archive" "$assets/$asset"
(cd "$assets" && sha256sum "$asset" > "$checksums" && sha256sum --check "$checksums")

# BUILD-INFO is identical from either job: it records source identity only.
fork_revision="$(git rev-parse "$GITHUB_SHA:deps/chromium")"
patch_sha256="$(sha256sum scripts/chromium/macos-source.patch | cut -d' ' -f1)"
cat > "$assets/BUILD-INFO.txt" <<INFO
Release tag: $RELEASE_TAG
Outer source commit: $GITHUB_SHA
Chromium fork commit: $fork_revision
Native source patch SHA-256: $patch_sha256
macOS package: Apple Silicon arm64
Linux package: x86_64 runtime bundle, built and verified on Ubuntu 24.04
macOS signing: unsigned
macOS notarization: not configured
INFO

# `gh release view` also finds drafts; the REST get-release-by-tag endpoint does not.
release_state() { gh release view "$RELEASE_TAG" --json isDraft,assets; }
if ! state="$(release_state 2>/dev/null)"; then
  gh release create "$RELEASE_TAG" --verify-tag --draft --title "$RELEASE_TAG" \
    --notes "Packages are being attached."
  state="$(release_state)"
fi
is_draft="$(jq -r '.isDraft' <<<"$state")"
names="$(jq -r '.assets[].name' <<<"$state")"
has() { grep -qxF "$1" <<<"$names"; }

if [[ "$is_draft" != true ]] && has "$asset"; then
  # Published packages are never replaced.
  echo "Release $RELEASE_TAG already has the published $platform package"
  exit 0
fi

uploads=("$assets/$asset" "$assets/$checksums")
# Both platforms write the same BUILD-INFO; the first one to publish keeps it.
has BUILD-INFO.txt || uploads+=("$assets/BUILD-INFO.txt")
if [[ "$is_draft" == true ]]; then
  # A draft may hold a partial upload from an interrupted attempt.
  gh release upload "$RELEASE_TAG" "${uploads[@]}" --clobber
else
  gh release upload "$RELEASE_TAG" "${uploads[@]}"
fi

# Describe exactly the packages the release now holds.
names="$(release_state | jq -r '.assets[].name')"
notes="$RUNNER_TEMP/release-notes-$platform.md"
{
  echo "## Downloads"
  echo
  if has "$mac_asset"; then
    echo "- **macOS Apple Silicon:** \`$mac_asset\` contains the \`CloudChromium.app\` bundle. Unpack it and move the app to \`/Applications\`. This development build is signed ad hoc and not notarized, so macOS blocks the first launch: open System Settings > Privacy & Security and click Open Anyway, or run \`xattr -dr com.apple.quarantine /Applications/CloudChromium.app\`. Builds after v2026-12-09 use the bundle identifier \`dev.cloudchromium.CloudChromium\`, so profiles from earlier \`org.chromium.Chromium\` builds do not carry over."
  else
    echo "- **macOS Apple Silicon:** not attached yet. The macOS package is built separately and is added to this release when its build finishes."
  fi
  if has "$linux_asset"; then
    echo "- **Linux x86_64:** \`$linux_asset\` contains the CloudChromium executable and its runtime files. Extract it and run \`./CloudChromium\`. This is a runtime archive rather than a distro-specific \`.deb\` or \`.rpm\` installer. The build is verified on Ubuntu 24.04."
  else
    echo "- **Linux x86_64:** not attached yet."
  fi
  echo
  echo "Verify each archive with its \`SHA256SUMS-<platform>.txt\` file. \`BUILD-INFO.txt\` records the source commit, Chromium fork pin and native patch digest."
} > "$notes"
gh release edit "$RELEASE_TAG" --title "$RELEASE_TAG" --notes-file "$notes" --draft=false
