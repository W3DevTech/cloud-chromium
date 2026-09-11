#!/usr/bin/env bash
set -euo pipefail

# Keep submodule metadata aligned with .gitmodules before initializing.
git submodule sync -- deps/chromium

# Initialize and update only the Chromium submodule (including nested submodules).
git submodule update --init --recursive deps/chromium

# Install workspace dependencies.
if command -v bun >/dev/null 2>&1; then
  bun install
elif command -v npm >/dev/null 2>&1; then
  npm install
fi
