#!/usr/bin/env bash
# Print (or --write / --check) the fingerprint of the whole chromium/ folder.
# See scripts/chromium/source-layout.py --help for the options.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
exec python3 "$here/source-layout.py" fingerprint "$@"
