#!/usr/bin/env bash
# Start the CloudChromium worker in a launcher-managed boat.dev sandbox.
#
# The launcher runs this with a detached boat command after it creates or
# resumes the sandbox. It passes, for this command only:
#   CLOUD_CHROME_LAUNCHER_ORIGIN  where to check sessions and send heartbeats
#   CLOUD_CHROME_SANDBOX_ID       this sandbox
#   CLOUD_CHROME_SANDBOX_SECRET   per-sandbox secret (moved to a file below)
#   CLOUD_CHROME_PRINCIPAL_ID     the owning account's subject
#   CLOUD_CHROME_PREVIOUS_PRINCIPAL_ID  optional; the owner the saved state may
#                                 still have, which the worker then replaces
#   CLOUD_CHROME_BRIDGE_VALUE     per-sandbox native bridge token (moved to a
#                                 0600 file below)
# The launcher's command prefix may already have written the bridge file and
# set CLOUD_CHROME_NATIVE_BRIDGE_TOKEN_FILE; this script does the same when not.
set -euo pipefail
: "${CLOUD_CHROME_LAUNCHER_ORIGIN:?}" "${CLOUD_CHROME_SANDBOX_ID:?}"
: "${CLOUD_CHROME_SANDBOX_SECRET:?}" "${CLOUD_CHROME_PRINCIPAL_ID:?}"

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
STATE="${CLOUD_CHROME_STATE_DIR:-$HOME/state}"
PORT="${CLOUD_CHROME_CONTROL_PORT:-8787}"
umask 077
mkdir -p "$STATE/profiles"

# Keep the secret out of the environment that Chromium inherits.
printf '%s' "$CLOUD_CHROME_SANDBOX_SECRET" > "$STATE/sandbox-secret"
unset CLOUD_CHROME_SANDBOX_SECRET

# The native bridge credential, so /product/native-spaces/* works.
if [ -z "${CLOUD_CHROME_NATIVE_BRIDGE_TOKEN_FILE:-}" ] && [ -n "${CLOUD_CHROME_BRIDGE_VALUE:-}" ]; then
  mkdir -p "$STATE/bridge"
  chmod 700 "$STATE/bridge"
  rm -f "$STATE/bridge/native-bridge.token"
  printf '%s' "$CLOUD_CHROME_BRIDGE_VALUE" > "$STATE/bridge/native-bridge.token"
  chmod 600 "$STATE/bridge/native-bridge.token"
  export CLOUD_CHROME_NATIVE_BRIDGE_TOKEN_FILE="$STATE/bridge/native-bridge.token"
fi
unset CLOUD_CHROME_BRIDGE_VALUE

# A worker that already answers keeps running (a quick resume keeps processes),
# unless it runs under another owner than the one asked for: after an account
# link the launcher passes a new CLOUD_CHROME_PRINCIPAL_ID (and the previous
# one), and only a fresh start migrates the saved state. $STATE/principal
# records the owner the last start used. A worker with no record that is told
# of a previous owner predates this check, so it is replaced too.
worker_answers() { curl -fsS -m 2 "http://127.0.0.1:$PORT/healthz" >/dev/null 2>&1; }
if worker_answers; then
  saved="$(cat "$STATE/principal" 2>/dev/null || true)"
  if [ "$saved" = "$CLOUD_CHROME_PRINCIPAL_ID" ] ||
    { [ -z "$saved" ] && [ -z "${CLOUD_CHROME_PREVIOUS_PRINCIPAL_ID:-}" ]; }; then
    exit 0
  fi
  echo "Replacing the running worker: it runs under a different owner." >&2
  pkill -TERM -f "infra/boat/worker-entry.ts" || true
  for _ in $(seq 1 30); do
    worker_answers || break
    sleep 1
  done
  if worker_answers; then
    pkill -KILL -f "infra/boat/worker-entry.ts" || true
    sleep 1
  fi
  # Chromium children of the old worker would still hold the profile locks.
  pkill -TERM -f -- "--user-data-dir=$STATE/profiles" || true
  sleep 2
  pkill -KILL -f -- "--user-data-dir=$STATE/profiles" || true
fi

# Chrome's profile locks embed the hostname, and boat gives each new machine a
# new one. A fixed name lets profiles reopen after a move or an unclean stop.
sudo -n hostname cloudchromium-worker

# A local operator token. Users authenticate with product sessions instead.
if [ ! -s "$STATE/operator-token" ]; then
  head -c 32 /dev/urandom | base64 | tr -d '/+=\n' > "$STATE/operator-token"
fi

CHROME="${CLOUD_CHROME_CHROME_BINARY:-$(command -v google-chrome || command -v chromium || true)}"
if [ -z "$CHROME" ]; then
  echo "No Chromium binary found; the golden snapshot must include one." >&2
  exit 1
fi

cd "$REPO"
export CLOUD_CHROME_AUTH_TOKEN_FILE="$STATE/operator-token"
export CLOUD_CHROME_SANDBOX_SECRET_FILE="$STATE/sandbox-secret"
export CLOUD_CHROME_CONTROL_PORT="$PORT"
export CLOUD_CHROME_CHROME_BINARY="$CHROME"
export CLOUD_CHROME_STATE_PATH="$STATE/state.json"
export CLOUD_CHROME_USER_DATA_ROOT="$STATE/profiles"
printf '%s' "$CLOUD_CHROME_PRINCIPAL_ID" > "$STATE/principal"
exec setsid nohup bun infra/boat/worker-entry.ts >>"$STATE/worker.log" 2>&1 < /dev/null
