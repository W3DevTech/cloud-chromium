#!/usr/bin/env bash
# Move the Mac runner's route to the private Linux peer onto its second WG peer.
set -euo pipefail
umask 077
state="$RUNNER_TEMP/cloud-chromium-guest"
ssh_config=${CLOUD_CHROME_TEST_SSH_CONFIG:?private SSH config is required}
ssh_target=${CLOUD_CHROME_TEST_SSH_TARGET:?private Linux target is required}
forward_pid_file=${CLOUD_CHROME_TEST_SSH_FORWARD_PID_FILE:?forward PID file is required}
fixture_dir=${CLOUD_CHROME_TEST_FIXTURE_DIR:?private fixture directory is required}
peer=10.219.198.2
report="$RUNNER_TEMP/network-route-proof.tsv"

# Keep only fixed checkpoint names, the expected private peer addresses, and
# the kernel-selected utun name. Never persist WireGuard keys or SSH output.
if [[ ! -e "$report" ]]; then
  printf 'checkpoint\tpeer\troute_interface\tubuntu_ssh_source\ttls_health\n' > "$report"
fi
record() {
  local checkpoint=$1 interface=$2 source=$3 tls=$4
  [[ "$interface" =~ ^utun[0-9]+$ || "$interface" == unavailable ]] || interface=invalid
  [[ "$source" == 10.219.198.3 || "$source" == 10.219.198.4 || "$source" == unavailable ]] || source=invalid
  [[ "$tls" == pass || "$tls" == pending || "$tls" == fail ]] || tls=invalid
  printf '%s\t%s\t%s\t%s\t%s\n' "$checkpoint" "$peer" "$interface" "$source" "$tls" >> "$report"
}

[[ -f "$state/ccworker.conf" && -f "$state/ccworker-alt.conf" ]] || {
  echo 'Both disposable WireGuard route configurations are required' >&2
  exit 2
}
[[ -f "$forward_pid_file" ]] || { echo 'Current SSH forward is not recorded' >&2; exit 2; }
[[ ! -e "$state/network-path-switched" ]] || { echo 'Network path was already switched' >&2; exit 2; }

primary_interface=$(route -n get "$peer" 2>/dev/null | awk '$1 == "interface:" { print $2; exit }')
[[ "$primary_interface" =~ ^utun[0-9]+$ ]] || {
  record preflight unavailable unavailable pending
  echo 'Primary route to the Linux peer was not on a WireGuard interface' >&2
  exit 1
}
before_connection=$(ssh -F "$ssh_config" "$ssh_target" 'printf "%s\n" "$SSH_CONNECTION"' 2>/dev/null) || {
  record preflight "$primary_interface" unavailable pending
  echo 'Ubuntu peer was not reachable before switching routes' >&2
  exit 1
}
before_source=${before_connection%% *}
[[ "$before_source" == 10.219.198.3 ]] || {
  record preflight "$primary_interface" "$before_source" pending
  echo 'Ubuntu did not observe the primary WireGuard source address' >&2
  exit 1
}
record preflight "$primary_interface" "$before_source" pending
if curl --silent --show-error --fail --cacert "$fixture_dir/client-cas.pem" \
    https://127.0.0.1:18443/healthz >/dev/null; then
  record primary-tls "$primary_interface" "$before_source" pass
else
  record primary-tls "$primary_interface" "$before_source" fail
  echo 'TLS fixture was not healthy over the primary route' >&2
  exit 1
fi

old_pid=$(cat "$forward_pid_file")
[[ "$old_pid" =~ ^[1-9][0-9]*$ ]] || { echo 'Invalid SSH forward process record' >&2; exit 2; }
if kill -0 "$old_pid" 2>/dev/null; then
  kill -TERM "$old_pid" 2>/dev/null || true
  for _ in {1..100}; do
    state_text=$(ps -o stat= -p "$old_pid" 2>/dev/null || true)
    [[ -z "$state_text" || "$state_text" == Z* ]] && break
    sleep 0.1
  done
  state_text=$(ps -o stat= -p "$old_pid" 2>/dev/null || true)
  if [[ -n "$state_text" && "$state_text" != Z* ]]; then
    kill -KILL "$old_pid" 2>/dev/null || true
    echo 'Could not stop the old SSH forward before switching routes' >&2
    exit 1
  fi
