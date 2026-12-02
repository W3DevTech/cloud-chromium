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
cleanup() {
  if [[ -n "$tunnel_pid" ]]; then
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

bun "$repo/tests/integration/native-login-smoke.ts" --client-only --restart-checks
# The native restart check retrieved the replacement worker scope over pinned SSH.
set -a
source "$scratch/restarted-client.env"
set +a
bun "$repo/tests/integration/local-source-move-smoke.ts"
CLOUD_CHROME_TEST_SYSTEM_STORE=1 bun "$repo/infra/worker-image/product-https-client.ts" verify
# The two-Space pass creates fresh native local Spaces through the authenticated
# native bridge route. Only the private test token is copied over pinned SSH.
scp -F "$ssh_config" "$ssh_target:$remote_fixture/native-bridge.token" "$scratch/native-bridge.token"
chmod 0600 "$scratch/native-bridge.token"
CLOUD_CHROME_TEST_BRIDGE_FILE="$scratch/native-bridge.token" \
  bun "$repo/tests/integration/native-login-smoke.ts" --client-only --two-space-smoke
printf 'PASS macOS Chromium native browser sign-in, pinned origin, atomic local-to-guest tab move, sign-out, and navigation teardown\n'
