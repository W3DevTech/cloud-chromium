#!/usr/bin/env bash
# Start private Dex, product gateway, and browser fixture services in the Debian guest.
set -euo pipefail
umask 077

repo="$HOME/project"
root="$HOME/ci-fixture"
state="$root/native-login"
chrome_binary="${CLOUD_CHROME_TEST_CHROME_BINARY:-/opt/cloud-chromium/CloudChromium}"
dex_port="${CLOUD_CHROME_TEST_FIXTURE_DEX_PORT:-19443}"
product_port="${CLOUD_CHROME_TEST_FIXTURE_PRODUCT_PORT:-18443}"
fixture_port="${CLOUD_CHROME_TEST_FIXTURE_PAGE_PORT:-18888}"
control_port="${CLOUD_CHROME_TEST_FIXTURE_CONTROL_PORT:-8787}"
gate_port="${CLOUD_CHROME_TEST_FIXTURE_GATE_PORT:-8788}"
no_sandbox="${CLOUD_CHROME_TEST_NO_SANDBOX:-false}"
frame_phase_timing="${CLOUD_CHROME_TEST_FRAME_PHASE_TIMING:-0}"
export CLOUD_CHROME_TEST_FIXTURE_DEX_PORT="$dex_port"
export CLOUD_CHROME_TEST_FIXTURE_PRODUCT_PORT="$product_port"
export CLOUD_CHROME_TEST_FIXTURE_PAGE_PORT="$fixture_port"
if [[ "$frame_phase_timing" != 0 && "$frame_phase_timing" != 1 ]]; then
  echo "CLOUD_CHROME_TEST_FRAME_PHASE_TIMING must be 0 or 1" >&2
  exit 2
fi
if [[ "$no_sandbox" != true && "$no_sandbox" != false ]]; then
  echo "CLOUD_CHROME_TEST_NO_SANDBOX must be true or false" >&2
  exit 2
fi
if [[ ! -f "$repo/services/auth-server/start-local.sh" || ! -x "$chrome_binary" ]]; then
  echo "Expected checkout at ~/project and an executable packaged browser" >&2
  exit 2
fi
for port in "$dex_port" "$product_port" "$fixture_port" "$control_port" "$gate_port"; do
  if [[ ! "$port" =~ ^[1-9][0-9]{0,4}$ ]] || ((port > 65535)); then
    echo "Invalid native-login fixture port" >&2
    exit 2
  fi
done
mkdir -m 700 -p "$root"
chmod 0700 "$root"
if [[ -e "$state" || -L "$state" ]]; then
  bash "$repo/infra/ci/stop-native-login-fixture.sh" --remove-state
fi
for port in "$dex_port" "$product_port" "$fixture_port" "$control_port" "$gate_port"; do
  if ss -H -ltn "sport = :$port" | grep -q .; then
    echo "Required fixture port $port is already in use" >&2
    exit 2
  fi
done
mkdir -m 700 "$state"
chmod 0700 "$state"
printf 'cloud-chromium-native-login-fixture-v1\n' > "$state/.fixture-owner"
chmod 0600 "$state/.fixture-owner"
mkdir -m 700 "$state/logs" "$state/profiles" "$state/command-gate"
install -m 0700 infra/ci/native-command-gate-control.sh "$state/native-command-gate-control.sh"

cd "$repo"
openssl req -x509 -newkey rsa:2048 -nodes -days 2 \
  -keyout "$state/worker.key" -out "$state/worker.crt" \
  -subj '/CN=127.0.0.1' -addext 'subjectAltName=IP:127.0.0.1' \
  > /dev/null 2> "$state/logs/worker-cert.log"
chmod 0444 "$state/worker.crt"

# Use fresh private two-account credentials for every hosted fixture run. The
# order is part of the existing client contract: owner first, agent second.
account_suffix="$(openssl rand -hex 8)"
owner_password="$(openssl rand -hex 32)"
agent_password="$(openssl rand -hex 32)"
gateway_name="cloud-chromium-native-login-$account_suffix"
printf '%s\n' "$gateway_name" > "$state/gateway-container-name"
chmod 0600 "$state/gateway-container-name"
printf '[\n  {"email":"owner-%s@example.invalid","password":"%s"},\n  {"email":"agent-%s@example.invalid","password":"%s"}\n]\n' \
  "$account_suffix" "$owner_password" "$account_suffix" "$agent_password" \
  > "$state/operator-accounts.json"
