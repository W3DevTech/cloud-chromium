#!/usr/bin/env bash
set -euo pipefail
umask 077

if [[ $# != 1 || "$1" != /* ]]; then
  echo "Usage: bash services/auth-server/start-local.sh /absolute/new-state-directory" >&2
  exit 2
fi

state="$1"
port="${CLOUD_CHROME_AUTH_PORT:-19443}"
if [[ ! "$port" =~ ^[1-9][0-9]{0,4}$ ]] || ((port > 65535)); then
  echo "Invalid CLOUD_CHROME_AUTH_PORT" >&2
  exit 2
fi

mkdir -m 700 -- "$state"
issuer="https://127.0.0.1:$port/dex"
export CLOUD_CHROME_DEX_ISSUER="$issuer"

if ! openssl req -x509 -newkey rsa:2048 -nodes -days 30 \
  -keyout "$state/issuer.key" -out "$state/issuer.crt" -subj "/CN=127.0.0.1" \
  -addext "subjectAltName=IP:127.0.0.1" 2>"$state/tls-generation.log"; then
  cat "$state/tls-generation.log" >&2
  exit 1
fi

bun -e '
const [directory] = process.argv.slice(1);
const users = await Promise.all(["alice", "bob"].map(async (username) => {
  const password = crypto.randomUUID();
  return {
    username,
    email: username + "@cloud-chromium.invalid",
    password,
    hash: await Bun.password.hash(password, { algorithm: "bcrypt", cost: 12 }),
    userID: crypto.randomUUID()
  };
}));
await Bun.write(directory + "/credentials.json", JSON.stringify(users.map(({ email, password }) => ({ email, password }))));
await Bun.write(directory + "/dex.json", JSON.stringify({
  issuer: process.env.CLOUD_CHROME_DEX_ISSUER,
  storage: { type: "memory" },
  web: { https: "0.0.0.0:5556", tlsCert: "/fixture/issuer.crt", tlsKey: "/fixture/issuer.key" },
  oauth2: { responseTypes: ["code"], skipApprovalScreen: true, pkce: { enforce: true, codeChallengeMethodsSupported: ["S256"] } },
  staticClients: [{ id: "cloud-chromium", name: "Cloud Chromium", public: true, redirectURIs: ["http://127.0.0.1:49152/callback"] }],
  enablePasswordDB: true,
  staticPasswords: users.map(({ password: _unused, ...user }) => user)
}));
' "$state"

# The host directory is private. Only these three files are mounted for Dex's
# unprivileged user, and the plaintext fixture credentials stay on the host.
chmod 0444 "$state/issuer.key" "$state/issuer.crt" "$state/dex.json"
container="$(docker run --rm -d --publish "127.0.0.1:$port:5556" \
  --mount "type=bind,src=$state/issuer.key,dst=/fixture/issuer.key,readonly" \
  --mount "type=bind,src=$state/issuer.crt,dst=/fixture/issuer.crt,readonly" \
  --mount "type=bind,src=$state/dex.json,dst=/fixture/dex.json,readonly" \
  ghcr.io/dexidp/dex@sha256:65b72ca0f4b0bf6d4ada84ec21da8851782563404ac7b8f926923d27ceced9ab \
  dex serve /fixture/dex.json)"
printf '%s\n' "$container" > "$state/container-id"
if ! NODE_EXTRA_CA_CERTS="$state/issuer.crt" bun "$(dirname "$0")/fixture-owner.ts" \
  "$issuer" "$state/credentials.json" > "$state/owner-subject"; then
  docker stop "$container" >/dev/null
  exit 1
fi
printf 'Issuer: %s\nCertificate: %s/issuer.crt\nFixture credentials: %s/credentials.json\nOwner subject: %s/owner-subject\nContainer: %s\n' \
  "$issuer" "$state" "$state" "$state" "$container"