fi
rm -f "$forward_pid_file"

# Removing the first interface removes its route. The alternate key and .4
# source address are a distinct relay peer, so the subsequent SSH probe proves
# traffic reached the Ubuntu peer on the new tunnel rather than the old socket.
sudo "$(command -v wg-quick)" down "$state/ccworker.conf" >"$state/wg-primary-down.log" 2>&1
sudo "$(command -v wg-quick)" up "$state/ccworker-alt.conf" >"$state/wg-alternate-up.log" 2>&1

private_key=$(sed -n 's/^PrivateKey = //p' "$state/ccworker-alt.conf")
[[ -n "$private_key" ]] || { echo 'Alternate tunnel key is missing' >&2; exit 1; }
alternate_public_key=$(printf '%s\n' "$private_key" | wg pubkey)
unset private_key
alternate_interface=$(sudo wg show all public-key | awk -v key="$alternate_public_key" '$2 == key { print $1; exit }')
route_interface=$(route -n get "$peer" 2>/dev/null | awk '$1 == "interface:" { print $2; exit }')
[[ -n "$alternate_interface" && "$route_interface" == "$alternate_interface" ]] || {
  record route-after-switch "${route_interface:-unavailable}" unavailable pending
  echo 'Route to the Linux peer did not move onto the alternate WireGuard interface' >&2
  exit 1
}
record route-after-switch "$route_interface" unavailable pending

reachable=0
for _ in {1..60}; do
  if ssh -F "$ssh_config" "$ssh_target" \
      'test "$(uname -s)" = Linux && test "$(uname -m)" = x86_64' >/dev/null 2>&1; then
    reachable=1
    break
  fi
  sleep 1
done
[[ "$reachable" == 1 ]] || { echo 'Ubuntu peer was not reachable through the alternate WireGuard route' >&2; exit 1; }
peer_connection=$(ssh -F "$ssh_config" "$ssh_target" 'printf "%s\n" "$SSH_CONNECTION"' 2>/dev/null)
peer_source=${peer_connection%% *}
[[ "$peer_source" == 10.219.198.4 ]] || {
  record remote-source-after "$route_interface" "$peer_source" pending
  echo 'Ubuntu did not observe the alternate WireGuard source address' >&2
  exit 1
}
record remote-source-after "$route_interface" "$peer_source" pending

nohup ssh -F "$ssh_config" -N -o ExitOnForwardFailure=yes \
  -L 127.0.0.1:19443:127.0.0.1:19443 \
  -L 127.0.0.1:18443:127.0.0.1:18443 \
  -L 127.0.0.1:18888:127.0.0.1:18888 \
  "$ssh_target" >"$state/ssh-forward-alternate.log" 2>&1 < /dev/null &
new_pid=$!
printf '%s\n' "$new_pid" > "$forward_pid_file.next"
mv "$forward_pid_file.next" "$forward_pid_file"

forward_ready=0
for _ in {1..60}; do
  if ! kill -0 "$new_pid" 2>/dev/null; then break; fi
  if nc -z 127.0.0.1 19443 && nc -z 127.0.0.1 18443 && nc -z 127.0.0.1 18888 && \
     curl --silent --show-error --fail --cacert "$fixture_dir/client-cas.pem" \
       https://127.0.0.1:18443/healthz >/dev/null; then
    forward_ready=1
    break
  fi
  sleep 1
done
if [[ "$forward_ready" != 1 ]]; then
  record alternate-tls "$route_interface" "$peer_source" fail
  echo 'TLS fixture did not recover over the alternate route' >&2
  exit 1
fi
record alternate-tls "$route_interface" "$peer_source" pass
printf 'alternate-wireguard-route\n' > "$state/network-path-switched"
echo 'PASS Mac peer route changed to the alternate private WireGuard interface and TLS fixture recovered'
