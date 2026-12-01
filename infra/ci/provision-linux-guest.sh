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
"${transfer[@]}" 'bash -se' <<'GUEST'
set -euo pipefail
sudo cloud-init status --wait
sudo apt-get update -qq
sudo env DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
  ca-certificates openssl docker.io docker-cli ffmpeg fonts-liberation libasound2t64 libatk-bridge2.0-0t64 \
  libatk1.0-0t64 libcups2t64 libdbus-1-3 libdrm2 libgbm1 libglib2.0-0t64 \
  libgtk-3-0t64 libnspr4 libnss3 libpango-1.0-0 libx11-6 libxcb1 libxtst6 \
  libxcomposite1 libxdamage1 libxext6 libxfixes3 libxkbcommon0 libxrandr2 util-linux
sudo systemctl enable --now docker
# Only this temporary VM user operates the disposable fixture containers.
sudo usermod -aG docker cloudtest
image=oven/bun:1.4.2-debian@sha256:4f6e31d1a54d6a3dd312daef655fc998101b5043d52e12592ac293ef04b9bc73
cid=$(sudo docker create "$image")
sudo docker cp "$cid:/usr/local/bin/bun" /usr/local/bin/bun
sudo docker rm "$cid" >/dev/null
test "$(bun --version)" = 1.4.2
sudo mkdir -p /opt/cloud-chromium
sudo tar -xzf linux-worker.tar.gz -C /opt/cloud-chromium
(cd /opt/cloud-chromium && sha256sum --quiet -c SHA256SUMS && ./chrome --version)
mkdir project
tar -xzf project.tar.gz -C project
cd project
bun install --ignore-scripts
GUEST
