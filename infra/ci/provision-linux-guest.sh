#!/usr/bin/env bash
set -euo pipefail
state="$RUNNER_TEMP/cloud-chromium-guest"
repo="$GITHUB_WORKSPACE"
config="$state/ssh-config"
transfer=(ssh -F "$config" linux-worker)
fingerprint_file="$RUNNER_TEMP/worker/linux-worker-source.fingerprint"
expected_source_fingerprint="${CLOUD_CHROME_VERIFIED_LINUX_SOURCE_FINGERPRINT:-$(bash "$repo/scripts/chromium/source-fingerprint.sh")}"
[[ "$expected_source_fingerprint" =~ ^[0-9a-f]{64}$ ]]
test "$(cat "$fingerprint_file")" = "$expected_source_fingerprint"
if [[ -n "${CLOUD_CHROME_VERIFIED_LINUX_PACKAGE_SHA256:-}" ]]; then
  printf '%s  %s\n' "$CLOUD_CHROME_VERIFIED_LINUX_PACKAGE_SHA256" \
    "$RUNNER_TEMP/worker/linux-worker.tar.gz" | shasum -a 256 --check
fi
tar -czf "$state/project.tar.gz" -C "$repo" --exclude='.git' --exclude='node_modules' \
  apps packages services tests infra scripts package.json SKILL.md
scp -F "$config" "$state/project.tar.gz" "$RUNNER_TEMP/worker/linux-worker.tar.gz" linux-worker:
"${transfer[@]}" 'bash -se' < "$repo/infra/ci/install-guest-tools.sh"
"${transfer[@]}" 'bash -se' <<'GUEST'
set -euo pipefail
sudo mkdir -p /opt/cloud-chromium
sudo tar -xzf linux-worker.tar.gz -C /opt/cloud-chromium
(cd /opt/cloud-chromium && sha256sum --quiet -c SHA256SUMS && ./CloudChromium --version)
mkdir project
tar -xzf project.tar.gz -C project
cd project
bun install --ignore-scripts
GUEST
