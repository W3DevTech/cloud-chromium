#!/usr/bin/env bash
set -euo pipefail
state="$RUNNER_TEMP/cloud-chromium-guest"
repo="$GITHUB_WORKSPACE"
config="$state/ssh-config"
transfer=(ssh -F "$config" linux-worker)
sha256sum_file="$RUNNER_TEMP/worker/linux-worker-source.sha256"
test "$(shasum -a 256 "$repo/scripts/chromium/macos-source.patch" | awk '{print $1}')" = "$(cat "$sha256sum_file")"
tar -czf "$state/project.tar.gz" -C "$repo" --exclude='.git' --exclude='node_modules' \
  apps packages services tests infra scripts package.json SKILL.md
scp -F "$config" "$state/project.tar.gz" "$RUNNER_TEMP/worker/linux-worker.tar.gz" linux-worker:
"${transfer[@]}" 'bash -se' < "$repo/infra/ci/install-guest-tools.sh"
"${transfer[@]}" 'bash -se' <<'GUEST'
set -euo pipefail
sudo mkdir -p /opt/cloud-chromium
sudo tar -xzf linux-worker.tar.gz -C /opt/cloud-chromium
(cd /opt/cloud-chromium && sha256sum --quiet -c SHA256SUMS && ./chrome --version)
mkdir project
tar -xzf project.tar.gz -C project
cd project
bun install --ignore-scripts
GUEST
