#!/usr/bin/env bash
# Collect diagnostics after a failed or interrupted tour into RUN_DIR/failure/.
#
#   bash collect-failure.sh RUN_DIR
#
# Everything lands inside the raw run directory and therefore goes through the
# redaction pass before upload. Process listings carry names only (no command
# lines, which may hold URLs or flags). Crash dumps are listed, not copied:
# they are process memory and may hold page content, so they never leave the
# runner. Every command is best effort; this script never fails the job.
set -uo pipefail
run_dir="${1:?usage: collect-failure.sh RUN_DIR}"
out="$run_dir/failure"
mkdir -p "$out"

{
  date -u +%FT%TZ
  uname -a
  uptime
  free -m
  df -h /
} >"$out/host.txt" 2>&1
ps -eo pid,ppid,stat,etimes,rss,pcpu,comm --sort=-rss 2>&1 | head -n 60 >"$out/ps.txt"
{ sudo -n dmesg 2>/dev/null || dmesg 2>/dev/null || echo "dmesg unavailable"; } | tail -n 200 >"$out/dmesg-tail.txt"
if command -v xdpyinfo >/dev/null && [[ -n "${DISPLAY:-}" ]]; then
  xdpyinfo 2>&1 | head -n 30 >"$out/xdpyinfo.txt"
  xprop -root _NET_ACTIVE_WINDOW _NET_CLIENT_LIST >"$out/xprop-root.txt" 2>&1
fi
if [[ -d "$run_dir/crashes" ]]; then
  find "$run_dir/crashes" -type f -printf '%f\t%s bytes\n' 2>/dev/null >"$out/crash-dumps.txt"
  echo "dumps are intentionally not uploaded" >>"$out/crash-dumps.txt"
fi
for log in xvfb openbox ffmpeg x11vnc; do
  if [[ -f "$run_dir/$log.log" ]]; then tail -n 100 "$run_dir/$log.log" >"$out/$log.tail.txt"; fi
done
if command -v docker >/dev/null; then
  docker ps -a --format '{{.Names}}\t{{.Status}}' 2>&1 | head -n 20 >"$out/docker-ps.txt"
fi
state="${VNC_FIXTURE_DIR:-$HOME/ci-fixture/native-login}"
if [[ -d "$state/logs" ]]; then
  for log in control-plane dex-start gateway-start fixture; do
    if [[ -f "$state/logs/$log.log" ]]; then tail -n 150 "$state/logs/$log.log" >"$out/fixture-$log.tail.txt"; fi
  done
fi
ls -la "$run_dir" >"$out/run-dir.txt" 2>&1
echo "Failure diagnostics collected in $out (raw; redact before upload)"
exit 0
