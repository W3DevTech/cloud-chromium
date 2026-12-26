#!/usr/bin/env bash
# Compiles the `cloudchromium` program of a paired computer into one file for
# linux-x64. It belongs beside the `CloudChromium` binary of the same build.
#
# Usage: build.sh [output] [entry]
set -euo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
output="$(realpath -m "${1:-$repo/dist/cloudchromium}")"
entry="$(realpath "${2:-$repo/apps/machine/src/entry.ts}")"
mkdir -p "$(dirname "$output")"
cd "$(dirname "$output")"
# Without these two, the program would take settings and code from a `.env` or
# `bunfig.toml` of whatever folder it is started in.
bun build --compile --target=bun-linux-x64 \
  --no-compile-autoload-dotenv --no-compile-autoload-bunfig \
  --outfile="$output" "$entry"
