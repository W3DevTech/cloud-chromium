#!/usr/bin/env bash
# Regenerate chromium/ from the deps/chromium working tree (read-only towards it).
# See scripts/chromium/source-layout.py --help for the options.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
exec python3 "$here/source-layout.py" export "$@"
