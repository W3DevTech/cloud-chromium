#!/usr/bin/env bash
# Install the pinned Bun runtime and browser service dependencies in the Debian guest.
set -euo pipefail
sudo cloud-init status --wait
sudo apt-get update -qq
sudo env DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
  ca-certificates curl iproute2 openssl docker.io docker-cli ffmpeg fonts-liberation libasound2t64 libatk-bridge2.0-0t64 \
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
