#!/usr/bin/env bash
# Apply the chromium/ layout (overlay, branding rules, patches) to a clean pinned Chromium checkout.
# See scripts/chromium/source-layout.py --help for the options.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
exec python3 "$here/source-layout.py" apply "$@"
