#!/usr/bin/env bash
# Test the exact macOS zip that ships. Runs on macOS.
#
#  1. Unpack the zip into a new directory and verify the app's signature.
#  2. Open the re-signed app windowed, with the GPU on and an empty profile,
#     load a local page, confirm it rendered over DevTools, quit normally and
#     wait for every process to exit. Fail on leftover processes, crash reports
#     created during the test, or GPU process crashes
#     (infra/ci/smoke-packaged-browser.py).
#  3. Do the same from a mounted disk image under /Volumes. v2026-12-17 crashed
#     there: the sandboxed "Aperitif" helper aborted in
#     base::apple::BundleFromPath. The browser fix comes later, so by default
#     this run reports clearly and saves its crash reports but does not fail
#     the build. Flip VOLUMES_CHECK_BLOCKING to 1 (or set
#     CLOUDCHROMIUM_VOLUMES_CHECK_BLOCKING=1) once the fix has landed.
#
# Honest limits: GitHub's macOS runners are virtual machines. The GPU process
# runs against Apple's paravirtualized GPU, not real hardware, so a GPU crash
# that only happens on a physical GPU or display cannot be caught here. A
# runner without a logged-in GUI session cannot open windows at all and fails
# step 2 loudly rather than skipping it.
#
# Usage: test-macos-package.sh <CloudChromium-macOS-arm64.zip> [report-dir]
# Env:   CLOUDCHROMIUM_VOLUMES_CHECK_BLOCKING  0 or 1, overrides the switch below
#        CLOUDCHROMIUM_VOLUMES_TIMEOUT         seconds for the whole /Volumes section (default 900); a
#                                              timeout counts as "could not run" (status 2), never as a pass
#        CLOUDCHROMIUM_DETACH_TIMEOUT          seconds for each hdiutil detach (default 60)
#        CLOUDCHROMIUM_CRASH_REPORT_DIRS       colon-separated, default ~/Library/Logs/DiagnosticReports
#        CLOUDCHROMIUM_REQUIRE_RELEASE_STAMP   1 (default) requires cloudchromium-release.json in the app; the
#                                              build job tests the unstamped zip and sets 0
#        VOLUMES_ROOT                          where disk images mount (default /Volumes; tests only)
set -euo pipefail

# THE SWITCH. 0: a failing /Volumes run is reported but the build passes.
#              1: a failing /Volumes run fails the build.
VOLUMES_CHECK_BLOCKING="${CLOUDCHROMIUM_VOLUMES_CHECK_BLOCKING:-0}"
# Wall-clock bounds in seconds. macOS has no `timeout` command, so `bounded`
# below is a process-group watchdog.
VOLUMES_TIMEOUT="${CLOUDCHROMIUM_VOLUMES_TIMEOUT:-900}"
DETACH_TIMEOUT="${CLOUDCHROMIUM_DETACH_TIMEOUT:-60}"

zip="$1"
reports="${2:-${RUNNER_TEMP:-${TMPDIR:-/tmp}}/macos-package-test}"
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
volumes_root="${VOLUMES_ROOT:-/Volumes}"
crash_dirs="${CLOUDCHROMIUM_CRASH_REPORT_DIRS:-$HOME/Library/Logs/DiagnosticReports}"
test -s "$zip" || { echo "FAIL: $zip is missing or empty" >&2; exit 1; }
mkdir -p "$reports"
work="$(mktemp -d)"
mount_point=""

# bounded <seconds> <command...>: run in its own process group and kill the
# whole group after the deadline. Returns 124 on timeout, else the command's
# status. Works for shell functions too (bash 3.2 compatible: no wait -n).
#
# Race-free hand-over: the watcher and the caller each try to take a "claim"
# with mkdir, which is atomic. Whoever creates $claim first decides the
# outcome. The caller claims as soon as the command has exited; from then on
# the watcher does nothing (no marker, no signal). The watcher claims only when
# its deadline passed, and only then writes the marker and signals the group.
# So a finished command is never reported as timed out, and the watcher never
# signals a process group after the caller saw the command finish. The caller
# stops the watcher's sleep by killing the watcher's whole group, not by
# pkill on the sleep (which let the watcher continue).
bounded() {
  local secs="$1" pid watcher status=0 claim
  shift
  claim="$work/claim.$$.$RANDOM$RANDOM"
  set -m
  "$@" &
  pid=$!
  # The watcher is a background job of its own, so with job control it has its
  # own process group and its sleeps belong to that group.
  (
    sleep "$secs"
    if mkdir "$claim" 2>/dev/null; then
      : > "$claim/timedout"
      kill -TERM -- "-$pid" 2>/dev/null
      sleep 3
      kill -KILL -- "-$pid" 2>/dev/null
    fi
  ) >/dev/null 2>&1 &
  watcher=$!
  set +m
  wait "$pid" || status=$?
  if mkdir "$claim" 2>/dev/null; then
    # The command finished first: the watcher can no longer act.
    kill -TERM -- "-$watcher" 2>/dev/null || true
    kill "$watcher" 2>/dev/null || true
    wait "$watcher" 2>/dev/null || true
    rm -rf "$claim"
    return "$status"
  fi
  # The watcher claimed first: a real timeout. Let it finish killing the group
  # (TERM, 3 s, KILL) so nothing is left behind, then report.
  wait "$watcher" 2>/dev/null || true
  rm -rf "$claim"
  echo "TIMEOUT: stopped after ${secs}s: $1" >&2
  return 124
}

