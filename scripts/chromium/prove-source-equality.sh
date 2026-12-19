#!/usr/bin/env bash
# Prove two things about the chromium/ folder with `source-layout.py equal`:
#   prove-source-equality.sh            the LEGACY 155 layout (read from git history, commit a92b45a) gives
#                                       the same git tree id as the old single patch from commit 21bc619.
#                                       Needs a checkout holding the 155 base f1f1c8be (set CC_FORK_DIR if
#                                       deps/chromium has moved on; its object store is only read).
#   prove-source-equality.sh ARGS...    anything else is passed to `source-layout.py equal`, for example
#                                       --reference-tree TREE or --reference-patch FILE on the current base.
# See scripts/chromium/source-layout.py --help for the options.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
if [[ $# -eq 0 ]]; then
  exec python3 "$here/source-layout.py" equal --legacy
fi
exec python3 "$here/source-layout.py" equal "$@"
