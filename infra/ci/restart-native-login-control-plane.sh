#!/usr/bin/env bash
# Restart the persistent native-login worker and print no credentials.
set -euo pipefail
umask 077
state="$HOME/ci-fixture/native-login"
repo="$HOME/project"

pid="$(cat "$state/control-plane.pid")"
if ! [[ "$pid" =~ ^[1-9][0-9]*$ ]] ||
   ! grep -Fxzq 'services/control-plane/src/serve-entry.ts' "/proc/$pid/cmdline" ||
   ! grep -Fxzq "CLOUD_CHROME_STATE_PATH=$state/control-state.json" "/proc/$pid/environ"; then
  echo "The recorded PID does not identify this fixture's control plane" >&2
  exit 1
fi
bash "$state/native-command-gate-control.sh" clear
kill -TERM "$pid"
for _ in $(seq 1 60); do
  if ! kill -0 "$pid" 2>/dev/null; then
    break
  fi
  sleep 1
done
if kill -0 "$pid" 2>/dev/null; then
  echo "Control plane did not stop cleanly" >&2
  exit 1
fi

cd "$repo"
set -a
source "$state/server.env"
set +a
control_port="${CLOUD_CHROME_CONTROL_PORT:-8787}"
product_port="${CLOUD_CHROME_TEST_FIXTURE_PRODUCT_PORT:-18443}"
dex_port="${CLOUD_CHROME_TEST_FIXTURE_DEX_PORT:-19443}"
fixture_port="${CLOUD_CHROME_TEST_FIXTURE_PAGE_PORT:-18888}"
restart_log=$(mktemp "$state/logs/control-plane-restart.XXXXXX")
nohup bun services/control-plane/src/serve-entry.ts \
  > "$restart_log" 2>&1 < /dev/null &
replacement_pid=$!
echo "$replacement_pid" > "$state/control-plane.pid.next"
mv "$state/control-plane.pid.next" "$state/control-plane.pid"

ready=0
for _ in $(seq 1 120); do
  if ! kill -0 "$replacement_pid" 2>/dev/null; then
    break
  fi
  if grep -Fq '{"service":"cloud-chrome-control-plane"' "$restart_log" &&
     curl --silent --fail "http://127.0.0.1:$control_port/healthz" >/dev/null && \
     curl --silent --show-error --cacert "$state/worker.crt" --fail \
       "https://127.0.0.1:$product_port/healthz" >/dev/null; then
    ready=1
    break
  fi
  sleep 1
done
if [[ "$ready" != 1 ]]; then
  echo "Control plane restart failed; inspect private guest logs" >&2
  exit 1
fi
bun -e '
const log = await Bun.file(process.argv[1]).text();
const line = log.split("\n").filter(value => value.startsWith("{\"service\":\"cloud-chrome-control-plane\""))
  .findLast(value => value.includes("\"runtime\":\"chromium\""));
if (!line) throw new Error("control-plane-start-record-missing");
const state = JSON.parse(line);
const pins = process.argv[2];
const output = {
  CLOUD_CHROME_TEST_DEX_ISSUER: `https://127.0.0.1:${process.env.CLOUD_CHROME_TEST_FIXTURE_DEX_PORT || "19443"}/dex`,
  CLOUD_CHROME_TEST_PRODUCT_ORIGIN: `https://127.0.0.1:${process.env.CLOUD_CHROME_TEST_FIXTURE_PRODUCT_PORT || "18443"}`,
  CLOUD_CHROME_TEST_GATEWAY_CONTAINER: process.env.CLOUD_CHROME_TEST_GATEWAY_CONTAINER || "cloud-chromium-native-login-gateway",
  CLOUD_CHROME_TEST_SPACE_ID: state.spaceId,
  CLOUD_CHROME_TEST_PAGE_ID: state.pageId,
  CLOUD_CHROME_TEST_EPOCH: String(state.epoch),
  CLOUD_CHROME_TEST_RUNTIME_GENERATION: String(state.runtimeGeneration),
  CLOUD_CHROME_TEST_REMOTE_URL: `http://127.0.0.1:${process.env.CLOUD_CHROME_TEST_FIXTURE_PAGE_PORT || "18888"}/`,
  CLOUD_CHROME_TEST_CERT_SPKI_PINS: pins
};
for (const [key, value] of Object.entries(output)) console.log(key + "=" + value);
' "$restart_log" \
  "$(openssl x509 -in "$state/worker.crt" -noout -pubkey | openssl pkey -pubin -outform DER | openssl dgst -sha256 -binary | openssl base64 -A)" \
  > "$state/client.env.next"
mv "$state/client.env.next" "$state/client.env"
printf 'Control plane restarted with a new runtime generation.\n'
