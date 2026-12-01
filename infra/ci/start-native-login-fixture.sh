#!/usr/bin/env bash
# Start private Dex, product gateway, and browser fixture services in the Debian guest.
set -euo pipefail
umask 077

repo="$HOME/project"
root="$HOME/ci-fixture"
state="$root/native-login"
if [[ ! -f "$repo/services/auth-server/start-local.sh" || ! -x /opt/cloud-chromium/chrome ]]; then
  echo "Expected checkout at ~/project and browser at /opt/cloud-chromium/chrome" >&2
  exit 2
fi
mkdir -m 700 -p "$root"
for port in 19443 18443 18888 8787; do
  if ss -H -ltn "sport = :$port" | grep -q .; then
    echo "Required fixture port $port is already in use" >&2
    exit 2
  fi
done
mkdir -m 700 "$state"
mkdir -m 700 "$state/logs" "$state/profiles"

cd "$repo"
openssl req -x509 -newkey rsa:2048 -nodes -days 2 \
  -keyout "$state/worker.key" -out "$state/worker.crt" \
  -subj '/CN=127.0.0.1' -addext 'subjectAltName=IP:127.0.0.1' \
  > /dev/null 2> "$state/logs/worker-cert.log"
chmod 0444 "$state/worker.crt"

cat > "$state/fixture.ts" <<TS
import { nativeViewerFixtureHtml } from "$repo/tests/fixtures/native-viewer-page.ts";
let uploaded: Uint8Array | undefined;
const download = new Uint8Array([0, 33, 255, 64, 128]);
const server = Bun.serve({
  hostname: "127.0.0.1",
  port: 18888,
  fetch(request) {
    if (request.headers.has("authorization")) {
      return new Response("authorization header rejected", { status: 400 });
    }
    const path = new URL(request.url).pathname;
    if (request.method === "POST" && path === "/received") {
      return request.arrayBuffer().then(bytes => {
        uploaded = new Uint8Array(bytes);
        return new Response("received");
      });
    }
    if (request.method === "GET" && path === "/received") {
      return uploaded === undefined
        ? new Response(null, { status: 404 })
        : new Response(uploaded, { headers: {
          "content-type": "application/octet-stream", "cache-control": "no-store"
        } });
    }
    if (path === "/download") {
      return new Response(download, { headers: {
        "content-type": "application/octet-stream",
        "content-disposition": 'attachment; filename="fixture.bin"'
      } });
    }
    if (path === "/second") {
      return new Response("<!doctype html><title>Second document</title>", {
        headers: { "content-type": "text/html", "cache-control": "no-store" }
      });
    }
    return new Response(nativeViewerFixtureHtml, {
      headers: { "content-type": "text/html; charset=utf-8", "cache-control": "no-store" }
    });
  }
});
console.log(JSON.stringify({ service: "native-login-fixture", port: server.port }));
TS
nohup bun "$state/fixture.ts" > "$state/logs/fixture.log" 2>&1 < /dev/null &
echo "$!" > "$state/fixture.pid"

bash services/auth-server/start-local.sh "$state/dex" > "$state/logs/dex-start.log" 2>&1
cat "$state/dex/issuer.crt" "$state/worker.crt" > "$state/client-cas.pem"
chmod 0444 "$state/client-cas.pem"

cat > "$state/Caddyfile" <<CADDY
{
  admin off
  auto_https disable_redirects
}
https://127.0.0.1:18443 {
  bind 127.0.0.1
  tls /run/fixture/worker.crt /run/fixture/worker.key
  reverse_proxy 127.0.0.1:8787
}
CADDY
caddy_image='caddy@sha256:5f5c8640aae01df9654968d946d8f1a56c497f1dd5c5cda4cf95ab7c14d58648'
docker run --rm --detach --name cloud-chromium-native-login-gateway \
  --network host \
  --mount "type=bind,src=$state/Caddyfile,dst=/etc/caddy/Caddyfile,readonly" \
  --mount "type=bind,src=$state/worker.crt,dst=/run/fixture/worker.crt,readonly" \
  --mount "type=bind,src=$state/worker.key,dst=/run/fixture/worker.key,readonly" \
  "$caddy_image" run --config /etc/caddy/Caddyfile \
  > "$state/logs/gateway-start.log" 2>&1

