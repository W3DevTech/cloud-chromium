#!/usr/bin/env bash
# One aggregate sample. No process arguments, URLs, or profile paths are recorded.
set -euo pipefail
export LC_ALL=C
read -r total available < <(awk '/^MemTotal:/ { total=$2 } /^MemAvailable:/ { available=$2 }
  END { if (!total || !available) exit 1; print total, available }' /proc/meminfo)
pid_file=${1:-"$HOME/ci-fixture/native-login/control-plane.pid"}
read -r control_pid < "$pid_file"
[[ "$control_pid" =~ ^[1-9][0-9]*$ && "$control_pid" != 1 ]]
# Another browser on the worker must not satisfy the product liveness check.
read -r processes rss < <(ps -eo pid=,ppid=,comm=,rss= | awk -v root="$control_pid" '
  { parent[$1]=$2 }
  $3 == "chrome" && NF == 4 { memory[$1]=$4 }
  END {
    for (pid in memory) {
      ancestor=parent[pid]
      for (depth=0; ancestor > 1 && depth < NR; depth++) {
        if (ancestor == root) { count++; rss+=memory[pid]; break }
        ancestor=parent[ancestor]
      }
    }
    print count+0, rss+0
  }')
disk_used=$(df -k --output=used / | tail -1)
printf '%s\t%s\t%s\t%s\t%s\t%d\n' "$(date -u +%FT%TZ)" "$processes" "$rss" "$total" "$available" "$disk_used"
