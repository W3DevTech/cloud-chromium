#!/usr/bin/env bash
# Remove disposable acceptance WireGuard interfaces on the ephemeral runner.
set -euo pipefail
role=${1:?linux or mac required}
state="$RUNNER_TEMP/cloud-chromium-guest"
case "$role" in
  mac)
    for config in "$state/ccworker-alt.conf" "$state/ccworker.conf"; do
      [[ -f "$config" ]] || continue
      sudo "$(command -v wg-quick)" down "$config" >/dev/null 2>&1 || true
    done
    ;;
  linux)
    config="$state/ccworker.conf"
    if [[ -f "$config" ]]; then
      sudo "$(command -v wg-quick)" down "$config" >/dev/null 2>&1 || true
    fi
    ;;
  *) exit 2 ;;
esac
