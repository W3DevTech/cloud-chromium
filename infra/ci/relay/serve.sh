#!/usr/bin/env bash
# Run on the approved relay host. Both Actions peers initiate outbound connections.
set -euo pipefail
umask 077
repo=${GH_REPO:?repository owner/name required}
address=${RELAY_IPV4:?reachable IPv4 address required}
lifetime=${RELAY_SECONDS:-10800}
[[ "$lifetime" =~ ^[1-9][0-9]{0,4}$ ]] && (( lifetime <= 43200 )) || exit 2
environment=cloud-chromium-private-worker
api="repos/$repo/environments/$environment"
# The two disposable keys must only be available to the repository's main branch.
gh api "$api" | jq -e '.deployment_branch_policy.custom_branch_policies' >/dev/null
gh api "$api/deployment-branch-policies" | jq -e '[.branch_policies[]|[.type,.name]] == [["branch","main"]]' >/dev/null
existing=$(gh secret list --repo "$repo" --env "$environment" --json name)
jq -e 'all(.[]; .name != "MAC_TUNNEL" and .name != "LINUX_TUNNEL")' <<<"$existing" >/dev/null
image=cloud-chromium-acceptance-relay:local
docker build -q -t "$image" "$(dirname "$0")" >/dev/null
scratch=$(mktemp -d)
container=
created=()
cleanup() {
  set +e
  [[ -z "$container" ]] || docker rm -f "$container" >/dev/null 2>&1
  for secret in "${created[@]}"; do
    gh secret delete --repo "$repo" --env "$environment" "$secret" || echo "Remove expired $secret manually" >&2
  done
  rm -rf -- "$scratch"
}
trap cleanup EXIT
trap 'exit 130' INT TERM
for role in hub linux mac mac_alt; do
  docker run --rm --network none --entrypoint wg "$image" genkey > "$scratch/$role.key"
  docker run --rm -i --network none --entrypoint wg "$image" pubkey < "$scratch/$role.key" > "$scratch/$role.pub"
done
for role in host client; do ssh-keygen -q -t ed25519 -N '' -C temporary-acceptance -f "$scratch/$role.ssh"; done
python3 - "$scratch" <<'PY'
from pathlib import Path
import sys
p=Path(sys.argv[1])
def read(name): return (p/name).read_text().strip()
(p/'wg.conf').write_text(f"[Interface]\nPrivateKey = {read('hub.key')}\nListenPort = 51820\n" +
    ''.join(f"[Peer]\nPublicKey = {read(role+'.pub')}\nAllowedIPs = 10.219.198.{i}/32\n"
            for role,i in [('linux',2),('mac',3),('mac_alt',4)]))
PY
# An exclusive container name serializes leases on this operator host.
container=$(docker run -d --rm --name cloud-chromium-actions-relay --cap-drop ALL --cap-add NET_ADMIN --cap-add NET_RAW \
  --sysctl net.ipv4.ip_forward=1 --publish "$address::51820/udp" \
  --mount "type=bind,src=$scratch/wg.conf,dst=/cfg/wg.conf,readonly" "$image" "$lifetime")
port=$(docker port "$container" 51820/udp | head -1 | awk -F: '{print $NF}')
for _ in {1..20}; do
  if docker exec "$container" wg show ccwg >/dev/null 2>&1; then break; fi
  sleep 0.25
done
docker exec "$container" wg show ccwg >/dev/null
for role in linux mac; do
  secret=$(tr '[:lower:]' '[:upper:]' <<<"${role}_tunnel")
  # Record cleanup before the remote write, which can finish as a signal arrives.
  created+=("$secret")
  python3 - "$scratch" "$role" "$address" "$port" <<'PY' | gh secret set --repo "$repo" --env "$environment" "$secret"
from pathlib import Path
import ipaddress,json,sys
p,role,host,port=Path(sys.argv[1]),*sys.argv[2:]
def read(name): return (p/name).read_text()
mac=role=='mac'
config=dict(private=read(role+'.key').strip(),hub=read('hub.pub').strip(),relay=str(ipaddress.IPv4Address(host)),port=int(port),
            address='10.219.198.'+('3' if mac else '2'),peer='10.219.198.'+('2' if mac else '3'))
if mac: config.update(private_alt=read('mac_alt.key').strip(),address_alt='10.219.198.4',
                      ssh_client_private=read('client.ssh'),ssh_host_public=read('host.ssh.pub'))
else: config.update(ssh_host_private=read('host.ssh'),ssh_client_public=read('client.ssh.pub'))
print(json.dumps(config))
PY
done
echo 'The acceptance relay is ready. Stop this process after the run to revoke its peer secrets.'
while docker inspect --format '{{.State.Running}}' "$container" 2>/dev/null | grep -qx true; do sleep 2; done
