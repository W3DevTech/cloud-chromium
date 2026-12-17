#!/usr/bin/env bash
# Local test for publish-release-platform.sh: a fake Linux package, a stub `gh`
# and a throwaway Ed25519 key. Checks that the archive carries the release
# identity and that the update manifest is complete and its signature verifies.
# Usage: bash infra/ci/test-publish-release-platform.sh   (from the repo root)
set -euo pipefail
t="$(mktemp -d)"
trap 'rm -rf "$t"' EXIT
mkdir -p "$t/in" "$t/bundle" "$t/bin" "$t/runner"
printf '#!/bin/sh\necho "CloudChromium 155.0.8052.0"\n' > "$t/bundle/CloudChromium"
chmod +x "$t/bundle/CloudChromium"
(cd "$t/bundle" && sha256sum CloudChromium > SHA256SUMS)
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

PATH="$t/bin:$PATH" GH_STATE="$t/state" RELEASE_TAG=v2026-12-18 GITHUB_SHA="$(git rev-parse HEAD)" \
  GITHUB_REPOSITORY=W3DevTech/cloud-chromium RUNNER_TEMP="$t/runner" UPDATE_SIGNING_PUBLIC_KEY="$t/key.pub" \
  CLOUDCHROMIUM_UPDATE_SIGNING_KEY="$(cat "$t/key.pem")" \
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
PY
base64 -d "$a/update-linux-x86_64.json.sig" > "$t/sig"
openssl pkeyutl -verify -rawin -pubin -inkey "$t/key.pub" -in "$a/update-linux-x86_64.json" -sigfile "$t/sig" >/dev/null
echo "publish-release-platform: OK"
