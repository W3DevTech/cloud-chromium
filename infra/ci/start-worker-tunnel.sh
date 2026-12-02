#!/usr/bin/env bash
# Connect two ephemeral Actions runners to a single acceptance network.
set -euo pipefail
umask 077
role=${1:?linux or mac required}
case "$role" in
  linux)
    if ! command -v wg-quick >/dev/null || ! test -x /usr/sbin/sshd; then
      sudo apt-get -qq update
      sudo apt-get -y install --no-install-recommends wireguard-tools openssh-server
    fi
    ;;
  mac)
    if ! command -v wg-quick >/dev/null || ! command -v wireguard-go >/dev/null; then
      HOMEBREW_NO_AUTO_UPDATE=1 brew install wireguard-tools wireguard-go
    fi
    ;;
  *) exit 2 ;;
esac
state="$RUNNER_TEMP/cloud-chromium-guest"
mkdir -m 700 "$state"
python3 - "$role" "$state" <<'PY'
import ipaddress, json, os, re, sys
from pathlib import Path
role,state=sys.argv[1],Path(sys.argv[2])
config=json.loads(os.environ["CLOUD_CHROME_TUNNEL_CONFIG"])
addr=str(ipaddress.IPv4Address(config["address"]))
peer=str(ipaddress.IPv4Address(config["peer"]))
host=str(ipaddress.IPv4Address(config["relay"]))
port=config["port"]
if not isinstance(port,int) or not 1<=port<=65535: raise ValueError("Invalid relay port")
def key(name):
    value=config[name]
    if not re.fullmatch(r"[A-Za-z0-9+/]{43}=",value): raise ValueError("Invalid WireGuard key")
    return value
allowed_ips=[f"{peer}/32"]
if role=="linux":
    allowed_ips.append("10.219.198.4/32")
(state/"ccworker.conf").write_text(
    f"[Interface]\nPrivateKey = {key('private')}\nAddress = {addr}/32\n"
    f"[Peer]\nPublicKey = {key('hub')}\nAllowedIPs = {', '.join(allowed_ips)}\n"
    f"Endpoint = {host}:{port}\nPersistentKeepalive = 15\n"
)
if role=="linux":
    (state/"host-key").write_text(config["ssh_host_private"])
    (state/"authorized_keys").write_text(config["ssh_client_public"])
    (state/"sshd_config").write_text(
        f"Port 2222\nListenAddress {addr}\nHostKey {state}/host-key\n"
        f"AuthorizedKeysFile {state}/authorized_keys\nPidFile {state}/sshd.pid\n"
        "AllowUsers runner\nUsePAM yes\nAuthenticationMethods publickey\nPasswordAuthentication no\nKbdInteractiveAuthentication no\n"
        "PermitRootLogin no\nX11Forwarding no\nAllowAgentForwarding no\nAllowTcpForwarding local\n"
        "PermitOpen 127.0.0.1:19443 127.0.0.1:18443 127.0.0.1:18888\n"
        "Subsystem sftp internal-sftp\n"
    )
else:
    (state/"client-key").write_text(config["ssh_client_private"])
    (state/"known_hosts").write_text(f"[{peer}]:2222 "+config["ssh_host_public"])
    (state/"ssh-config").write_text(
        f"Host linux-worker\n  HostName {peer}\n  Port 2222\n  User runner\n"
        f"  IdentityFile {state}/client-key\n  IdentitiesOnly yes\n  BatchMode yes\n"
        f"  StrictHostKeyChecking yes\n  UserKnownHostsFile {state}/known_hosts\n  ConnectTimeout 5\n"
    )
    if "private_alt" in config:
        if key("private_alt") == key("private"):
            raise ValueError("Secondary tunnel must use a distinct key")
        alt_addr=str(ipaddress.IPv4Address(config["address_alt"]))
        if alt_addr in {addr,peer} or alt_addr != "10.219.198.4":
            raise ValueError("Invalid secondary tunnel address")
        (state/"ccworker-alt.conf").write_text(
            f"[Interface]\nPrivateKey = {key('private_alt')}\nAddress = {alt_addr}/32\n"
            f"[Peer]\nPublicKey = {key('hub')}\nAllowedIPs = {peer}/32\n"
            f"Endpoint = {host}:{port}\nPersistentKeepalive = 15\n"
        )
PY
unset CLOUD_CHROME_TUNNEL_CONFIG
# wg-quick can print peer addresses. Keep its diagnostics on the ephemeral runner.
sudo "$(command -v wg-quick)" up "$state/ccworker.conf" >"$state/wg-start.log" 2>&1 || {
  echo "Could not start the acceptance WireGuard interface" >&2
  exit 1
}
if [[ "$role" == linux ]]; then
  sudo install -d -m 755 /run/sshd
  sudo /usr/sbin/sshd -t -f "$state/sshd_config"
  sudo /usr/sbin/sshd -E "$state/sshd.log" -f "$state/sshd_config"
else
  for _ in {1..120}; do
    if ssh -F "$state/ssh-config" linux-worker 'test "$(uname -s)" = Linux && test "$(uname -m)" = x86_64' 2>"$state/ssh-last-error"; then
      echo "PASS pinned SSH connection to the native Linux runner over WireGuard"
      exit 0
    fi
    if grep -Fq 'Permission denied (publickey' "$state/ssh-last-error"; then
      echo "Pinned SSH host reached, but Ubuntu rejected the runner public key" >&2
      exit 1
    fi
    if grep -Eq 'Host key verification failed|REMOTE HOST IDENTIFICATION HAS CHANGED' "$state/ssh-last-error"; then
      echo "Pinned SSH host key verification failed" >&2
      exit 1
    fi
    sleep 3
  done
  echo "Private Linux runner did not become reachable" >&2
  exit 1
fi
