#!/usr/bin/env bash
# Stop the Xvfb and openbox processes recorded by start-desktop.sh.
set -euo pipefail
run_dir="${1:?usage: stop-desktop.sh RUN_DIR}"
file="$run_dir/desktop.env"
[[ -f "$file" ]] || exit 0
for name in OPENBOX_PID XVFB_PID; do
  pid="$(sed -n "s/^$name=//p" "$file")"
  if [[ "$pid" =~ ^[1-9][0-9]*$ ]] && kill -0 "$pid" 2>/dev/null; then
    kill "$pid" 2>/dev/null || true
    for _ in $(seq 1 50); do
      kill -0 "$pid" 2>/dev/null || break
      sleep 0.1
    done
  fi
done
