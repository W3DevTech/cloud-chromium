#!/usr/bin/env bash
# Redact a raw run directory into the directory that gets uploaded.
#
#   bash redact.sh RAW_DIR OUT_DIR
#
# Secret values known to the job (Dex fixture credentials, native bridge token,
# control-plane bearer, VNC password, Tailscale key) are replaced literally on
# top of the pattern rules in redact.ts. Nothing is printed except counts.
set -euo pipefail
raw="${1:?usage: redact.sh RAW_DIR OUT_DIR}"
out="${2:?usage: redact.sh RAW_DIR OUT_DIR}"
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
state="${VNC_FIXTURE_DIR:-$HOME/ci-fixture/native-login}"
args=()
if [[ -r "$state/dex/credentials.json" ]]; then
  args+=(--dex-credentials "$state/dex/credentials.json")
fi
if [[ -r "$state/native-bridge.token" ]]; then
  CLOUD_CHROME_BRIDGE_TOKEN="$(cat "$state/native-bridge.token")"
  export CLOUD_CHROME_BRIDGE_TOKEN
  args+=(--literal-env CLOUD_CHROME_BRIDGE_TOKEN)
fi
if [[ -r "$state/server.env" ]]; then
  CLOUD_CHROME_AUTH_TOKEN="$(sed -n 's/^CLOUD_CHROME_AUTH_TOKEN=//p' "$state/server.env")"
  export CLOUD_CHROME_AUTH_TOKEN
  args+=(--literal-env CLOUD_CHROME_AUTH_TOKEN)
fi
rm -rf "$out"
bun "$here/redact.ts" "$raw" "$out" "${args[@]}"
