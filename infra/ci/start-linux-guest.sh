#!/usr/bin/env bash
# Start a single isolated Linux worker VM on the ephemeral macOS Actions runner.
set -euo pipefail
state="$RUNNER_TEMP/cloud-chromium-guest"
mkdir -m 700 "$state"
cd "$state"
umask 077
image=debian-13-genericcloud-amd64-20261130-2678.qcow2
curl -fsSL --retry 3 "https://cloud.debian.org/images/cloud/trixie/20261130-2678/$image" -o base.qcow2
echo 'f5bb8e84eb2b99de53f38b2cfaad68364bdcebace3007235c367678f03b628d18b09fc20ee214c25c85a6f3e6eb4cdb68fce9978337e8939ca1f35d76ecf8407  base.qcow2' | shasum -a 512 -c -
ssh-keygen -q -t ed25519 -N '' -f client-key
mkdir seed
cat > seed/user-data <<CONFIG
#cloud-config
users:
  - name: cloudtest
    shell: /bin/bash
    sudo: ALL=(ALL) NOPASSWD:ALL
    lock_passwd: true
    ssh_authorized_keys:
      - $(cat client-key.pub)
ssh_pwauth: false
disable_root: true
CONFIG
printf 'instance-id: cloud-chromium-%s\nlocal-hostname: linux-worker\n' "$GITHUB_RUN_ID" > seed/meta-data
hdiutil makehybrid -o seed.iso -iso -joliet -default-volume-name cidata seed >/dev/null
qemu-img create -f qcow2 -F qcow2 -b "$state/base.qcow2" worker.qcow2 28G
qemu-system-x86_64 -machine q35 -cpu max -accel tcg,thread=multi -smp 2 -m 2560 \
  -drive file=worker.qcow2,if=virtio,format=qcow2 -cdrom seed.iso \
  -netdev user,id=worker,hostfwd=tcp:127.0.0.1:22122-:22 -device virtio-net-pci,netdev=worker \
  -display none -monitor none -serial "file:$state/boot.log" -pidfile "$state/qemu.pid" -daemonize
cat > ssh-config <<CONFIG
Host linux-worker
  HostName 127.0.0.1
  Port 22122
  User cloudtest
  IdentityFile $state/client-key
  IdentitiesOnly yes
  BatchMode yes
  StrictHostKeyChecking accept-new
  UserKnownHostsFile $state/known_hosts
  ConnectTimeout 5
CONFIG
for ((i=0; i<120; i++)); do
  if ssh -F ssh-config linux-worker 'test "$(uname -s)" = Linux && test "$(uname -m)" = x86_64' 2>/dev/null; then
    ssh -F ssh-config linux-worker 'uname -sm; cat /etc/debian_version'
    exit 0
  fi
  kill -0 "$(cat qemu.pid)" || break
  sleep 5
done
tail -40 boot.log
exit 1
