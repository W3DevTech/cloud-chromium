#!/usr/bin/env bash
# A private Sway desktop (on Xvfb) with the Linux build, a local test cloud and a
# test page. Run as root; it touches nothing on the desktop user's real screen.
# See SKILL.md next to this file.
set -euo pipefail

SKILL=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=${CC_REPO:-$(cd "$SKILL/../../.." && pwd)}
CHROME=${CC_CHROME:-/data/chromium-160/src/out/Release/CloudChromium}
RUN_AS=${CC_SWAY_USER:-desktop}
NAME=${CC_SWAY_NAME:-cc-sway}
XNUM=${CC_SWAY_DISPLAY:-77}
PAGE_PORT=${CC_SWAY_PAGE_PORT:-8765}

[[ $NAME =~ ^cc-sway[a-z0-9-]*$ ]] || { echo "CC_SWAY_NAME must start with cc-sway" >&2; exit 2; }
DESK=/tmp/$NAME   # owned by RUN_AS: sway, browser profile, screenshots
STATE=/run/$NAME  # owned by root: cloud and page logs

die() { echo "sway.sh: $*" >&2; exit 1; }
as_user() { runuser -u "$RUN_AS" -- "$@"; }
user_systemd() { systemctl --user --machine="$RUN_AS@.host" "$@"; }
user_unit() { local unit=$1; shift; systemd-run -q --user --machine="$RUN_AS@.host" --collect --unit="$unit" "$@"; }
root_unit() { local unit=$1; shift; systemd-run -q --collect --unit="$unit" "$@"; }
wayland_socket() { ls "$DESK/rt" 2>/dev/null | grep -E '^wayland-[0-9]+$' | head -1; }

wait_for() { # seconds, what, command...
  local seconds=$1 what=$2; shift 2
  for _ in $(seq $((seconds * 5))); do "$@" >/dev/null 2>&1 && return 0; sleep .2; done
  die "timed out waiting for $what; parts may still be running, clean up with '$0 down'"
}

cloud_value() { python3 -I -c 'import json,sys; print(json.loads(open(sys.argv[1]).readline())[sys.argv[2]])' "$STATE/cloud.json" "$1"; }

up() {
  [[ $EUID -eq 0 ]] || die "run as root"
  local tool
  for tool in Xvfb sway grim xdotool bun python3; do command -v "$tool" >/dev/null || die "missing $tool"; done
  id "$RUN_AS" >/dev/null || die "no user $RUN_AS"
  [[ -x $CHROME ]] || die "no browser at $CHROME (build it first)"
  [[ ! -e $DESK && ! -e $STATE ]] || die "$NAME is already up, or was left behind: check '$0 status', then '$0 down'"
  [[ ! -e /tmp/.X11-unix/X$XNUM ]] || die "display :$XNUM is taken; set CC_SWAY_DISPLAY"
  ! (exec 3<>"/dev/tcp/127.0.0.1/$PAGE_PORT") 2>/dev/null || die "port $PAGE_PORT is taken; set CC_SWAY_PAGE_PORT"

  install -d -o "$RUN_AS" -g "$RUN_AS" -m 700 "$DESK" "$DESK/rt" "$DESK/shots" "$DESK/files"
  install -d -m 700 "$STATE"
  # Downloads stay in the private folder, not the desktop user's real one.
  install -d -o "$RUN_AS" -g "$RUN_AS" -m 700 "$DESK/downloads" "$DESK/profile" "$DESK/profile/Default"
  printf '{"download":{"default_directory":"%s"}}' "$DESK/downloads" >"$DESK/profile/Default/Preferences"
  chown "$RUN_AS:$RUN_AS" "$DESK/profile/Default/Preferences"
  if [[ ${CC_SWAY_FOLLOW_PREFS:-} == 1 ]]; then touch "$STATE/follow-prefs"; fi
  printf 'xwayland disable\ndefault_border none\nfocus_follows_mouse no\noutput X11-1 resolution 1440x900\n' >"$DESK/sway.conf"
  chmod 644 "$DESK/sway.conf"
  echo 'test file for upload' >"$DESK/files/upload.txt"

  user_unit "$NAME-xvfb" "$(command -v Xvfb)" ":$XNUM" -screen 0 1440x900x24 -nolisten tcp
  wait_for 10 Xvfb test -e "/tmp/.X11-unix/X$XNUM"
  user_unit "$NAME-sway" --setenv=XDG_RUNTIME_DIR="$DESK/rt" --setenv=DISPLAY=":$XNUM" \
    --setenv=WLR_BACKENDS=x11 --setenv=WLR_RENDERER=pixman "$(command -v sway)" -c "$DESK/sway.conf"
  wait_for 15 "the sway socket" bash -c "ls '$DESK/rt' | grep -qE '^wayland-[0-9]+$'"

  root_unit "$NAME-page" "$(command -v python3)" -I "$SKILL/test-page.py" "$STATE/events.log" "$PAGE_PORT"
  root_unit "$NAME-cloud" --working-directory="$REPO" --setenv=PATH="$PATH" \
    --setenv=CLOUD_CHROME_TEST_CHROME_BINARY="$CHROME" \
    -p StandardOutput="file:$STATE/cloud.json" -p StandardError="file:$STATE/cloud-errors.log" \
    "$(command -v bun)" tests/fixtures/local-cloud.ts
  wait_for 60 "the local cloud (see $STATE/cloud-errors.log)" grep -q '"origin"' "$STATE/cloud.json"

  browser "$@"
  echo "up. test page: http://127.0.0.1:$PAGE_PORT/  shots: $DESK/shots  events: $STATE/events.log"
}

