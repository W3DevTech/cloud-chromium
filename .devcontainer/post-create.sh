#!/usr/bin/env bash
set -euo pipefail

# Keep submodule metadata aligned with .gitmodules before initializing.
git submodule sync -- deps/chromium

# Initialize the pinned source; gclient resolves Chromium's native dependencies.
git submodule update --init --depth 1 deps/chromium

if [[ -f bun.lock || -f bun.lockb ]]; then
  bun install --frozen-lockfile
else
  bun install
fi
