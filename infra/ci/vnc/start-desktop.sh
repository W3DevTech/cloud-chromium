#!/usr/bin/env bash
# Start a disposable visible desktop: Xvfb plus the openbox window manager.
#
#   bash start-desktop.sh RUN_DIR
#
# Writes RUN_DIR/desktop.env (DISPLAY and process ids) and, when GITHUB_ENV is
# set, exports DISPLAY for later steps. The screen defaults to 1440x900x24 and
# can be changed with VNC_SCREEN_SPEC (for example 1920x1080x24).
set -euo pipefail

run_dir="${1:?usage: start-desktop.sh RUN_DIR}"
display_number="${VNC_DISPLAY_NUMBER:-99}"
screen_spec="${VNC_SCREEN_SPEC:-1440x900x24}"
[[ "$display_number" =~ ^[0-9]{1,3}$ ]]
[[ "$screen_spec" =~ ^[0-9]{3,4}x[0-9]{3,4}x(24|32)$ ]]
mkdir -p "$run_dir"
display=":$display_number"

if [[ -e "/tmp/.X11-unix/X$display_number" ]]; then
  echo "X display $display already exists; refusing to reuse it" >&2
  exit 1
fi

# -nolisten tcp: the X server is reachable only through its Unix socket.
Xvfb "$display" -screen 0 "$screen_spec" -nolisten tcp -ac >"$run_dir/xvfb.log" 2>&1 &
xvfb_pid=$!
for _ in $(seq 1 100); do
  if DISPLAY="$display" xdpyinfo >/dev/null 2>&1; then break; fi
  if ! kill -0 "$xvfb_pid" 2>/dev/null; then
    echo "Xvfb exited during startup" >&2
    exit 1
  fi
  sleep 0.1
done
DISPLAY="$display" xdpyinfo >/dev/null

DISPLAY="$display" openbox >"$run_dir/openbox.log" 2>&1 &
openbox_pid=$!
for _ in $(seq 1 100); do
  # Capture first: with pipefail, "xprop | grep -q" can fail with SIGPIPE (status 141).
  wm_check="$(DISPLAY="$display" xprop -root _NET_SUPPORTING_WM_CHECK 2>/dev/null || true)"
  if [[ "$wm_check" == *"window id #"* ]]; then break; fi
  if ! kill -0 "$openbox_pid" 2>/dev/null; then
    echo "openbox exited during startup" >&2
    exit 1
  fi
  sleep 0.1
done
wm_check="$(DISPLAY="$display" xprop -root _NET_SUPPORTING_WM_CHECK 2>/dev/null || true)"
[[ "$wm_check" == *"window id #"* ]] || { echo "window manager did not register" >&2; exit 1; }

printf 'DISPLAY=%s\nXVFB_PID=%s\nOPENBOX_PID=%s\nSCREEN=%s\n' \
  "$display" "$xvfb_pid" "$openbox_pid" "$screen_spec" >"$run_dir/desktop.env"
if [[ -n "${GITHUB_ENV:-}" ]]; then
  printf 'DISPLAY=%s\n' "$display" >>"$GITHUB_ENV"
fi
echo "Desktop ready on $display at $screen_spec"
