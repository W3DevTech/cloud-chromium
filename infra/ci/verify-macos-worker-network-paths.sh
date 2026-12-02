#!/usr/bin/env bash
# Pre-package connectivity probe: pinned SSH, TLS issuer discovery and PKCE on both WG routes.
set -euo pipefail
umask 077
state="$RUNNER_TEMP/cloud-chromium-guest"
ssh_config="$state/ssh-config"
ssh_target=linux-worker
scratch=$(mktemp -d "$RUNNER_TEMP/mac-network-paths.XXXXXX")
forward_pid=''
shaping_active=false
worker_profile() {
  ssh -F "$ssh_config" "$ssh_target" sudo -n bash -s -- "$1" ccworker < infra/ci/native-viewer-netem.sh
}
cleanup() {
  if [[ "$shaping_active" == true ]]; then worker_profile clear || true; fi
  if [[ -n "$forward_pid" ]]; then
    kill "$forward_pid" 2>/dev/null || true
    wait "$forward_pid" 2>/dev/null || true
  fi
  rm -rf "$scratch"
}
trap cleanup EXIT INT TERM

[[ -f "$state/ccworker.conf" && -f "$state/ccworker-alt.conf" ]] || {
  echo 'Both disposable Mac WireGuard route configurations are required' >&2
  exit 2
}

ssh -F "$ssh_config" "$ssh_target" \
  'test "$(uname -s)" = Linux && test "$(uname -m)" = x86_64'
scp -F "$ssh_config" \
  "$ssh_target:network-probe-dex/issuer.crt" \
  "$ssh_target:network-probe-dex/credentials.json" \
  "$scratch/"
ssh -F "$ssh_config" "$ssh_target" \
  'cat "$HOME/network-probe-dex/owner-subject"' > "$scratch/linux-subject"
issuer=https://127.0.0.1:19443/dex

route_interface_for() {
  local config=$1 private public actual route
  private=$(sed -n 's/^PrivateKey = //p' "$config")
  [[ -n "$private" ]] || { echo 'WireGuard private key is absent' >&2; return 1; }
  public=$(printf '%s\n' "$private" | wg pubkey)
  unset private
  actual=$(sudo wg show all public-key | awk -v key="$public" '$2 == key { print $1; exit }')
  route=$(route -n get 10.219.198.2 2>/dev/null | awk '$1 == "interface:" { print $2; exit }')
  [[ -n "$actual" && "$route" == "$actual" ]] || {
    echo 'Route to the Ubuntu peer is not on the expected WireGuard interface' >&2
    return 1
  }
}

assert_source() {
  local expected=$1 connection source
  connection=$(ssh -F "$ssh_config" "$ssh_target" 'printf "%s\n" "$SSH_CONNECTION"')
  source=${connection%% *}
  [[ "$source" == "$expected" ]] || {
    echo 'Ubuntu observed an unexpected client source address on the WireGuard path' >&2
    return 1
  }
}

start_forward() {
  local log=$1
  ssh -F "$ssh_config" -N -o ExitOnForwardFailure=yes \
    -L 127.0.0.1:19443:127.0.0.1:19443 "$ssh_target" >"$log" 2>&1 < /dev/null &
  forward_pid=$!
  for _ in {1..30}; do
    if ! kill -0 "$forward_pid" 2>/dev/null; then
      echo 'Pinned local issuer forward exited early' >&2
      return 1
    fi
    if nc -z 127.0.0.1 19443; then return 0; fi
    sleep 1
  done
  echo 'Pinned local issuer forward did not become ready' >&2
  return 1
}

stop_forward() {
  [[ -n "$forward_pid" ]] || return 0
  kill "$forward_pid" 2>/dev/null || true
  wait "$forward_pid" 2>/dev/null || true
  forward_pid=''
}

verify_pkce() {
  local label=$1 output="$scratch/mac-subject-$1"
  curl --retry 5 --retry-connrefused --fail --silent --show-error \
    --cacert "$scratch/issuer.crt" \
    "$issuer/.well-known/openid-configuration" |
    jq -e --arg issuer "$issuer" '.issuer == $issuer' >/dev/null
  NODE_EXTRA_CA_CERTS="$scratch/issuer.crt" bun services/auth-server/fixture-owner.ts \
    "$issuer" "$scratch/credentials.json" > "$output"
  [[ -s "$output" ]] && cmp -s "$output" "$scratch/linux-subject" || {
    echo "PKCE subject did not match the Ubuntu fixture account on the $label path" >&2
    return 1
  }
}

route_interface_for "$state/ccworker.conf"
assert_source 10.219.198.3
start_forward "$state/ssh-forward-primary.log"
verify_pkce primary
stop_forward
printf 'PASS primary WireGuard route: pinned SSH, TLS issuer and PKCE matched the Ubuntu subject\n'

sudo "$(command -v wg-quick)" down "$state/ccworker.conf" >"$state/wg-primary-down.log" 2>&1
sudo "$(command -v wg-quick)" up "$state/ccworker-alt.conf" >"$state/wg-alternate-up.log" 2>&1
route_interface_for "$state/ccworker-alt.conf"
assert_source 10.219.198.4
start_forward "$state/ssh-forward-alternate.log"
worker_profile apply
shaping_active=true
verify_pkce alternate
worker_profile stats
worker_profile clear
shaping_active=false
printf 'PASS alternate WireGuard route: utun selection, Ubuntu source and PKCE matched the same account\n'
