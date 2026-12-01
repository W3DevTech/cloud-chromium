#!/usr/bin/env bash
set -euo pipefail

# Keep submodule metadata aligned with .gitmodules before initializing.
git submodule sync -- deps/chromium

# Initialize and update only the Chromium submodule (including nested submodules).
git submodule update --init --recursive deps/chromium
bash scripts/chromium/apply-source-patch.sh

if [[ -f bun.lock || -f bun.lockb ]]; then
  bun install --frozen-lockfile
else
  bun install
fi