unset owner_password agent_password
chmod 0600 "$state/operator-accounts.json"

cat > "$state/fixture.ts" <<TS
import { serveNativeViewerFixture } from "$repo/tests/fixtures/native-viewer-server.ts";
const server = serveNativeViewerFixture($fixture_port);
console.log(JSON.stringify({ service: "native-login-fixture", port: server.port }));
TS
nohup bun "$state/fixture.ts" > "$state/logs/fixture.log" 2>&1 < /dev/null &
echo "$!" > "$state/fixture.pid"

CLOUD_CHROME_AUTH_MODE=operator \
CLOUD_CHROME_AUTH_PORT="$dex_port" \
CLOUD_CHROME_AUTH_CREDENTIALS_FILE="$state/operator-accounts.json" \
  bash services/auth-server/start-local.sh "$state/dex" > "$state/logs/dex-start.log" 2>&1
mv "$state/operator-accounts.json" "$state/dex/credentials.json"
chmod 0600 "$state/dex/credentials.json"

# Exercise ordinary container restart and prove both issuer signing material
# and account identity survive before the Mac receives the fixture bundle.
curl --silent --show-error --fail --cacert "$state/dex/issuer.crt" \
  "https://127.0.0.1:$dex_port/dex/.well-known/openid-configuration" > "$state/dex/discovery.before.json"
curl --silent --show-error --fail --cacert "$state/dex/issuer.crt" \
  "https://127.0.0.1:$dex_port/dex/keys" > "$state/dex/keys.before.json"
cp "$state/dex/owner-subject" "$state/dex/owner-subject.before"
NODE_EXTRA_CA_CERTS="$state/dex/issuer.crt" bun services/auth-server/fixture-owner.ts \
  "https://127.0.0.1:$dex_port/dex" "$state/dex/credentials.json" 1 \
  > "$state/dex/agent-subject.before"
docker stop "$(cat "$state/dex/container-id")" >/dev/null
docker start "$(cat "$state/dex/container-id")" >/dev/null
issuer_ready=0
for _ in $(seq 1 60); do
  if curl --silent --fail --cacert "$state/dex/issuer.crt" \
    "https://127.0.0.1:$dex_port/dex/.well-known/openid-configuration" >/dev/null; then
    issuer_ready=1
    break
  fi
  sleep 1
done
if [[ "$issuer_ready" != 1 ]]; then
  echo "Persistent Dex did not recover after container restart" >&2
  exit 1
fi
curl --silent --show-error --fail --cacert "$state/dex/issuer.crt" \
  "https://127.0.0.1:$dex_port/dex/.well-known/openid-configuration" > "$state/dex/discovery.after.json"
curl --silent --show-error --fail --cacert "$state/dex/issuer.crt" \
  "https://127.0.0.1:$dex_port/dex/keys" > "$state/dex/keys.after.json"
cmp "$state/dex/discovery.before.json" "$state/dex/discovery.after.json"
cmp "$state/dex/keys.before.json" "$state/dex/keys.after.json"
NODE_EXTRA_CA_CERTS="$state/dex/issuer.crt" bun services/auth-server/fixture-owner.ts \
  "https://127.0.0.1:$dex_port/dex" "$state/dex/credentials.json" \
  > "$state/dex/owner-subject.after"
cmp "$state/dex/owner-subject.before" "$state/dex/owner-subject.after"
NODE_EXTRA_CA_CERTS="$state/dex/issuer.crt" bun services/auth-server/fixture-owner.ts \
  "https://127.0.0.1:$dex_port/dex" "$state/dex/credentials.json" 1 \
  > "$state/dex/agent-subject.after"
cmp "$state/dex/agent-subject.before" "$state/dex/agent-subject.after"
printf 'Persistent Dex restart preserved discovery, signing keys, and both account subjects; PKCE login succeeded.\n' \
  >> "$state/logs/dex-start.log"
rm -f "$state/dex/discovery.before.json" "$state/dex/discovery.after.json" \
  "$state/dex/keys.before.json" "$state/dex/keys.after.json" \
  "$state/dex/owner-subject.before" "$state/dex/owner-subject.after" \
  "$state/dex/agent-subject.before" "$state/dex/agent-subject.after"