browser() { # extra browser arguments
  local socket
  socket=$(wayland_socket)
  [[ -n $socket ]] || die "not up"
  user_systemd is-active -q "$NAME-browser" && die "browser is already running (use restart)"
  # The switch overrides the Labs setting, so testing that setting needs it gone.
  local cloud_switch=(--enable-cloud-browsing)
  [[ -e $STATE/follow-prefs ]] && cloud_switch=()
  user_unit "$NAME-browser" --setenv=WAYLAND_DISPLAY="$socket" --setenv=XDG_RUNTIME_DIR="$DESK/rt" \
    "$CHROME" --ozone-platform=wayland --user-data-dir="$DESK/profile" --no-first-run --password-store=basic \
    --enable-logging=stderr "${cloud_switch[@]}" \
    --cloudchromium-launcher-origin-for-testing="$(cloud_value origin)" \
    --disable-features=LocalNetworkAccessChecks "$@"
  sleep 6
  user_systemd is-active -q "$NAME-browser" \
    || die "the browser exited; see 'journalctl _SYSTEMD_USER_UNIT=$NAME-browser.service', then '$0 down'"
}

restart() {
  user_systemd stop "$NAME-browser" || true
  browser --restore-last-session "$@"
}

ui() { # a chain of actions, e.g.: ui c 100 200 type hello key Return w 2 shot after
  local socket
  socket=$(wayland_socket)
  [[ -n $socket ]] || die "not up"
  x() { as_user env DISPLAY=":$XNUM" xdotool "$@"; }
  move() { x mousemove "$1" "$2"; sleep .25; }
  while (($#)); do
    case $1 in
      c) move "$2" "$3"; x click 1; sleep .2; shift 3 ;;            # click
      cm) move "$2" "$3"; x click 2; sleep .2; shift 3 ;;           # middle click
      cc) move "$2" "$3"; x keydown ctrl; x click 1; x keyup ctrl; sleep .2; shift 3 ;; # ctrl click
      r) move "$2" "$3"; x click 3; sleep .3; shift 3 ;;            # right click
      dbl) move "$2" "$3"; x click --repeat 2 --delay 90 1; sleep .2; shift 3 ;;
      tri) move "$2" "$3"; x click --repeat 3 --delay 90 1; sleep .2; shift 3 ;;
      mv) move "$2" "$3"; shift 3 ;;
      drag) # x1 y1 x2 y2
        move "$2" "$3"; x mousedown 1; sleep .2
        local i
        for i in 1 2 3 4 5 6 7 8; do x mousemove $(($2 + ($4 - $2) * i / 8)) $(($3 + ($5 - $3) * i / 8)); sleep .1; done
        sleep .3; x mouseup 1; shift 5 ;;
      wheel) # x y 4|5 (up|down) notches
        move "$2" "$3"; for _ in $(seq "$5"); do x click "$4"; sleep .12; done; shift 5 ;;
      cwheel) # ctrl + wheel, same arguments
        move "$2" "$3"; x keydown ctrl; for _ in $(seq "$5"); do x click "$4"; sleep .25; done; x keyup ctrl; shift 5 ;;
      type) x type --delay 60 -- "$2"; sleep .3; shift 2 ;;
      key) x key --delay 120 "$2"; sleep .3; shift 2 ;;              # e.g. ctrl+l, Return
      w) sleep "$2"; shift 2 ;;
      shot) shot "$2"; shift 2 ;;
      *) die "unknown action $1" ;;
    esac
  done
}

shot() { # name
  as_user env XDG_RUNTIME_DIR="$DESK/rt" WAYLAND_DISPLAY="$(wayland_socket)" grim "$DESK/shots/$1.png"
  echo "$DESK/shots/$1.png"
}

cloud() { # state | sleep | kill-worker | switches '{...}'
  local control
  control=$(cloud_value control)
  case ${1:-state} in
    state) curl -sm20 "$control/" ;;
    sleep | kill-worker) curl -sm60 -X POST "$control/$1" ;;
    switches) curl -sm20 -X POST "$control/switches" -d "$2" ;;
    *) die "unknown cloud command $1" ;;
  esac
  echo
}

status() {
  local unit
  for unit in xvfb sway browser; do echo "$NAME-$unit: $(user_systemd is-active "$NAME-$unit" || true)"; done
  for unit in page cloud; do echo "$NAME-$unit: $(systemctl is-active "$NAME-$unit" || true)"; done
  ls -d "$DESK" "$STATE" 2>/dev/null || true
}

down() { # [directory to keep the screenshots and event log in]
  if [[ -n ${1:-} && -d $DESK ]]; then
    mkdir -p "$1"
    cp "$DESK"/shots/*.png "$STATE/events.log" "$1"/ 2>/dev/null || true
  fi
  user_systemd stop "$NAME-browser" "$NAME-sway" "$NAME-xvfb" 2>/dev/null || true
  systemctl stop "$NAME-cloud" "$NAME-page" 2>/dev/null || true
  rm -rf -- "$DESK" "$STATE"
  status
}

command=${1:-}
[[ $# -gt 0 ]] && shift
case $command in
  up | browser | restart | ui | shot | cloud | status | down) "$command" "$@" ;;
  *) die "usage: sway.sh up|browser|restart|ui|shot|cloud|status|down" ;;
esac
