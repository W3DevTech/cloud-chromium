#!/usr/bin/env bash
# Verify one platform's build artifact and attach it to the dated release.
#
# Each platform publishes independently so a slow or failed macOS build never
# holds back the Linux package. Re-running the failed platform job attaches its
# assets to the existing release later without re-tagging. Each platform has its
# own checksum file so the two jobs never rewrite each other's assets.
#
# NOTHING FROM A PACKAGE IS EVER RUN BY THIS SCRIPT. A package holds code from
# many places, and a program that runs in a job can read that job's secrets and
# write token. So release.yml splits the work, and this script into three phases:
#
#   package  (linux; a job with no secrets and a read-only token) adds the
#            release identity and `cloudchromium`, makes the final archive,
#            measures the glibc it needs, and hands on its SHA-256.
#   (check)  a second job with no secrets opens and runs that archive
#            (infra/ci/check-linux-package.sh, or test-macos-package.sh).
#   sign     (the release-signing job, a step with the key and no token) takes
#            the archive again, requires the SHA-256 the first job reported, and
#            writes the signed update manifest.
#   upload   (the same job, a step with the token and no key) attaches the files.
#
# Each platform also gets update-<platform>.json, the manifest installed
# browsers fetch from releases/latest/download/, and its detached Ed25519
# signature update-<platform>.json.sig (base64). The key comes from the
# release-signing environment; infra/ci/update-signing-public.pem must verify it.
# The manifest's `minimumTag`, the oldest release that is still safe to use, is
# what infra/ci/minimum-tag.txt says. The macOS package arrives already stamped by
# stamp-macos-release.sh.
#
# While infra/machine/release-switch.txt says `on`, the Linux package also gets
# `cloudchromium`, the program of paired computers (infra/machine/build.sh), beside
# the browser and in SHA256SUMS. It is built from the released commit by its own
# job, never taken from the browser's package: that package may be reused from an
# earlier build, and would bring an old program. While it says `off`, no release
# holds the program and no manifest offers one (infra/ci/machine-program-switch.sh).
#
# Usage: publish-release-platform.sh package linux <artifact-dir>
#        publish-release-platform.sh sign <macos|linux> <artifact-dir>
#        publish-release-platform.sh upload <macos|linux>
# Env:   RELEASE_TAG, RUNNER_TEMP
#        package: GITHUB_SHA, CLOUDCHROMIUM_MACHINE_PROGRAM (switch on: the built
#                 `cloudchromium` file), GITHUB_OUTPUT (gets sha256= and glibc=)
#        sign:    GITHUB_SHA, GITHUB_REPOSITORY, EXPECTED_SHA256,
#                 CLOUDCHROMIUM_UPDATE_SIGNING_KEY (PEM), LINUX_GLIBC (linux)
#        upload:  GH_TOKEN
#        tests only: CLOUDCHROMIUM_MACHINE_SWITCH (another switch file),
#                 CLOUDCHROMIUM_MINIMUM_TAG_FILE, UPDATE_SIGNING_PUBLIC_KEY
set -euo pipefail

usage() { echo "usage: publish-release-platform.sh <package|sign|upload> <macos|linux> [artifact-dir]" >&2; exit 2; }
phase="${1:-}"
platform="${2:-}"
input="${3:-}"
case "$phase" in package|sign) [[ -n "$input" ]] || usage ;; upload) ;; *) usage ;; esac
case "$platform" in macos|linux) ;; *) echo "unknown platform: $platform" >&2; exit 2 ;; esac
[[ "$RELEASE_TAG" =~ ^v[0-9]{4}-[0-9]{2}-[0-9]{2}$ ]] || { echo "invalid release tag: $RELEASE_TAG" >&2; exit 2; }

mac_asset="cloud-chromium-$RELEASE_TAG-macos-arm64.zip"
linux_asset="cloud-chromium-$RELEASE_TAG-linux-x86_64.tar.gz"
if [[ "$platform" == macos ]]; then
  asset="$mac_asset"
  update_platform="macos-arm64"
else
  asset="$linux_asset"
  update_platform="linux-x86_64"
fi
checksums="SHA256SUMS-$platform.txt"
manifest="update-$update_platform.json"
assets="${RUNNER_TEMP:?}/release-assets-$platform"

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=machine-program-switch.sh
source "$here/machine-program-switch.sh"
machine_switch="$(machine_program_switch "$here")"
export MACHINE_SWITCH="$machine_switch"

