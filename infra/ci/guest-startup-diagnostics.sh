#!/usr/bin/env bash
# Emit service state and fixed error categories. Guest logs can contain credentials.
set -euo pipefail
state=${1:-"$HOME/ci-fixture/native-login"}
printf 'kernel=%s architecture=%s debian=%s\n' "$(uname -r)" "$(uname -m)" "$(cat /etc/debian_version)"
for service in fixture control-plane; do
  status=absent
  if [[ -r "$state/$service.pid" ]]; then
    pid=$(cat "$state/$service.pid")
    status=stopped
    if [[ "$pid" =~ ^[0-9]+$ ]] && kill -0 "$pid" 2>/dev/null; then status=running; fi
  fi
  printf '%s_process=%s\n' "$service" "$status"
done
for port in 8787 18888 18443 19443; do
  listeners=$(ss -H -ltn "sport = :$port" | wc -l)
  printf 'port_%s_listeners=%d\n' "$port" "$listeners"
done
if [[ -f "$state/logs/control-plane.log" ]]; then
  if grep -Fq 'DevToolsActivePort' "$state/logs/control-plane.log"; then
    echo 'browser_discovery_error=1'
  fi
  if grep -Fq 'Chromium DevTools command timed out' "$state/logs/control-plane.log"; then
    echo 'browser_command_timeout=1'
  fi
fi
printf 'chrome_processes=%s\n' "$(ps -eo comm= | awk '$1 == "CloudChromium" { n++ } END { print n+0 }')"
awk '$1 == "MemAvailable:" { print "mem_available_kib=" $2 }' /proc/meminfo
