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
clock_ticks=$(getconf CLK_TCK)
read -r processes rss cpu_seconds < <(ps -eo pid=,ppid=,comm=,rss= | awk -v root="$control_pid" -v hz="$clock_ticks" '
  { parent[$1]=$2 }
  $3 == "CloudChromium" && NF == 4 { memory[$1]=$4 }
  END {
    for (pid in memory) {
      ancestor=parent[pid]
      for (depth=0; ancestor > 1 && depth < NR; depth++) {
        if (ancestor == root) {
          file="/proc/" pid "/stat"
          if ((getline line < file) > 0) {
            # Fields 14 and 15 follow the PID and parenthesized process name.
            sub(/^.*\) /, "", line)
            split(line, fields, " ")
            ticks+=fields[12]+fields[13]
            count++
            rss+=memory[pid]
          }
          close(file)
          break
        }
        ancestor=parent[ancestor]
      }
    }
    printf "%d %d %.3f\n", count, rss, ticks/hz
  }')
disk_used=$(df -k --output=used / | tail -1)
printf '%s\t%s\t%s\t%s\t%s\t%d\t%s\n' "$(date -u +%FT%TZ)" "$processes" "$rss" "$total" "$available" "$disk_used" "$cpu_seconds"
