#!/usr/bin/env bash
# Local test for publish-release-platform.sh: a fake Linux package, a stub `gh`
# and `readelf` and a throwaway Ed25519 key. Each phase gets only the variables
# its step in release.yml has. Checks that nothing from the package is ever run,
# that only the package that was made is signed, that the archive carries the
# release identity and that the update manifest is complete and verifies.
# Usage: bash infra/ci/test-publish-release-platform.sh   (from the repo root)
set -euo pipefail
t="$(mktemp -d)"
trap 'rm -rf "${t:?}"' EXIT
mkdir -p "$t/in" "$t/bundle" "$t/bin"
# Every program in the package leaves a mark if it is ever run.
printf '#!/bin/sh\n: > "%s/executed"\n' "$t" > "$t/bundle/CloudChromium"
# A library the stub readelf reads versions from.
printf '\177ELF\n' > "$t/bundle/libfake.so"
chmod +x "$t/bundle/CloudChromium"
# A program that an earlier build left in a reused browser package: it must not ship.
printf '#!/bin/sh\n: > "%s/executed"\necho old\n' "$t" > "$t/bundle/cloudchromium"
chmod +x "$t/bundle/cloudchromium"
(cd "$t/bundle" && sha256sum CloudChromium cloudchromium libfake.so > SHA256SUMS)
# The one built from the released commit, as the workflow downloads it: not executable.
printf '#!/bin/sh\n: > "%s/executed"\necho new\n' "$t" > "$t/program"
tar -czf "$t/in/linux-worker.tar.gz" -C "$t/bundle" .
openssl genpkey -algorithm ed25519 -out "$t/key.pem" 2>/dev/null
openssl pkey -in "$t/key.pem" -pubout > "$t/key.pub"
cat > "$t/bin/gh" <<'GH'
#!/bin/sh
case "$1 $2" in
  "release view") if [ -f "$GH_STATE" ]; then echo '{"isDraft":true,"assets":[]}'; else exit 1; fi;;
  "release create") touch "$GH_STATE";;
  "release upload") shift 3; for f; do echo "$f"; done >> "$GH_STATE";;
esac
GH
cat > "$t/bin/readelf" <<'ELF'
#!/bin/sh
if [ "$2" = "-V" ]; then exit 0; fi
echo "     1: 0000000000000000     0 FUNC    GLOBAL DEFAULT  UND memcpy@GLIBC_${FAKE_GLIBC:-2.17}"
ELF
chmod +x "$t/bin/gh" "$t/bin/readelf"
# Committed `off` until the security review; the cases below say which switch they mean.
[[ "$(cat infra/machine/release-switch.txt)" == off || "$(cat infra/machine/release-switch.txt)" == on ]]
echo on > "$t/on"
echo off > "$t/off"
echo yes > "$t/typo"
echo none > "$t/no-minimum"
# The committed floor is `none` or a date tag.
[[ "$(cat infra/ci/minimum-tag.txt)" =~ ^(none|v[0-9]{4}-[0-9]{2}-[0-9]{2})$ ]]

tag=v2026-12-18
asset="cloud-chromium-$tag-linux-x86_64.tar.gz"
commit="$(git rev-parse HEAD)"
common=(HOME="$t" PATH="$t/bin:$PATH" RELEASE_TAG="$tag" GITHUB_SHA="$commit" GITHUB_REPOSITORY=W3DevTech/cloud-chromium)
package() { # <name> <switch file> [VAR=value...]
  local name="$1" switch="$2"
  shift 2
  mkdir -p "$t/$name.runner"
  env -i "${common[@]}" RUNNER_TEMP="$t/$name.runner" GITHUB_OUTPUT="$t/$name.output" \
    CLOUDCHROMIUM_MACHINE_SWITCH="$switch" CLOUDCHROMIUM_MACHINE_PROGRAM="$t/program" "$@" \
    bash infra/ci/publish-release-platform.sh package linux "$t/in" > "$t/$name.log" 2>&1
}
output() { sed -n "s/^$2=//p" "$t/$1.output"; } # <name> <key>
sign() { # <name> <switch file> [VAR=value...]
  local name="$1" switch="$2"
  shift 2
  env -i "${common[@]}" RUNNER_TEMP="$t/$name.runner" CLOUDCHROMIUM_MACHINE_SWITCH="$switch" \
    CLOUDCHROMIUM_MINIMUM_TAG_FILE="$t/no-minimum" UPDATE_SIGNING_PUBLIC_KEY="$t/key.pub" \
    CLOUDCHROMIUM_UPDATE_SIGNING_KEY="$(cat "$t/key.pem")" \
    EXPECTED_SHA256="$(output "$name" sha256)" LINUX_GLIBC="$(output "$name" glibc)" "$@" \
    bash infra/ci/publish-release-platform.sh sign linux "$t/$name.runner/release-package" >> "$t/$name.log" 2>&1
}
upload() { # <name> <switch file>
  env -i "${common[@]}" RUNNER_TEMP="$t/$1.runner" CLOUDCHROMIUM_MACHINE_SWITCH="$2" \
    GH_TOKEN=a-token GH_STATE="$t/$1.gh" bash infra/ci/publish-release-platform.sh upload linux >> "$t/$1.log" 2>&1
}
publish() { package "$1" "$2" && sign "$1" "$2" && upload "$1" "$2"; }
refused() { # <what> <name> <pattern> <cmd...>
  local what="$1" name="$2" pattern="$3"
  shift 3
  if "$@"; then echo "$what was accepted"; exit 1; fi
  grep -qE -- "$pattern" "$t/$name.log" || { echo "$what failed for another reason:"; cat "$t/$name.log"; exit 1; }
}