detach() {
  if [[ -n "$mount_point" ]]; then
    bounded "$DETACH_TIMEOUT" hdiutil detach "$mount_point" -quiet \
      || bounded "$DETACH_TIMEOUT" hdiutil detach "$mount_point" -force -quiet \
      || echo "WARNING: could not detach $mount_point; continuing" >&2
    mount_point=""
  fi
}
trap 'detach; rm -rf "$work"' EXIT

crash_args=()
IFS=: read -r -a dirs <<<"$crash_dirs"
for d in "${dirs[@]}"; do [[ -n "$d" ]] && crash_args+=(--crash-dir "$d"); done

smoke() { # <label> <app> [extra launcher args]
  local label="$1" app="$2"
  shift 2
  python3 -I "$here/smoke-packaged-browser.py" --exe "$app/Contents/MacOS/CloudChromium" --root "$app" \
    --label "$label" --report "$reports/$label-report.json" --save-crashes "$reports/crashes" \
    --crash-settle 5 ${crash_args[@]+"${crash_args[@]}"} "$@"
}

verify_app() {
  codesign --verify --deep --strict --verbose=2 "$1" || return 1
  if [[ "${CLOUDCHROMIUM_REQUIRE_RELEASE_STAMP:-1}" == 1 ]]; then
    test -f "$1/Contents/Resources/cloudchromium-release.json" || { echo "FAIL: the app carries no release identity" >&2; return 1; }
  fi
}

echo "::group::Unpack the shipped zip"
mkdir "$work/unpacked"
ditto -x -k "$zip" "$work/unpacked"
app="$work/unpacked/CloudChromium.app"
test -d "$app" || { echo "FAIL: the zip does not contain CloudChromium.app" >&2; exit 1; }
verify_app "$app"
echo "::endgroup::"

echo "::group::Windowed run of the unpacked app"
smoke zip "$app"
echo "::endgroup::"

echo "::group::Windowed run from a mounted disk image under $volumes_root"
volume_status=0
# Every step checks itself. Exit 2 means the image could not be built, mounted
# or verified, or the section timed out (the app never ran or never finished);
# exit 1 means the app ran from the mount and failed.
volumes_section() {
  local volname="CloudChromiumSmoke$$" mount
  mount="$volumes_root/$volname"
  echo "$mount" > "$work/mount-point"
  mkdir "$work/image-source" || return 2
  ditto "$app" "$work/image-source/CloudChromium.app" || return 2
  hdiutil create -quiet -volname "$volname" -srcfolder "$work/image-source" -format UDZO -ov "$work/test.dmg" || return 2
  hdiutil attach -quiet -nobrowse -readonly "$work/test.dmg" || return 2
  test -d "$mount/CloudChromium.app" || { echo "FAIL: the disk image did not mount at $mount" >&2; return 2; }
  verify_app "$mount/CloudChromium.app" || return 2
  smoke volumes "$mount/CloudChromium.app" || return 1
}
bounded "$VOLUMES_TIMEOUT" volumes_section || volume_status=$?
if [[ "$volume_status" -eq 124 ]]; then
  echo "TIMEOUT: the /Volumes section did not finish within ${VOLUMES_TIMEOUT}s" >&2
  volume_status=2
fi
if [[ -f "$work/mount-point" ]]; then mount_point="$(cat "$work/mount-point")"; fi
detach
echo "::endgroup::"

if [[ "$volume_status" -ne 0 ]]; then
  if [[ "$volume_status" -eq 1 ]]; then
    title="/Volumes run: the app failed from a mounted disk image"
    message="The app ran from a disk image under $volumes_root and failed (v2026-12-17 crashed in the sandboxed Aperitif helper, base::apple::BundleFromPath). Crash reports and the browser log are saved under $reports/crashes. Browser fix pending."
  else
    title="/Volumes run: could not mount or verify the disk image"
    message="The disk image could not be built, mounted, verified or finished in time under $volumes_root (status $volume_status), so the app never ran from /Volumes. This is a runner or packaging problem, not the known Aperitif crash. See the step output above."
  fi
  message="$message Set VOLUMES_CHECK_BLOCKING=1 in infra/ci/test-macos-package.sh to make this fail the build."
  if [[ "$VOLUMES_CHECK_BLOCKING" == 1 ]]; then
    echo "::error title=$title (blocking)::$message" >&2
    echo "FAIL: /Volumes check is blocking: $title" >&2
    exit 1
  fi
  echo "::warning title=$title (not blocking)::$message"
  echo "NOT BLOCKING: $title. $message"
fi
echo "macOS package check passed (unpacked app). /Volumes check: $([[ $volume_status -eq 0 ]] && echo passed || echo "failed, non-blocking")"
