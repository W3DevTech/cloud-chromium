#!/usr/bin/env bash
# Start the CloudChromium worker in a launcher-managed boat.dev sandbox.
#
# The launcher runs this with a detached boat command after it creates or
# resumes the sandbox. It passes, for this command only:
#   CLOUD_CHROME_LAUNCHER_ORIGIN  where to check sessions and send heartbeats
#   CLOUD_CHROME_SANDBOX_ID       this sandbox
#   CLOUD_CHROME_SANDBOX_SECRET   per-sandbox secret (moved to a file below)
#   CLOUD_CHROME_PRINCIPAL_ID     the owning account's subject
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

# A worker that already answers keeps running (a quick resume keeps processes).
if curl -fsS -m 2 "http://127.0.0.1:$PORT/healthz" >/dev/null 2>&1; then
  exit 0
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
exec setsid nohup bun infra/boat/worker-entry.ts >>"$STATE/worker.log" 2>&1 < /dev/null