cat "$state/dex/issuer.crt" "$state/worker.crt" > "$state/client-cas.pem"
chmod 0444 "$state/client-cas.pem"

cat > "$state/Caddyfile" <<CADDY
{
  admin off
  auto_https disable_redirects
}
https://127.0.0.1:$product_port {
  bind 127.0.0.1
  tls /run/fixture/worker.crt /run/fixture/worker.key
  @product_or_viewer path /product/* /viewer/session
  handle @product_or_viewer {
    reverse_proxy 127.0.0.1:$gate_port {
      header_up X-Forwarded-Host {http.request.hostport}
    }
  }
  handle {
    reverse_proxy 127.0.0.1:$control_port
  }
}
CADDY
caddy_image='caddy@sha256:5f5c8640aae01df9654968d946d8f1a56c497f1dd5c5cda4cf95ab7c14d58648'
docker run --rm --detach --name "$gateway_name" \
  --network host \
  --mount "type=bind,src=$state/Caddyfile,dst=/etc/caddy/Caddyfile,readonly" \
  --mount "type=bind,src=$state/worker.crt,dst=/run/fixture/worker.crt,readonly" \
  --mount "type=bind,src=$state/worker.key,dst=/run/fixture/worker.key,readonly" \
  "$caddy_image" caddy run --config /etc/caddy/Caddyfile \
  > "$state/logs/gateway-start.log" 2>&1

export CLOUD_CHROME_NATIVE_GATE_PORT="$gate_port"
export CLOUD_CHROME_NATIVE_GATE_UPSTREAM="http://127.0.0.1:$control_port"
export CLOUD_CHROME_NATIVE_GATE_STATE_DIR="$state/command-gate"
export CLOUD_CHROME_NATIVE_GATE_ORIGIN="https://127.0.0.1:$product_port"
nohup bun infra/ci/native-command-gate-entry.ts \
  > "$state/logs/native-command-gate.log" 2>&1 < /dev/null &
echo "$!" > "$state/native-command-gate.pid"

auth_token="$(openssl rand -hex 32)"
openssl rand -hex 32 | tr -d '\n' > "$state/native-bridge.token"
chmod 0600 "$state/native-bridge.token"
owner_subject="$(cat "$state/dex/owner-subject")"
cat > "$state/server.env" <<ENV
CLOUD_CHROME_AUTH_TOKEN=$auth_token
CLOUD_CHROME_NATIVE_BRIDGE_TOKEN_FILE=$state/native-bridge.token
CLOUD_CHROME_RUNTIME=chromium
CLOUD_CHROME_CONTROL_HOST=127.0.0.1
CLOUD_CHROME_CONTROL_PORT=$control_port
CLOUD_CHROME_TEST_FIXTURE_DEX_PORT=$dex_port
CLOUD_CHROME_TEST_FIXTURE_PRODUCT_PORT=$product_port
CLOUD_CHROME_TEST_FIXTURE_PAGE_PORT=$fixture_port
CLOUD_CHROME_TEST_FIXTURE_CONTROL_PORT=$control_port
CLOUD_CHROME_TEST_FIXTURE_GATE_PORT=$gate_port
CLOUD_CHROME_TEST_GATEWAY_CONTAINER=$gateway_name
CLOUD_CHROME_NO_SANDBOX=$no_sandbox
CLOUD_CHROME_HEADLESS=true
CLOUD_CHROME_CHROME_BINARY=$chrome_binary
CLOUD_CHROME_USER_DATA_ROOT=$state/profiles
CLOUD_CHROME_STATE_PATH=$state/control-state.json
CLOUD_CHROME_WORKER_LOCATION=cloud
CLOUD_CHROME_TEST_FRAME_PHASE_TIMING=$frame_phase_timing
CLOUD_CHROME_FIXTURE_URL=http://127.0.0.1:$fixture_port/
CLOUD_CHROME_OIDC_ISSUER=https://127.0.0.1:$dex_port/dex
CLOUD_CHROME_OIDC_CLIENT_ID=cloud-chromium
CLOUD_CHROME_OIDC_REDIRECT_URI=http://127.0.0.1:49152/callback
CLOUD_CHROME_PRINCIPAL_ID=$owner_subject
NODE_EXTRA_CA_CERTS=$state/dex/issuer.crt
ENV
chmod 0600 "$state/server.env"
set -a
source "$state/server.env"
set +a
install -m 0700 infra/ci/restart-native-login-control-plane.sh "$state/restart-control-plane.sh"
nohup bun services/control-plane/src/serve-entry.ts \
  > "$state/logs/control-plane.log" 2>&1 < /dev/null &
echo "$!" > "$state/control-plane.pid.next"
mv "$state/control-plane.pid.next" "$state/control-plane.pid"

ready=0
for _ in $(seq 1 120); do
  if curl --silent --fail "http://127.0.0.1:$control_port/healthz" >/dev/null && \
     curl --silent --show-error --cacert "$state/worker.crt" --fail "https://127.0.0.1:$product_port/healthz" >/dev/null && \
     curl --silent --fail "http://127.0.0.1:$gate_port/healthz" | grep -q '^ok' && \
     curl --silent --show-error --cacert "$state/dex/issuer.crt" --fail \
       "https://127.0.0.1:$dex_port/dex/.well-known/openid-configuration" >/dev/null && \
     curl --silent --fail "http://127.0.0.1:$fixture_port/" | grep -q 'Native login fixture'; then
    ready=1
    break
  fi
  if ! kill -0 "$(cat "$state/control-plane.pid")" 2>/dev/null; then
    break
  fi
  sleep 1
done
if [[ "$ready" != 1 ]]; then
  echo "Native login fixture failed to start; inspect private guest logs under ~/ci-fixture/native-login/logs" >&2
  exit 1
fi

bun -e '
const log = await Bun.file(process.argv[1]).text();
const line = log.split("\n").find(value => value.startsWith("{\"service\":\"cloud-chrome-control-plane\""));
if (!line) throw new Error("control-plane-start-record-missing");
const state = JSON.parse(line);
const pins = process.argv[2].split(",");
const output = {
  CLOUD_CHROME_TEST_DEX_ISSUER: `https://127.0.0.1:${process.env.CLOUD_CHROME_TEST_FIXTURE_DEX_PORT || "19443"}/dex`,
  CLOUD_CHROME_TEST_PRODUCT_ORIGIN: `https://127.0.0.1:${process.env.CLOUD_CHROME_TEST_FIXTURE_PRODUCT_PORT || "18443"}`,
  CLOUD_CHROME_TEST_GATEWAY_CONTAINER: process.env.CLOUD_CHROME_TEST_GATEWAY_CONTAINER || "cloud-chromium-native-login-gateway",
  CLOUD_CHROME_TEST_SPACE_ID: state.spaceId,
  CLOUD_CHROME_TEST_PAGE_ID: state.pageId,
  CLOUD_CHROME_TEST_EPOCH: String(state.epoch),
  CLOUD_CHROME_TEST_RUNTIME_GENERATION: String(state.runtimeGeneration),
  CLOUD_CHROME_TEST_REMOTE_URL: `http://127.0.0.1:${process.env.CLOUD_CHROME_TEST_FIXTURE_PAGE_PORT || "18888"}/`,
  CLOUD_CHROME_TEST_CERT_SPKI_PINS: pins.join(",")
};
for (const [key, value] of Object.entries(output)) console.log(key + "=" + value);
' "$state/logs/control-plane.log" \
  "$(openssl x509 -in "$state/worker.crt" -noout -pubkey | openssl pkey -pubin -outform DER | openssl dgst -sha256 -binary | openssl base64 -A)" \
  > "$state/client.env"
chmod 0600 "$state/client.env" "$state/dex/credentials.json"
chmod 0600 "$state/dex/issuer.crt" "$state/worker.crt" "$state/client-cas.pem"

cat > "$state/README.txt" <<'TXT'
Private native-login fixture for the isolated CI guest. Do not upload this directory as an artifact.
client.env: HTTPS origins and Space scope (no bearer)
dex/credentials.json: ephemeral Dex fixture credentials
client-cas.pem, dex/issuer.crt, worker.crt: public test certificates
TXT
chmod 0600 "$state/README.txt"
printf 'Native login fixture ready. Private scp bundle: ~/ci-fixture/native-login\n'
