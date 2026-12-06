#!/usr/bin/env bash
# Local smoke of the desktop plumbing (not of the browser). Needs Xvfb, openbox,
# ffmpeg, xdotool, xmessage and bun. Proves: the desktop starts, the recording
# is finalized into a playable mp4, step screenshots follow the NN-<stepid>.png
# naming, redaction runs, and the analyzer flags the steps this smoke skipped.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
work="$(mktemp -d)"
raw="$work/raw"
export VNC_DISPLAY_NUMBER="${VNC_DISPLAY_NUMBER:-187}"
trap 'bash "$here/record.sh" stop "$raw" >/dev/null 2>&1 || true; bash "$here/stop-desktop.sh" "$raw" || true' EXIT
bash "$here/start-desktop.sh" "$raw"
DISPLAY="$(sed -n 's/^DISPLAY=//p' "$raw/desktop.env")"
export DISPLAY
bash "$here/record.sh" start "$raw"
VIDEO_START_MS="$(sed -n 's/.*"epochMs":\([0-9]*\).*/\1/p' "$raw/video-start.json")"
export VIDEO_START_MS
VNC_RUN_DIR="$raw" bun "$here/test/smoke-local.ts"
bash "$here/record.sh" stop "$raw"
cat "$raw/video.json"; echo
ls "$raw/screens"
bash "$here/redact.sh" "$raw" "$work/out"
if bun "$here/analyze.ts" "$work/out" --allowlist "$here/allowlist-chrome-errors.txt" --summary-out "$work/summary.json" >"$work/analyze.txt"; then
  echo "analyzer unexpectedly passed a truncated run" >&2
  exit 1
fi
grep -c '^- missing_step' "$work/analyze.txt" | sed 's/^/missing_step findings: /'
echo "smoke artifacts in $work"
