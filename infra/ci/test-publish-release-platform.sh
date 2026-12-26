#!/usr/bin/env bash
# Local test for publish-release-platform.sh: a fake Linux package, a stub `gh`
# and a throwaway Ed25519 key. Checks that the archive carries the release
# identity and that the update manifest is complete and its signature verifies.
# Usage: bash infra/ci/test-publish-release-platform.sh   (from the repo root)
set -euo pipefail
t="$(mktemp -d)"
trap 'rm -rf "$t"' EXIT
mkdir -p "$t/in" "$t/bundle" "$t/bin" "$t/runner"
# Fails where it can see the release secrets: the publish step holds them, the browser must not.
printf '#!/bin/sh\n[ -z "$CLOUDCHROMIUM_UPDATE_SIGNING_KEY$GH_TOKEN" ] || exit 9\necho "CloudChromium 155.0.8052.0"\n' > "$t/bundle/CloudChromium"
chmod +x "$t/bundle/CloudChromium"
# A program that an earlier build left in a reused browser package: it must not ship.
printf '#!/bin/sh\necho old\n' > "$t/bundle/cloudchromium"
chmod +x "$t/bundle/cloudchromium"
(cd "$t/bundle" && sha256sum CloudChromium cloudchromium > SHA256SUMS)
# The one built from the released commit, as the workflow downloads it: not executable.
printf '#!/bin/sh\necho new\n' > "$t/program"
tar -czf "$t/in/linux-worker.tar.gz" -C "$t/bundle" .
openssl genpkey -algorithm ed25519 -out "$t/key.pem" 2>/dev/null
openssl pkey -in "$t/key.pem" -pubout > "$t/key.pub"
cat > "$t/bin/gh" <<'GH'
#!/bin/sh
case "$1 $2" in
  "release view") if [ -f "$GH_STATE" ]; then echo '{"isDraft":true,"assets":[]}'; else exit 1; fi;;
  "release create") touch "$GH_STATE";;
esac
GH
chmod +x "$t/bin/gh"

# The real package check opens a browser; infra/ci/test-package-smoke.sh covers it.
cat > "$t/check-ok" <<'CHECK'
#!/bin/sh
tar -tzf "$1" ./cloudchromium-release.json >/dev/null || exit 1   # it must be handed the stamped archive
mkdir -p "$2" && echo 2.25 > "$2/linux-glibc.txt"
CHECK
printf '#!/bin/sh\necho "package check refused the archive" >&2\nexit 1\n' > "$t/check-bad"
chmod +x "$t/check-ok" "$t/check-bad"
export CLOUDCHROMIUM_MACHINE_PROGRAM="$t/program"
export GH_TOKEN=a-token
# Committed `off` until the security review; the cases below say which switch they mean.
[[ "$(cat infra/machine/release-switch.txt)" == off || "$(cat infra/machine/release-switch.txt)" == on ]]
echo on > "$t/on"
echo off > "$t/off"
echo yes > "$t/typo"
publish() { # <name> <switch file>
  PATH="$t/bin:$PATH" GH_STATE="$t/state-$1" RELEASE_TAG=v2026-12-18 GITHUB_SHA="$(git rev-parse HEAD)" \
    GITHUB_REPOSITORY=W3DevTech/cloud-chromium RUNNER_TEMP="$t/runner-$1" UPDATE_SIGNING_PUBLIC_KEY="$t/key.pub" \
    CLOUDCHROMIUM_UPDATE_SIGNING_KEY="$(cat "$t/key.pem")" CLOUDCHROMIUM_LINUX_PACKAGE_CHECK="$t/check-ok" \
    CLOUDCHROMIUM_MACHINE_SWITCH="$2" bash infra/ci/publish-release-platform.sh linux "$t/in" > "$t/log-$1" 2>&1
}

# Switched off (and with no switch file at all) the release ships no program, not even one that came
# with the browser's package or that a job built, and the manifest offers none.
for name in off missing; do
  publish "$name" "$t/$name" || { cat "$t/log-$name"; exit 1; }
  out="$t/runner-$name/release-assets-linux"
  mkdir "$t/shipped-$name"
  tar -xzf "$out/cloud-chromium-v2026-12-18-linux-x86_64.tar.gz" -C "$t/shipped-$name"
  test ! -e "$t/shipped-$name/cloudchromium"
  ! grep -q 'cloudchromium$' "$t/shipped-$name/SHA256SUMS"
  (cd "$t/shipped-$name" && sha256sum --strict --check --quiet SHA256SUMS)
  ! grep -q machineProgram "$out/update-linux-x86_64.json"
