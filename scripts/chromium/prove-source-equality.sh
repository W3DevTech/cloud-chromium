#!/usr/bin/env bash
# Prove the chromium/ layout gives the same git tree id as a reference (default: the old single patch from commit 21bc619).
# See scripts/chromium/source-layout.py --help for the options.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
exec python3 "$here/source-layout.py" equal "$@"