package_linux() {
  [[ "$platform" == linux ]] || { echo "only the linux package is made here" >&2; exit 2; }
  local archive="$input/linux-worker.tar.gz"
  test -s "$archive"
  local bundle="${RUNNER_TEMP:?}/linux-release-bundle"
  local out="${RUNNER_TEMP:?}/release-package"
  rm -rf "${bundle:?}" "${out:?}"
  mkdir -p "$bundle" "$out"
  tar -xzf "$archive" -C "$bundle"
  (cd "$bundle" && sha256sum --strict --check SHA256SUMS)
  test -x "$bundle/CloudChromium"
  # A program that came with the browser's package never ships.
  rm -f "${bundle:?}/cloudchromium"
  sed -i -E '/^[0-9a-f]{64}  (\.\/)?cloudchromium$/d' "$bundle/SHA256SUMS"
  if [[ "$machine_switch" == on ]]; then
    local program="${CLOUDCHROMIUM_MACHINE_PROGRAM:-}"
    [[ -n "$program" && -s "$program" ]] || { echo "CLOUDCHROMIUM_MACHINE_PROGRAM does not name the built cloudchromium program" >&2; exit 1; }
    install -m 755 "$program" "$bundle/cloudchromium"
    (cd "$bundle" && sha256sum cloudchromium >> SHA256SUMS)
  fi
  # The release identity the updater reads; a bundle without it never updates.
  printf '{"tag":"%s","commit":"%s","platform":"linux-x86_64"}\n' "$RELEASE_TAG" "$GITHUB_SHA" \
    > "$bundle/cloudchromium-release.json"
  tar -czf "$out/$asset" -C "$bundle" .
  # Read from the files, running none of them.
  python3 -I "$here/check-linux-glibc.py" "$bundle" --write "$out/linux-glibc.txt"
  if [[ -n "${GITHUB_OUTPUT:-}" ]]; then
    {
      echo "sha256=$(sha256sum "$out/$asset" | cut -d' ' -f1)"
      echo "glibc=$(cat "$out/linux-glibc.txt")"
    } >> "$GITHUB_OUTPUT"
  fi
}

# The signed update manifest. Browsers accept it only with a valid signature,
# their own platform, a URL under this repository's release downloads and a
# newer tag.
sign_release() {
  [[ "${EXPECTED_SHA256:-}" =~ ^[0-9a-f]{64}$ ]] || { echo "EXPECTED_SHA256 is not the SHA-256 of the package" >&2; exit 1; }
  [[ -n "${CLOUDCHROMIUM_UPDATE_SIGNING_KEY:-}" ]] || { echo "CLOUDCHROMIUM_UPDATE_SIGNING_KEY is not set" >&2; exit 1; }
  local archive glibc_measured=""
  if [[ "$platform" == macos ]]; then
    archive="$input/CloudChromium-macOS-arm64.zip"
    test -s "$archive"
    (cd "$input" && sha256sum --check CloudChromium-macOS-arm64.sha256)
  else
    archive="$input/$asset"
    test -s "$archive"
    glibc_measured="${LINUX_GLIBC:-}"
    [[ "$glibc_measured" =~ ^[0-9]+(\.[0-9]+)+$ ]] || { echo "LINUX_GLIBC is not a glibc version" >&2; exit 1; }
  fi
  # Whatever ran since the package was made, this must still be that package.
  echo "$EXPECTED_SHA256  $archive" | sha256sum --strict --check --quiet \
    || { echo "the $platform package is not the one the packaging job made" >&2; exit 1; }
  if [[ "$platform" == macos ]]; then unzip -tq "$archive"; fi

  local minimum
  minimum="$(tr -d '[:space:]' < "${CLOUDCHROMIUM_MINIMUM_TAG_FILE:-$here/minimum-tag.txt}")"
  if [[ "$minimum" != none ]] && ! [[ "$minimum" =~ ^v[0-9]{4}-[0-9]{2}-[0-9]{2}$ && ! "$minimum" > "$RELEASE_TAG" ]]; then
    echo "minimum-tag.txt must say none or a release tag up to $RELEASE_TAG, not $minimum" >&2
    exit 1
  fi

  rm -rf "${assets:?}"
  mkdir -p "$assets"
  cp "$archive" "$assets/$asset"
  (cd "$assets" && sha256sum "$asset" > "$checksums" && sha256sum --check "$checksums")

  MINIMUM_TAG="$minimum" python3 -I - "$assets/$manifest" "$update_platform" "$assets/$asset" <<'PYTHON'
import hashlib, json, os, sys
out, platform, asset = sys.argv[1:4]
tag, repo = os.environ["RELEASE_TAG"], os.environ["GITHUB_REPOSITORY"]
digest = hashlib.sha256(open(asset, "rb").read()).hexdigest()
minimum = os.environ["MINIMUM_TAG"]
manifest = {
    "schema": 1, "tag": tag, "platform": platform,
    "url": f"https://github.com/{repo}/releases/download/{tag}/{os.path.basename(asset)}",
    "size": os.path.getsize(asset), "sha256": digest, "minimumTag": None if minimum == "none" else minimum,
    "notes": f"https://github.com/{repo}/releases/tag/{tag}",
}
# `install.sh` and `cloudchromium update` download a package only when it holds the program.
if platform == "linux-x86_64" and os.environ["MACHINE_SWITCH"] == "on":
    manifest["machineProgram"] = True
open(out, "w").write(json.dumps(manifest, separators=(",", ":")) + "\n")
PYTHON
  # Not local: the EXIT trap removes it after this function has returned.
  key="$(mktemp)"
  chmod 600 "$key"
  trap 'rm -f "${key:?}"' EXIT
  printf '%s\n' "$CLOUDCHROMIUM_UPDATE_SIGNING_KEY" > "$key"
  openssl pkeyutl -sign -rawin -inkey "$key" -in "$assets/$manifest" -out "$assets/$manifest.raw-sig"
  rm -f "${key:?}"
  openssl pkeyutl -verify -rawin -pubin -inkey "${UPDATE_SIGNING_PUBLIC_KEY:-infra/ci/update-signing-public.pem}" \
    -in "$assets/$manifest" -sigfile "$assets/$manifest.raw-sig"
  base64 -w0 "$assets/$manifest.raw-sig" > "$assets/$manifest.sig"
  rm -f "${assets:?}/${manifest:?}.raw-sig"

  local glibc_limit fork_revision source_fingerprint glibc_info
  glibc_limit="$(tr -d '[:space:]' < infra/ci/linux-glibc-limit.txt)"
  # BUILD-INFO records source identity, which is the same from either job, plus
  # the glibc line, which only the Linux job can measure (the macOS job says so).
  fork_revision="$(git rev-parse "$GITHUB_SHA:deps/chromium")"
  # One fingerprint over the whole chromium/ folder (paths, modes, contents, order); it replaced the
  # SHA-256 of the single patch that earlier releases recorded.
  source_fingerprint="$(bash scripts/chromium/source-fingerprint.sh --check)"
  [[ "$source_fingerprint" =~ ^[0-9a-f]{64}$ ]]
  glibc_info="${glibc_measured:-not measured by the macOS job, see the Linux job BUILD-INFO}"
  cat > "$assets/BUILD-INFO.txt" <<INFO
Release tag: $RELEASE_TAG
Outer source commit: $GITHUB_SHA
Chromium fork commit: $fork_revision
Native source fingerprint: $source_fingerprint
macOS package: Apple Silicon arm64
Linux package: x86_64 runtime bundle, built and verified on Ubuntu 24.04
Linux glibc required: $glibc_limit or newer (committed limit; the release fails if a package needs more)
Linux glibc needed by this package: $glibc_info
macOS signing: unsigned
macOS notarization: not configured
INFO
}