# Switched off (and with no switch file at all) the release ships no program, not even one that came
# with the browser's package or that a job built, and the manifest offers none.
for name in off missing; do
  publish "$name" "$t/$name" || { cat "$t/$name.log"; exit 1; }
  out="$t/$name.runner/release-assets-linux"
  mkdir "$t/shipped-$name"
  tar -xzf "$out/$asset" -C "$t/shipped-$name"
  test ! -e "$t/shipped-$name/cloudchromium"
  ! grep -q 'cloudchromium$' "$t/shipped-$name/SHA256SUMS"
  (cd "$t/shipped-$name" && sha256sum --strict --check --quiet SHA256SUMS)
  ! grep -q machineProgram "$out/update-linux-x86_64.json"
done
refused "a switch that says neither on nor off" typo 'must say on or off' package typo "$t/typo"
# A release never goes without the program of paired computers.
refused "a release without the cloudchromium program" none CLOUDCHROMIUM_MACHINE_PROGRAM \
  package none "$t/on" CLOUDCHROMIUM_MACHINE_PROGRAM=
test ! -s "$t/none.output"
# Nor one that needs a newer glibc than we support.
refused "a package that needs a too new glibc" glibc 'above the supported limit' package glibc "$t/on" FAKE_GLIBC=2.39
test ! -s "$t/glibc.output"

publish full "$t/on" || { cat "$t/full.log"; exit 1; }
a="$t/full.runner/release-assets-linux"
tar -xzf "$a/$asset" -C "$t" ./cloudchromium-release.json
python3 -I - "$t/cloudchromium-release.json" "$a/update-linux-x86_64.json" "$a/$asset" <<'PY'
import hashlib, json, os, sys
stamp, manifest, asset = (sys.argv[1], json.load(open(sys.argv[2])), sys.argv[3])
stamp = json.load(open(stamp))
assert stamp["tag"] == "v2026-12-18" and stamp["platform"] == "linux-x86_64", stamp
assert manifest["tag"] == "v2026-12-18" and manifest["platform"] == "linux-x86_64", manifest
assert manifest["url"] == "https://github.com/W3DevTech/cloud-chromium/releases/download/v2026-12-18/" + os.path.basename(asset)
assert manifest["size"] == os.path.getsize(asset)
assert manifest["sha256"] == hashlib.sha256(open(asset, "rb").read()).hexdigest()
assert manifest["machineProgram"] is True and manifest["minimumTag"] is None, manifest
PY
mkdir "$t/shipped"
tar -xzf "$a/$asset" -C "$t/shipped"
(cd "$t/shipped" && sha256sum --strict --check --quiet SHA256SUMS)
test -x "$t/shipped/cloudchromium"
cmp "$t/shipped/cloudchromium" "$t/program"
[[ "$(grep -c '  cloudchromium$' "$t/shipped/SHA256SUMS")" == 1 ]]
grep -qx 'Linux glibc required: 2.25 or newer (committed limit; the release fails if a package needs more)' "$a/BUILD-INFO.txt"
grep -qx 'Linux glibc needed by this package: 2.17' "$a/BUILD-INFO.txt"
# Provenance: the fingerprint of the whole chromium/ folder, not a patch digest.
grep -qx "Native source fingerprint: $(bash scripts/chromium/source-fingerprint.sh)" "$a/BUILD-INFO.txt"
! grep -qi 'patch SHA-256' "$a/BUILD-INFO.txt"
base64 -d "$a/update-linux-x86_64.json.sig" > "$t/sig"
openssl pkeyutl -verify -rawin -pubin -inkey "$t/key.pub" -in "$a/update-linux-x86_64.json" -sigfile "$t/sig" >/dev/null
for file in "$asset" SHA256SUMS-linux.txt update-linux-x86_64.json update-linux-x86_64.json.sig BUILD-INFO.txt; do
  grep -qxF "$a/$file" "$t/full.gh" || { echo "$file was not uploaded"; exit 1; }
done

# Only the package that the packaging job made is signed. A job that has run it can
# replace the artifact between the two.
package swapped "$t/on" || { cat "$t/swapped.log"; exit 1; }
echo more >> "$t/swapped.runner/release-package/$asset"
refused "a package replaced after it was made" swapped 'not the one the packaging job made' sign swapped "$t/on"
test ! -e "$t/swapped.runner/release-assets-linux"
refused "a release with nothing signed" swapped 'was not made by the sign phase' upload swapped "$t/on"
test ! -e "$t/swapped.gh"
refused "a sign step without the digest" swapped 'EXPECTED_SHA256' sign swapped "$t/on" EXPECTED_SHA256=

# The oldest safe release comes from the committed file, and is never newer than the release itself.
package floor "$t/on" || { cat "$t/floor.log"; exit 1; }
echo v2026-12-01 > "$t/minimum"
sign floor "$t/on" CLOUDCHROMIUM_MINIMUM_TAG_FILE="$t/minimum" || { cat "$t/floor.log"; exit 1; }
grep -q '"minimumTag":"v2026-12-01"' "$t/floor.runner/release-assets-linux/update-linux-x86_64.json"
for wrong in v2027-01-01 latest ''; do
  echo "$wrong" > "$t/minimum"
  refused "the oldest safe release '$wrong'" floor 'minimum-tag.txt must say' \
    sign floor "$t/on" CLOUDCHROMIUM_MINIMUM_TAG_FILE="$t/minimum"
done

test ! -e "$t/executed" || { echo "publishing ran a program of the package"; exit 1; }
echo "publish-release-platform: OK"