auth_token="$(openssl rand -hex 32)"
export CLOUD_CHROME_AUTH_TOKEN="$auth_token"
export CLOUD_CHROME_RUNTIME=chromium
export CLOUD_CHROME_CONTROL_HOST=127.0.0.1
export CLOUD_CHROME_CONTROL_PORT=8787
export CLOUD_CHROME_NO_SANDBOX=false
export CLOUD_CHROME_HEADLESS=true
export CLOUD_CHROME_CHROME_BINARY=/opt/cloud-chromium/chrome
export CLOUD_CHROME_USER_DATA_ROOT="$state/profiles"
export CLOUD_CHROME_STATE_PATH="$state/control-state.json"
export CLOUD_CHROME_FIXTURE_URL=http://127.0.0.1:18888/
export CLOUD_CHROME_OIDC_ISSUER=https://127.0.0.1:19443/dex
export CLOUD_CHROME_OIDC_CLIENT_ID=cloud-chromium
export CLOUD_CHROME_OIDC_REDIRECT_URI=http://127.0.0.1:49152/callback
export CLOUD_CHROME_PRINCIPAL_ID="$(cat "$state/dex/owner-subject")"
export NODE_EXTRA_CA_CERTS="$state/dex/issuer.crt"
cat > "$state/server.env" <<ENV
CLOUD_CHROME_AUTH_TOKEN=$auth_token
CLOUD_CHROME_RUNTIME=chromium
CLOUD_CHROME_CONTROL_HOST=127.0.0.1
CLOUD_CHROME_CONTROL_PORT=8787
CLOUD_CHROME_NO_SANDBOX=false
CLOUD_CHROME_HEADLESS=true
CLOUD_CHROME_CHROME_BINARY=/opt/cloud-chromium/chrome
CLOUD_CHROME_USER_DATA_ROOT=$state/profiles
CLOUD_CHROME_STATE_PATH=$state/control-state.json
CLOUD_CHROME_FIXTURE_URL=http://127.0.0.1:18888/
CLOUD_CHROME_OIDC_ISSUER=https://127.0.0.1:19443/dex
CLOUD_CHROME_OIDC_CLIENT_ID=cloud-chromium
CLOUD_CHROME_OIDC_REDIRECT_URI=http://127.0.0.1:49152/callback
CLOUD_CHROME_PRINCIPAL_ID=$CLOUD_CHROME_PRINCIPAL_ID
NODE_EXTRA_CA_CERTS=$NODE_EXTRA_CA_CERTS
ENV
chmod 0600 "$state/server.env"
install -m 0700 infra/ci/restart-native-login-control-plane.sh "$state/restart-control-plane.sh"
nohup bun services/control-plane/src/serve-entry.ts \
  > "$state/logs/control-plane.log" 2>&1 < /dev/null &
echo "$!" > "$state/control-plane.pid"

ready=0
for _ in $(seq 1 120); do
  if curl --silent --fail http://127.0.0.1:8787/healthz >/dev/null && \
     curl --silent --show-error --cacert "$state/worker.crt" --fail https://127.0.0.1:18443/healthz >/dev/null && \
     curl --silent --show-error --cacert "$state/dex/issuer.crt" --fail \
       https://127.0.0.1:19443/dex/.well-known/openid-configuration >/dev/null && \
     curl --silent --fail http://127.0.0.1:18888/ | grep -q 'Native login fixture'; then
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
  CLOUD_CHROME_TEST_DEX_ISSUER: "https://127.0.0.1:19443/dex",
  CLOUD_CHROME_TEST_PRODUCT_ORIGIN: "https://127.0.0.1:18443",
  CLOUD_CHROME_TEST_SPACE_ID: state.spaceId,
  CLOUD_CHROME_TEST_PAGE_ID: state.pageId,
  CLOUD_CHROME_TEST_EPOCH: String(state.epoch),
  CLOUD_CHROME_TEST_RUNTIME_GENERATION: String(state.runtimeGeneration),
  CLOUD_CHROME_TEST_REMOTE_URL: "http://127.0.0.1:18888/",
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