upload_release() {
  local file glibc_limit state is_draft names uploads notes
  for file in "$asset" "$checksums" "$manifest" "$manifest.sig" BUILD-INFO.txt; do
    test -s "$assets/$file" || { echo "$file was not made by the sign phase" >&2; exit 1; }
  done
  glibc_limit="$(tr -d '[:space:]' < infra/ci/linux-glibc-limit.txt)"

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
    return 0
  fi

  uploads=("$assets/$asset" "$assets/$checksums" "$assets/$manifest" "$assets/$manifest.sig")
  # The Linux job measures the glibc version, so its BUILD-INFO replaces one a
  # macOS job wrote first; the macOS job never replaces the Linux one.
  if [[ "$platform" == linux ]]; then
    uploads+=("$assets/BUILD-INFO.txt")
  elif ! has BUILD-INFO.txt; then
    uploads+=("$assets/BUILD-INFO.txt")
  fi
  if [[ "$is_draft" == true || "$platform" == linux ]]; then
    # A draft may hold a partial upload from an interrupted attempt, and a
    # published release may hold a BUILD-INFO to be replaced by the Linux one.
    # The package itself was checked above not to exist yet.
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
      echo "- **Linux x86_64:** \`$linux_asset\` contains the CloudChromium executable and its runtime files. Extract it and run \`./CloudChromium\`. This is a runtime archive rather than a distro-specific \`.deb\` or \`.rpm\` installer. It needs glibc $glibc_limit or newer: the release fails if any file in the package needs a newer version, and \`BUILD-INFO.txt\` records the exact figure. Every release opens this archive under xvfb on Ubuntu 24.04 and loads a page; other distributions are not tested, and the browser also needs the usual desktop libraries such as GTK 3 and NSS."
    else
      echo "- **Linux x86_64:** not attached yet."
    fi
    echo
    echo "**Updates:** from this release on, CloudChromium checks this repository's releases about every five hours and shows **Update available** in the app menu when a newer one is published; the item opens its release page. It does not install updates by itself yet. Releases before this one never check, so download this one by hand."
    echo
    echo "Verify each archive with its \`SHA256SUMS-<platform>.txt\` file. \`BUILD-INFO.txt\` records the source commit, Chromium fork pin and native source fingerprint."
  } > "$notes"
  gh release edit "$RELEASE_TAG" --title "$RELEASE_TAG" --notes-file "$notes" --draft=false
}

case "$phase" in
  package) package_linux ;;
  sign) sign_release ;;
  upload) upload_release ;;
esac
