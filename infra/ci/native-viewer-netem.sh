#!/usr/bin/env bash
set -euo pipefail

action=${1:?apply, stats or clear required}
device=${2:?network device required}
case "$device" in
  lo)
    if [[ "$(readlink /proc/self/ns/net)" == "$(readlink /proc/1/ns/net)" ]]; then
      echo "Loopback shaping requires a separate test network namespace" >&2
      exit 2
    fi
    ;;
  ccworker)
    ip -j -details link show dev "$device" | jq -e '.[0].linkinfo.info_kind == "wireguard"' >/dev/null
    ;;
  *) echo "Expected the test loopback or WireGuard interface" >&2; exit 2 ;;
esac

case "$action" in
  apply)
    qdiscs=$(tc qdisc show dev "$device")
    grep -Eq '^qdisc noqueue .* root([[:space:]]|$)' <<<"$qdiscs" || {
      echo "Refusing to replace a non-default root qdisc" >&2
      exit 1
    }
    tc qdisc add dev "$device" root handle 1: netem rate 1024kbit delay 50ms loss 0.5%
    echo "viewer network profile applied"
    ;;
  stats)
    tc -s -j qdisc show dev "$device" | jq -ce '
      .[] | select(.kind == "netem" and .handle == "1:" and .root == true and
                   .bytes > 0 and .packets > 0) | {bytes, packets, drops}'
    ;;
  clear)
    qdiscs=$(tc qdisc show dev "$device")
    if grep -Eq '^qdisc netem 1: root([[:space:]]|$)' <<<"$qdiscs"; then
      tc qdisc del dev "$device" root
      echo "viewer network profile cleared"
    elif grep -Eq '^qdisc noqueue .* root([[:space:]]|$)' <<<"$qdiscs"; then
      echo "viewer network profile already clear"
    else
      echo "Unexpected qdisc state; refusing to remove it" >&2
      exit 1
    fi
    ;;
  *)
    echo "Invalid network profile action" >&2
    exit 2
    ;;
esac