done
if publish typo "$t/typo"; then echo "a switch that says neither on nor off was accepted"; exit 1; fi
test ! -e "$t/state-typo"
grep -q 'must say on or off' "$t/log-typo"
export CLOUDCHROMIUM_MACHINE_SWITCH="$t/on"
# A release never goes without the program of paired computers.
if PATH="$t/bin:$PATH" GH_STATE="$t/state-none" RELEASE_TAG=v2026-12-18 GITHUB_SHA="$(git rev-parse HEAD)" \
  GITHUB_REPOSITORY=W3DevTech/cloud-chromium RUNNER_TEMP="$t/runner-none" UPDATE_SIGNING_PUBLIC_KEY="$t/key.pub" \
  CLOUDCHROMIUM_UPDATE_SIGNING_KEY="$(cat "$t/key.pem")" CLOUDCHROMIUM_LINUX_PACKAGE_CHECK="$t/check-ok" \
  CLOUDCHROMIUM_MACHINE_PROGRAM= bash infra/ci/publish-release-platform.sh linux "$t/in" > "$t/log-none" 2>&1; then
  echo "a release was published without the cloudchromium program"; exit 1
fi
test ! -e "$t/state-none" || { echo "a release was created without the cloudchromium program"; exit 1; }
grep -q 'CLOUDCHROMIUM_MACHINE_PROGRAM' "$t/log-none"

# A package that fails its check is never attached.
if PATH="$t/bin:$PATH" GH_STATE="$t/state-bad" RELEASE_TAG=v2026-12-18 GITHUB_SHA="$(git rev-parse HEAD)" \
  GITHUB_REPOSITORY=W3DevTech/cloud-chromium RUNNER_TEMP="$t/runner-bad" UPDATE_SIGNING_PUBLIC_KEY="$t/key.pub" \
  CLOUDCHROMIUM_UPDATE_SIGNING_KEY="$(cat "$t/key.pem")" CLOUDCHROMIUM_LINUX_PACKAGE_CHECK="$t/check-bad" \
  bash infra/ci/publish-release-platform.sh linux "$t/in" > "$t/log-bad" 2>&1; then
  echo "a failing package check did not stop the release"; exit 1
fi
test ! -e "$t/state-bad" || { echo "a release was created for a package that failed its check"; exit 1; }
grep -q 'refused the archive' "$t/log-bad"

PATH="$t/bin:$PATH" GH_STATE="$t/state" RELEASE_TAG=v2026-12-18 GITHUB_SHA="$(git rev-parse HEAD)" \
  GITHUB_REPOSITORY=W3DevTech/cloud-chromium RUNNER_TEMP="$t/runner" UPDATE_SIGNING_PUBLIC_KEY="$t/key.pub" \
  CLOUDCHROMIUM_UPDATE_SIGNING_KEY="$(cat "$t/key.pem")" CLOUDCHROMIUM_LINUX_PACKAGE_CHECK="$t/check-ok" \
  bash infra/ci/publish-release-platform.sh linux "$t/in" > "$t/log" 2>&1 || { cat "$t/log"; exit 1; }

a="$t/runner/release-assets-linux"
tar -xzf "$a/cloud-chromium-v2026-12-18-linux-x86_64.tar.gz" -C "$t" ./cloudchromium-release.json
python3 - "$t/cloudchromium-release.json" "$a/update-linux-x86_64.json" "$a/cloud-chromium-v2026-12-18-linux-x86_64.tar.gz" <<'PY'
import hashlib, json, os, sys
stamp, manifest, asset = (sys.argv[1], json.load(open(sys.argv[2])), sys.argv[3])
stamp = json.load(open(stamp))
assert stamp["tag"] == "v2026-12-18" and stamp["platform"] == "linux-x86_64", stamp
assert manifest["tag"] == "v2026-12-18" and manifest["platform"] == "linux-x86_64", manifest
assert manifest["url"] == "https://github.com/W3DevTech/cloud-chromium/releases/download/v2026-12-18/" + os.path.basename(asset)
assert manifest["size"] == os.path.getsize(asset)
assert manifest["sha256"] == hashlib.sha256(open(asset, "rb").read()).hexdigest()
assert manifest["machineProgram"] is True, manifest
PY
mkdir "$t/shipped"
tar -xzf "$a/cloud-chromium-v2026-12-18-linux-x86_64.tar.gz" -C "$t/shipped"
(cd "$t/shipped" && sha256sum --strict --check --quiet SHA256SUMS)
test -x "$t/shipped/cloudchromium"
cmp "$t/shipped/cloudchromium" "$t/program"
[[ "$(grep -c '  cloudchromium$' "$t/shipped/SHA256SUMS")" == 1 ]]
grep -qx 'Linux glibc required: 2.25 or newer (committed limit; the release fails if a package needs more)' "$a/BUILD-INFO.txt"
grep -qx 'Linux glibc needed by this package: 2.25' "$a/BUILD-INFO.txt"
# Provenance: the fingerprint of the whole chromium/ folder, not a patch digest.
grep -qx "Native source fingerprint: $(bash scripts/chromium/source-fingerprint.sh)" "$a/BUILD-INFO.txt"
! grep -qi 'patch SHA-256' "$a/BUILD-INFO.txt"
base64 -d "$a/update-linux-x86_64.json.sig" > "$t/sig"
openssl pkeyutl -verify -rawin -pubin -inkey "$t/key.pub" -in "$a/update-linux-x86_64.json" -sigfile "$t/sig" >/dev/null
echo "publish-release-platform: OK"
