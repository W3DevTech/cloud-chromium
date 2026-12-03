#!/usr/bin/env bash
# Run the native viewer sign-in journey on macOS through loopback SSH forwards.
set -euo pipefail

if [[ $# -lt 2 || $# -gt 4 ]]; then
  echo "Usage: $0 /path/to/chrome /path/to/ssh-config [host-alias] [repository-root]" >&2
  exit 2
fi
chrome="$1"
ssh_config="$2"
ssh_target="${3:-linux-worker}"
repo="${4:-$(cd "$(dirname "$0")/../.." && pwd)}"
remote_fixture='ci-fixture/native-login'
[[ -x "$chrome" && -r "$ssh_config" && -f "$repo/tests/integration/native-login-smoke.ts" ]] || {
  echo "Chrome, SSH config, or repository checkout is unavailable" >&2
  exit 2
}

scratch="$(mktemp -d "${TMPDIR:-/tmp}/cloud-chromium-native-login.XXXXXX")"
chmod 700 "$scratch"
tunnel_pid=''
forward_pid_file="$scratch/ssh-forward.pid"
cleanup() {
  if [[ -f "$forward_pid_file" ]]; then
    forward_pid=$(cat "$forward_pid_file")
    if [[ "$forward_pid" =~ ^[1-9][0-9]*$ ]]; then
      kill "$forward_pid" 2>/dev/null || true
      if [[ "$forward_pid" == "$tunnel_pid" ]]; then
        wait "$forward_pid" 2>/dev/null || true
      fi
    fi
  elif [[ -n "$tunnel_pid" ]]; then
    kill "$tunnel_pid" 2>/dev/null || true
    wait "$tunnel_pid" 2>/dev/null || true
  fi
  rm -rf "$scratch"
}
trap cleanup EXIT INT TERM

ssh -F "$ssh_config" "$ssh_target" "test -r ~/$remote_fixture/client.env && test -r ~/$remote_fixture/dex/credentials.json"
scp -F "$ssh_config" \
  "$ssh_target:$remote_fixture/client.env" \
  "$ssh_target:$remote_fixture/dex/credentials.json" \
  "$ssh_target:$remote_fixture/dex/issuer.crt" \
  "$ssh_target:$remote_fixture/worker.crt" \
  "$scratch/"
chmod 600 "$scratch"/*
cat "$scratch/issuer.crt" "$scratch/worker.crt" > "$scratch/client-cas.pem"
chmod 600 "$scratch/client-cas.pem"

ssh -F "$ssh_config" -N -o ExitOnForwardFailure=yes \
  -L 127.0.0.1:19443:127.0.0.1:19443 \
  -L 127.0.0.1:18443:127.0.0.1:18443 \
  -L 127.0.0.1:18888:127.0.0.1:18888 \
  "$ssh_target" > "$scratch/tunnel.log" 2>&1 &
tunnel_pid="$!"
printf '%s\n' "$tunnel_pid" > "$forward_pid_file"
ready=0
for _ in $(seq 1 60); do
  if nc -z 127.0.0.1 19443 && nc -z 127.0.0.1 18443 && nc -z 127.0.0.1 18888; then
    ready=1
    break
  fi
  kill -0 "$tunnel_pid" 2>/dev/null || break
  sleep 1
done
if [[ "$ready" != 1 ]]; then
  echo "SSH fixture forwards did not become ready" >&2
  exit 1
fi

set -a
# This file contains only test origins and Space scope, never an auth token.
source "$scratch/client.env"
set +a
export CLOUD_CHROME_TEST_CHROME_BINARY="$chrome"
export CLOUD_CHROME_TEST_DEX_CREDENTIALS="$scratch/credentials.json"
export CLOUD_CHROME_TEST_DEX_CA="$scratch/issuer.crt"
export NODE_EXTRA_CA_CERTS="$scratch/client-cas.pem"
export CLOUD_CHROME_TEST_SSH_CONFIG="$ssh_config"
export CLOUD_CHROME_TEST_SSH_TARGET="$ssh_target"
export CLOUD_CHROME_TEST_FIXTURE_DIR="$scratch"

if [[ "${CLOUD_CHROME_TEST_PRODUCT_HTTPS_ONLY:-0}" == 1 ]]; then
  CLOUD_CHROME_TEST_SYSTEM_STORE=1 bun "$repo/infra/worker-image/product-https-client.ts" verify
  exit 0
fi

viewer_checks=(--client-only --restart-checks --sidebar-tab-check)
if [[ "${CLOUD_CHROME_TEST_NETWORK_PROFILE:-false}" == true ]]; then
  [[ "${CLOUD_CHROME_TEST_WORKER_NETWORK:-}" == native-wireguard ]] || {
    echo 'The bandwidth/loss viewer profile requires worker_network=native-wireguard' >&2
    exit 2
  }
  viewer_checks+=(--bandwidth-loss-check)
fi
if [[ "${CLOUD_CHROME_TEST_NETWORK_CHANGE:-false}" == true ]]; then
  [[ -f "$RUNNER_TEMP/cloud-chromium-guest/ccworker-alt.conf" ]] || {
    echo 'Network-change check requested, but the relay did not provide the alternate peer' >&2
    exit 2
  }
  viewer_checks+=(--network-change-check)
  export CLOUD_CHROME_TEST_NETWORK_SWITCH="$repo/infra/ci/switch-macos-worker-network.sh"
  export CLOUD_CHROME_TEST_SSH_FORWARD_PID_FILE="$forward_pid_file"
fi

# Each journey has its own browser and product session. Preserve every failure
# while still collecting independent evidence from the other journeys.
journey_status=0
report=${CLOUD_CHROME_TEST_JOURNEY_REPORT:-}
if [[ -n "$report" ]]; then
  printf 'started_utc\tfinished_utc\touter_revision\tjourney\texit_status\n' > "$report"
  revision=$(git -C "$repo" rev-parse HEAD)
fi
run_journey() {
  local name=$1 started code=0
  shift
  started=$(date -u '+%Y-%m-%dT%H:%M:%SZ')
  "$@" || code=$?
  if (( code == 0 )); then
    printf 'PASS %s\n' "$name"
  else
    printf 'FAIL %s (exit %d)\n' "$name" "$code" >&2
    journey_status=1
  fi
  if [[ -n "$report" ]]; then
    printf '%s\t%s\t%s\t%s\t%d\n' "$started" "$(date -u '+%Y-%m-%dT%H:%M:%SZ')" \
      "$revision" "$name" "$code" >> "$report"
  fi
}
run_journey "native viewer and worker restart" \
  bun "$repo/tests/integration/native-login-smoke.ts" "${viewer_checks[@]}"
# The first journey can fail either side of the restart. Read the worker's
# current published scope before starting another independent client.
scp -F "$ssh_config" "$ssh_target:$remote_fixture/client.env" "$scratch/current-client.env"
set -a
source "$scratch/current-client.env"
set +a
run_journey "atomic local-to-worker move" bun "$repo/tests/integration/local-source-move-smoke.ts"
run_journey "product HTTPS acceptance" env CLOUD_CHROME_TEST_SYSTEM_STORE=1 \
  bun "$repo/infra/worker-image/product-https-client.ts" verify
scp -F "$ssh_config" "$ssh_target:$remote_fixture/native-bridge.token" "$scratch/native-bridge.token"
chmod 0600 "$scratch/native-bridge.token"
run_journey "native cross-Space drag cancel and reopen" env CLOUD_CHROME_TEST_BRIDGE_FILE="$scratch/native-bridge.token" \
  bun "$repo/tests/integration/native-login-smoke.ts" --client-only --cross-space-drag-smoke
run_journey "two native Spaces and browser restart" env CLOUD_CHROME_TEST_BRIDGE_FILE="$scratch/native-bridge.token" \
  bun "$repo/tests/integration/native-login-smoke.ts" --client-only --two-space-smoke
run_journey "registered native local-to-Cloud transfer" env CLOUD_CHROME_TEST_BRIDGE_FILE="$scratch/native-bridge.token" \
  bun "$repo/tests/integration/native-login-smoke.ts" --client-only --local-move-ui-smoke
exit "$journey_status"
