#!/usr/bin/env bash
# Redact a raw run directory into the directory that gets uploaded.
#
#   bash redact.sh RAW_DIR OUT_DIR [--text-only]
#
# Secret values read from the fixture state (Dex fixture credentials, native
# bridge token, control-plane bearer) are replaced literally on top of the
# pattern rules in redact.ts. VNC_PASSWORD, TS_AUTHKEY, GH_TOKEN and
# GITHUB_TOKEN are literal-replaced only if they happen to be in this
# environment; the workflow's redact steps do not set them, so for those the
# pattern rules (tskey-, ghp_/github_pat_, key=value) and default-deny file
# selection are what protect the output. Nothing is printed except counts.
#
# --text-only never copies PNG/MP4 (the live session, where a human drives the
# browser; its screen must not be uploaded).
set -euo pipefail
raw="${1:?usage: redact.sh RAW_DIR OUT_DIR [--text-only]}"
out="${2:?usage: redact.sh RAW_DIR OUT_DIR [--text-only]}"
shift 2
case "${1:-}" in
  "" | --text-only) ;;
  *) echo "unknown option $1" >&2; exit 2 ;;
esac
mode_args=("$@")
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
bun "$here/redact.ts" "$raw" "$out" "${mode_args[@]}" "${args[@]}"
