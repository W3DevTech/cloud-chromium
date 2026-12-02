#!/usr/bin/env bash
set -euo pipefail
umask 077

usage() {
  echo "Usage: $0 baseline|per-transport-netem /path/to/chrome /path/to/output-dir" >&2
  exit 2
}

namespace_child=0
if [[ "${1:-}" == --namespace-child ]]; then
  shift
  namespace_child=1
fi
[[ $# == 3 ]] || usage
profile=$1
chrome=$2
output=$3
case "$profile" in
  baseline|per-transport-netem) ;;
  *) usage ;;
esac
[[ -x "$chrome" ]] || { echo "Chrome is not executable" >&2; exit 2; }
repo_root=$(cd "$(dirname "$0")/../.." && pwd)
mkdir -m 700 -p "$output"
[[ -O "$output" ]] || { echo "Output directory must be owned by the current user" >&2; exit 1; }
output_mode=$(stat -c '%a' "$output")
(( (8#$output_mode & 077) == 0 )) || {
  echo "Output directory must not be accessible to group or other users" >&2
  exit 1
}
for artifact in measurement.json network-failure-diagnostic.json fixture.stdout.log fixture.stderr.log; do
  [[ ! -e "$output/$artifact" ]] || {
    echo "Refusing to overwrite an existing measurement artifact: $output/$artifact" >&2
    exit 1
  }
done

if (( namespace_child == 0 )); then
  exec unshare --net -- "$0" --namespace-child "$profile" "$chrome" "$output"
fi

namespace_inode=$(readlink /proc/self/ns/net)
init_namespace_inode=$(readlink /proc/1/ns/net)
[[ "$namespace_inode" != "$init_namespace_inode" ]] || {
  echo "Expected a network namespace isolated from PID 1" >&2
  exit 1
}
initial_interfaces=$(ip -j link show)
[[ $(jq -r '[.[].ifname] | join(",")' <<<"$initial_interfaces") == lo ]] || {
  echo "Expected a fresh namespace with only loopback before setup" >&2
  exit 1
}
! ip route show default | grep -q . || {
  echo "Expected no default route before namespace setup" >&2
  exit 1
}
ip link set lo up
ip link add dummy0 type dummy
ip address add 192.0.2.2/32 dev dummy0
ip link set dummy0 up
ip route add default dev dummy0
interfaces=$(ip -j link show)
[[ $(jq -r '[.[].ifname] | sort | join(",")' <<<"$interfaces") == "dummy0,lo" ]] || {
  echo "Expected only private dummy0 and loopback in the test namespace" >&2
  exit 1
}
grep -Eq '^local 192\.0\.2\.2 dev lo([[:space:]]|$)' <<<"$(ip route get 192.0.2.2)" || {
  echo "Expected the private WebRTC host candidate route to loopback" >&2
  exit 1
}
grep -Eq '^default dev dummy0([[:space:]]|$)' <<<"$(ip route show default)" || {
  echo "Expected the isolated default route to terminate on dummy0 without a peer" >&2
  exit 1
}
qdisc_state=$(tc qdisc show dev lo)
grep -Eq '^qdisc noqueue .* root([[:space:]]|$)' <<<"$qdisc_state" || {
  echo "Refusing to replace unexpected loopback qdisc" >&2
  exit 1
}
test_status=0
DISPLAY= xvfb-run -a -s '-screen 0 2200x900x24 -nolisten tcp' \
  env CLOUD_CHROME_TEST_CHROME_BINARY="$chrome" \
    CLOUD_CHROME_TEST_TEMP_DIR="$output" \
    CLOUD_CHROME_TEST_NETWORK_PROFILE="$profile" \
    CLOUD_CHROME_TEST_NETWORK_ISOLATED=1 \
    CLOUD_CHROME_TEST_SERVER_PORT=39731 \
    bun "$repo_root/tests/integration/webrtc-wss-video-transport-compare.mjs" \
    >"$output/fixture.stdout.log" 2>"$output/fixture.stderr.log" || test_status=$?
if (( test_status == 0 )); then
  jq -s -e 'length >= 1 and (.[0] | type == "object" and .status == "pass")' \
    "$output/fixture.stdout.log" >/dev/null
  jq -s '.[0]' "$output/fixture.stdout.log" >"$output/measurement.json"
elif [[ -s "$output/network-failure-diagnostic.json" ]]; then
  jq -e 'type == "object"' "$output/network-failure-diagnostic.json" \
    >"$output/measurement.json"
fi
if [[ -s "$output/measurement.json" ]]; then
  cat "$output/measurement.json"
fi
if (( test_status != 0 )); then
  echo "Comparison failed; stdout/stderr retained separately in $output" >&2
  exit "$test_status"
fi
