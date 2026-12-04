#!/usr/bin/env bash
set -euo pipefail
umask 077

if [[ $# != 1 || "$1" != /* ]]; then
  echo "Usage: bash services/auth-server/start-local.sh /absolute/new-state-directory" >&2
  exit 2
fi

state="$1"
mode="${CLOUD_CHROME_AUTH_MODE:-fixture}"
if [[ "$mode" != fixture && "$mode" != operator ]]; then
  echo "CLOUD_CHROME_AUTH_MODE must be fixture or operator" >&2
  exit 2
fi
port="${CLOUD_CHROME_AUTH_PORT:-19443}"
if [[ ! "$port" =~ ^[1-9][0-9]{0,4}$ ]] || ((port > 65535)); then
  echo "Invalid CLOUD_CHROME_AUTH_PORT" >&2
  exit 2
fi

if [[ "$mode" == operator ]]; then
  if [[ -e "$state" || -L "$state" ]]; then
    echo "Operator mode provisions a new state directory; choose a fresh path" >&2
    exit 2
  fi
  mkdir -m 700 -- "$state"
  if [[ -z "${CLOUD_CHROME_AUTH_CREDENTIALS_FILE:-}" ]]; then
    echo "Operator mode requires CLOUD_CHROME_AUTH_CREDENTIALS_FILE" >&2
    exit 2
  fi
else
  mkdir -m 700 -- "$state"
fi
issuer="https://127.0.0.1:$port/dex"
export CLOUD_CHROME_DEX_ISSUER="$issuer"
credentials="${CLOUD_CHROME_AUTH_CREDENTIALS_FILE:-$state/credentials.json}"

certificate_days=30
if [[ "$mode" == operator ]]; then certificate_days=825; fi
if ! openssl req -x509 -newkey rsa:2048 -nodes -days "$certificate_days" \
  -keyout "$state/issuer.key" -out "$state/issuer.crt" -subj "/CN=127.0.0.1" \
  -addext "subjectAltName=IP:127.0.0.1" 2>"$state/tls-generation.log"; then
  cat "$state/tls-generation.log" >&2
  exit 1
fi

bun -e '
import { createHash, randomUUID } from "node:crypto";
import { lstat, readFile, writeFile } from "node:fs/promises";
const [directory] = process.argv.slice(1);
const credentialsPath = process.env.CLOUD_CHROME_AUTH_CREDENTIALS_FILE;
const customAccounts = Boolean(credentialsPath);
const operatorMode = process.env.CLOUD_CHROME_AUTH_MODE === "operator";
let accounts;
if (credentialsPath) {
  const file = await lstat(credentialsPath);
  if (!file.isFile() || (file.mode & 0o077) !== 0) {
    throw new Error("CLOUD_CHROME_AUTH_CREDENTIALS_FILE must be a regular private file (mode 0600)");
  }
  accounts = JSON.parse(await readFile(credentialsPath, "utf8"));
  if (!Array.isArray(accounts) || accounts.length < 1 || accounts.length > 32) {
    throw new Error("Local account file must contain one to 32 account records");
  }
  const addresses = new Set();
  const usernames = new Set();
  for (const account of accounts) {
    if (!account || typeof account.email !== "string" ||
        !/^[^\s@]+@[^\s@]+\.[^\s@]+$/.test(account.email) ||
        typeof account.password !== "string" || account.password.length < 12 ||
        new TextEncoder().encode(account.password).length > 72 || /[\r\n\0]/.test(account.password)) {
      throw new Error("Local account records require an email and a 12+ character password of at most 72 UTF-8 bytes");
    }
    const address = account.email.trim().toLowerCase();
    if (addresses.has(address)) throw new Error("Local account emails must be unique");
    addresses.add(address);
    const username = account.email.slice(0, account.email.indexOf("@")).toLowerCase();
    if (usernames.has(username)) throw new Error("Local account usernames must be unique");
    usernames.add(username);
  }
} else {
  accounts = await Promise.all(["alice", "bob"].map(async username => ({
    email: username + "@cloud-chromium.invalid",
    password: crypto.randomUUID()
  })));
}
const users = await Promise.all(accounts.map(async account => ({
  username: account.email.slice(0, account.email.indexOf("@")),
  email: account.email.trim(),
  password: account.password,
  hash: await Bun.password.hash(account.password, { algorithm: "bcrypt", cost: 12 }),
  userID: customAccounts
    ? createHash("sha256").update(process.env.CLOUD_CHROME_DEX_ISSUER + "\n" + account.email.trim().toLowerCase()).digest("hex")
    : randomUUID()
})));
if (!customAccounts) {
  await writeFile(directory + "/credentials.json",
    JSON.stringify(users.map(({ email, password }) => ({ email, password }))), { mode: 0o600 });
}
await Bun.write(directory + "/dex.json", JSON.stringify({
  issuer: process.env.CLOUD_CHROME_DEX_ISSUER,
  storage: operatorMode
    ? { type: "sqlite3", config: { file: "/data/dex.db" } }
    : { type: "memory" },
  web: { https: "0.0.0.0:5556", tlsCert: "/fixture/issuer.crt", tlsKey: "/fixture/issuer.key" },
  oauth2: { responseTypes: ["code"], skipApprovalScreen: true, pkce: { enforce: true, codeChallengeMethodsSupported: ["S256"] } },
  staticClients: [{ id: "cloud-chromium", name: "Cloud Chromium", public: true, redirectURIs: ["http://127.0.0.1:49152/callback"] }],
  enablePasswordDB: true,
  staticPasswords: users.map(({ password: _unused, ...user }) => user)
}));
' "$state"

# Fixture mode mounts read-only inputs and keeps Dex state in memory. Operator
# mode provisions one stable container plus a private Docker volume for SQLite.
if [[ "$mode" == operator ]]; then
  chmod 0444 "$state/issuer.key" "$state/issuer.crt" "$state/dex.json"
  operator_suffix="$(bun -e 'console.log(crypto.randomUUID().replaceAll("-", "").slice(0, 12))')"
  container_name="cloud-chromium-dex-$operator_suffix"
  volume_name="cloud-chromium-dex-data-$operator_suffix"
  dex_image='ghcr.io/dexidp/dex@sha256:65b72ca0f4b0bf6d4ada84ec21da8851782563404ac7b8f926923d27ceced9ab'
  docker volume create "$volume_name" >/dev/null
  docker run --rm --user 0:0 --mount "type=volume,source=$volume_name,target=/data" \
    --entrypoint /bin/sh "$dex_image" -c 'chown dex:dex /data'
  container="$(docker run -d --name "$container_name" --publish "127.0.0.1:$port:5556" \
    --mount "type=bind,src=$state/issuer.key,dst=/fixture/issuer.key,readonly" \
    --mount "type=bind,src=$state/issuer.crt,dst=/fixture/issuer.crt,readonly" \
    --mount "type=bind,src=$state/dex.json,dst=/fixture/dex.json,readonly" \
    --mount "type=volume,source=$volume_name,target=/data" \
    "$dex_image" dex serve /fixture/dex.json)"
  printf '%s\n' "$container" > "$state/container-id"
  printf '%s\n' "$volume_name" > "$state/volume-name"
else
  chmod 0444 "$state/issuer.key" "$state/issuer.crt" "$state/dex.json"
  container="$(docker run --rm -d --publish "127.0.0.1:$port:5556" \
    --mount "type=bind,src=$state/issuer.key,dst=/fixture/issuer.key,readonly" \
    --mount "type=bind,src=$state/issuer.crt,dst=/fixture/issuer.crt,readonly" \
    --mount "type=bind,src=$state/dex.json,dst=/fixture/dex.json,readonly" \
    ghcr.io/dexidp/dex@sha256:65b72ca0f4b0bf6d4ada84ec21da8851782563404ac7b8f926923d27ceced9ab \
    dex serve /fixture/dex.json)"
  printf '%s\n' "$container" > "$state/container-id"
fi
if ! NODE_EXTRA_CA_CERTS="$state/issuer.crt" bun "$(dirname "$0")/fixture-owner.ts" \
  "$issuer" "$credentials" > "$state/owner-subject"; then
  docker stop "$container" >/dev/null
  exit 1
fi
printf 'Issuer: %s\nCertificate: %s/issuer.crt\nLogin credentials: %s\nOwner subject: %s/owner-subject\nContainer: %s\nMode: %s\n' \
  "$issuer" "$state" "$credentials" "$state" "$container" "$mode"
if [[ "$mode" == operator ]]; then
  printf 'Persistent data volume: %s\nStop with: docker stop %s\nRestart with: docker start %s\n' \
    "$volume_name" "$container" "$container"
fi
