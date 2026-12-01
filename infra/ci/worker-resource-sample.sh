#!/usr/bin/env bash
# One aggregate sample. No process arguments, URLs, or profile paths are recorded.
set -euo pipefail
export LC_ALL=C
read -r total available < <(awk '/^MemTotal:/ { total=$2 } /^MemAvailable:/ { available=$2 }
  END { if (!total || !available) exit 1; print total, available }' /proc/meminfo)
read -r processes rss < <(ps -eo comm=,rss= | awk '$1 == "chrome" { count++; rss+=$2 }
  END { print count+0, rss+0 }')
disk_used=$(df -k --output=used / | tail -1)
printf '%s\t%s\t%s\t%s\t%s\t%d\n' "$(date -u +%FT%TZ)" "$processes" "$rss" "$total" "$available" "$disk_used"
