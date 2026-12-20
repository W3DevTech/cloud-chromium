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
#     base::apple::BundleFromPath. The cause is not known and there is no
#     browser-side fix in the tree (an untested sandbox-profile hedge was
#     dropped), so by default this run reports clearly and saves its crash
#     reports but does not fail the build. Flip VOLUMES_CHECK_BLOCKING to 1 (or set
#     CLOUDCHROMIUM_VOLUMES_CHECK_BLOCKING=1) once a Mac run has shown it works.
#  4. Do the same from an emulated App Translocation mount (a read-only nullfs
#     mount of the app's folder at .../T/AppTranslocation/<UUID>/d, which is
#     where Gatekeeper runs a quarantined app that was not moved). It needs
#     root (sudo -n mount_nullfs); when the runner refuses, the section says so
#     (status 2) and never counts as a pass. Not blocking until proven
#     (TRANSLOCATION_CHECK_BLOCKING). Real LaunchServices translocation is NOT
#     exercised: the app is started directly.
#  5. Stay-up window of the unpacked app: run it again and keep it up for DWELL
#     seconds after its page rendered, so a helper that dies a moment later
#     still fails the run. INFORMATIONAL (DWELL_CHECK_BLOCKING=0): the blocking
#     unpacked run of step 2 is exactly what the release job already blocked on
#     before this check existed, with no stay-up window, so adding the window
#     cannot start failing a release that passed before. The /Volumes and
#     translocated runs also use the window (they are informational anyway).
#  The /Volumes and translocated runs also turn on sandbox logging, save the
#  sandbox denials the system logged, and record the path spellings
#  (infra/ci/macos-path-spellings.py) in the report directory.
#
# Honest limits: GitHub's macOS runners are virtual machines. The GPU process
# runs against Apple's paravirtualized GPU, not real hardware, so a GPU crash
# that only happens on a physical GPU or display cannot be caught here. A
# runner without a logged-in GUI session cannot open windows at all and fails
# step 2 loudly rather than skipping it.
#
# Usage: test-macos-package.sh <CloudChromium-macOS-arm64.zip> [report-dir]
# Env:   CLOUDCHROMIUM_VOLUMES_CHECK_BLOCKING  0 or 1, overrides the switch below
#        CLOUDCHROMIUM_VOLUMES_TIMEOUT         seconds for the whole /Volumes section (default 600); a
#                                              timeout counts as "could not run" (status 2), never as a pass
#        CLOUDCHROMIUM_DETACH_TIMEOUT          seconds for each hdiutil detach / umount (default 60)
#        CLOUDCHROMIUM_UNPACK_TIMEOUT          seconds for unpack + signature check (default 300); a timeout FAILS
#        CLOUDCHROMIUM_UNPACKED_RUN_TIMEOUT    seconds for the blocking unpacked run (default 600); a timeout FAILS
#                                              (before this bound a hang ran into the step's own timeout, which also failed)
#        CLOUDCHROMIUM_MIN_SECTION_SECONDS     a section is skipped when less than this is left of the budget (default 60; tests lower it)
#        CLOUDCHROMIUM_INFO_BUDGET_SECONDS     seconds ALL informational sections (stay-up, /Volumes, translocation,
#                                              including their sandbox-log saves) may use together (default 1200). Each
#                                              section gets min(its own limit, what is left); below 60 s left it is
#                                              skipped (status 2). This is what keeps the release step inside its
#                                              timeout-minutes (see the worst-case arithmetic below).
#        CLOUDCHROMIUM_CRASH_REPORT_DIRS       colon-separated, default ~/Library/Logs/DiagnosticReports
#        CLOUDCHROMIUM_REQUIRE_RELEASE_STAMP   1 (default) requires cloudchromium-release.json in the app; the
#                                              build job tests the unstamped zip and sets 0
#        CLOUDCHROMIUM_TRANSLOCATION_CHECK_BLOCKING  0 or 1, like the /Volumes switch (default 0)
#        CLOUDCHROMIUM_TRANSLOCATION_TIMEOUT   seconds for the translocation section (default 300)
#        CLOUDCHROMIUM_DWELL_SECONDS           seconds the stay-up runs keep the browser up after its page rendered
#                                              (default 15; 0 skips the stay-up section)
#        CLOUDCHROMIUM_DWELL_CHECK_BLOCKING    0 or 1, like the /Volumes switch (default 0)
#        CLOUDCHROMIUM_DWELL_TIMEOUT           seconds for the stay-up section (default 300)
#        VOLUMES_ROOT                          where disk images mount (default /Volumes; tests only)
#        TRANSLOCATION_ROOT                    parent of AppTranslocation (default DARWIN_USER_TEMP_DIR; tests only)
#
# Worst case of this whole script with the defaults, in seconds (the release job's
# step 'Test the shipped macOS package' has timeout-minutes 55 = 3300 and no
# continue-on-error, so this sum must stay well below it; infra/ci/
# test-macos-release-fixes.py checks the arithmetic against the workflow):
#   unpack + signature check   300  (UNPACK_TIMEOUT)
#   blocking unpacked run      600  (UNPACKED_RUN_TIMEOUT)
#   informational sections    1200  (INFO_BUDGET, shared by the three sections
#                                    and their sandbox-log saves; each section is
#                                    also capped by its own limit 300/600/300)
#   detach + unmount cleanup   240  (hdiutil detach and umount, each tried twice at DETACH_TIMEOUT)
#   TERM-to-KILL grace         110  (GRACE, 10 s, for each of the 11 bounded runs that can time out: 5 parts,
#                                    4 detach/umount attempts, 2 sandbox-log saves)
#   total                     2450  = 40.8 minutes, 14 minutes under the step timeout (55 minutes)
set -euo pipefail

# THE SWITCH. 0: a failing /Volumes run is reported but the build passes.
#              1: a failing /Volumes run fails the build.
VOLUMES_CHECK_BLOCKING="${CLOUDCHROMIUM_VOLUMES_CHECK_BLOCKING:-0}"
# Wall-clock bounds in seconds. macOS has no `timeout` command, so `bounded`
# below is a process-group watchdog.
VOLUMES_TIMEOUT="${CLOUDCHROMIUM_VOLUMES_TIMEOUT:-600}"
UNPACK_TIMEOUT="${CLOUDCHROMIUM_UNPACK_TIMEOUT:-300}"
UNPACKED_RUN_TIMEOUT="${CLOUDCHROMIUM_UNPACKED_RUN_TIMEOUT:-600}"
INFO_BUDGET="${CLOUDCHROMIUM_INFO_BUDGET_SECONDS:-1200}"
MIN_SECTION_SECONDS="${CLOUDCHROMIUM_MIN_SECTION_SECONDS:-60}"
# TERM to KILL delay when a bound is reached. The launcher needs this long to stop the browser and its
# helpers (they live in their own session, so only the launcher can); 3 s was too short on a loaded machine.
GRACE="${CLOUDCHROMIUM_BOUNDED_GRACE_SECONDS:-10}"
DETACH_TIMEOUT="${CLOUDCHROMIUM_DETACH_TIMEOUT:-60}"
TRANSLOCATION_CHECK_BLOCKING="${CLOUDCHROMIUM_TRANSLOCATION_CHECK_BLOCKING:-0}"
TRANSLOCATION_TIMEOUT="${CLOUDCHROMIUM_TRANSLOCATION_TIMEOUT:-300}"
DWELL_SECONDS="${CLOUDCHROMIUM_DWELL_SECONDS:-15}"
DWELL_CHECK_BLOCKING="${CLOUDCHROMIUM_DWELL_CHECK_BLOCKING:-0}"
DWELL_TIMEOUT="${CLOUDCHROMIUM_DWELL_TIMEOUT:-300}"

zip="$1"
reports="${2:-${RUNNER_TEMP:-${TMPDIR:-/tmp}}/macos-package-test}"
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
volumes_root="${VOLUMES_ROOT:-/Volumes}"
crash_dirs="${CLOUDCHROMIUM_CRASH_REPORT_DIRS:-$HOME/Library/Logs/DiagnosticReports}"
test -s "$zip" || { echo "FAIL: $zip is missing or empty" >&2; exit 1; }
mkdir -p "$reports"
work="$(mktemp -d)"
mount_point=""
translocation_mount=""
active_group=""
active_watcher=""
cleanup_failed=0
# Mounts this script makes are listed here BEFORE they are made and the file is
# removed once they are gone, so a wrapper that had to kill this script can
# still unmount what was left (macos-package-check-informational.sh reads it).
ledger="$reports/mounts.ledger"
rm -f "$ledger"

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
  active_group="$pid"
  # The watcher is a background job of its own, so with job control it has its
  # own process group and its sleeps belong to that group.
  (
    sleep "$secs"
    if mkdir "$claim" 2>/dev/null; then
      : > "$claim/timedout"
      kill -TERM -- "-$pid" 2>/dev/null
      sleep "${GRACE:-10}"
      kill -KILL -- "-$pid" 2>/dev/null
    fi
  ) >/dev/null 2>&1 &
  watcher=$!
  set +m
  active_watcher="$watcher"
  wait "$pid" || status=$?
  active_group=""
  active_watcher=""
  if mkdir "$claim" 2>/dev/null; then
    # The command finished first: the watcher can no longer act.
    kill -TERM -- "-$watcher" 2>/dev/null || true
    kill "$watcher" 2>/dev/null || true
    wait "$watcher" 2>/dev/null || true
    rm -rf "$claim"
    return "$status"
  fi
  # The watcher claimed first: a real timeout. Let it finish killing the group
  # (TERM, GRACE s, KILL) so nothing is left behind, then report.
  wait "$watcher" 2>/dev/null || true
  rm -rf "$claim"
  echo "TIMEOUT: stopped after ${secs}s: $1" >&2
  return 124
}

# Informational sections share one budget. section_limit <own limit> prints how
# many seconds the next section may use: min(own limit, budget left), or 0 when
# fewer than MIN_SECTION_SECONDS are left (the caller then skips the section).
info_start="$SECONDS"   # reset right before the first informational section (it runs in a $(...) subshell, so it cannot be set lazily)
section_limit() {
  local want="$1" left
  left=$(( INFO_BUDGET - (SECONDS - info_start) ))
  if (( left < MIN_SECTION_SECONDS )); then echo 0; return 0; fi
  if (( left < want )); then want="$left"; fi
  echo "$want"
}

detach() {
  if [[ -n "$mount_point" ]]; then
    bounded "$DETACH_TIMEOUT" hdiutil detach "$mount_point" -quiet \
      || bounded "$DETACH_TIMEOUT" hdiutil detach "$mount_point" -force -quiet \
      || { echo "WARNING: could not detach $mount_point; continuing" >&2; cleanup_failed=1; }
    mount_point=""
  fi
}
# Unmount the emulated translocation mount (root is needed to mount it, so also to unmount it).
untranslocate() {
  if [[ -n "$translocation_mount" ]]; then
    bounded "$DETACH_TIMEOUT" sudo -n umount "$translocation_mount" \
      || bounded "$DETACH_TIMEOUT" sudo -n umount -f "$translocation_mount" \
      || { echo "WARNING: could not unmount $translocation_mount; continuing" >&2; cleanup_failed=1; }
    rmdir "$translocation_mount" 2>/dev/null || true
    translocation_mount=""
  fi
}
finish() {
  detach
  untranslocate
  # Keep the ledger when something could not be unmounted, for the wrapper to retry.
  if [[ "$cleanup_failed" -eq 0 ]]; then rm -f "$ledger"; fi
  rm -rf "$work"
}
trap finish EXIT
# A watchdog (macos-package-check-informational.sh) or a cancelled job stops this
# script with SIGTERM or SIGINT. Stop the section that is running (its own process
# group: the launcher, and through it the browser and its helpers) and exit, so that
# the EXIT trap above still detaches the disk image and unmounts the translocation
# mount before the next workflow step starts.
on_stop_signal() {
  trap '' TERM INT
  if [[ -n "$active_group" ]]; then
    kill -TERM -- "-$active_group" 2>/dev/null || true
    [[ -z "$active_watcher" ]] || kill -TERM -- "-$active_watcher" 2>/dev/null || true
    sleep "${GRACE:-10}"
    kill -KILL -- "-$active_group" 2>/dev/null || true
    [[ -z "$active_watcher" ]] || kill -KILL -- "-$active_watcher" 2>/dev/null || true
    active_group=""
    active_watcher=""
  fi
  echo "STOPPED: the macOS package check was interrupted" >&2
  exit 143
}
trap on_stop_signal TERM INT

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

# Which spelling of the bundle path the sandbox allows and which one a helper
# reads under (UNVERIFIED ON MAC; see macos-path-spellings.py). Never fails.
spellings() { # <label> <app>
  python3 -I "$here/macos-path-spellings.py" "$1" "$2" --json "$reports/path-spellings-$1.json" >/dev/null 2>"$work/spellings.err" || true
  if [[ -s "$work/spellings.err" ]]; then cat "$work/spellings.err" >&2; fi
}

# Sandbox denials the system logged during the last minutes. Best effort and
# bounded: the log tool can be slow, and a runner may not allow it at all.
save_sandbox_denials() { # <label>
  bounded 60 sh -c 'log show --last 10m --style compact --predicate "eventMessage CONTAINS \"Sandbox:\" AND eventMessage CONTAINS \"deny\"" > "$0" 2>&1' \
    "$reports/sandbox-denials-$1.txt" || echo "NOTE: could not save the sandbox denials for $1" >&2
}

verify_app() {
  codesign --verify --deep --strict --verbose=2 "$1" || return 1
  if [[ "${CLOUDCHROMIUM_REQUIRE_RELEASE_STAMP:-1}" == 1 ]]; then
    test -f "$1/Contents/Resources/cloudchromium-release.json" || { echo "FAIL: the app carries no release identity" >&2; return 1; }
  fi
}

echo "::group::Unpack the shipped zip"
mkdir "$work/unpacked"
app="$work/unpacked/CloudChromium.app"
unpack_section() {
  ditto -x -k "$zip" "$work/unpacked" || return 1
  test -d "$app" || { echo "FAIL: the zip does not contain CloudChromium.app" >&2; return 1; }
  verify_app "$app"
}
unpack_status=0
bounded "$UNPACK_TIMEOUT" unpack_section || unpack_status=$?
if [[ "$unpack_status" -ne 0 ]]; then
  echo "FAIL: unpacking or verifying the zip failed (status $unpack_status; 124 = timed out after ${UNPACK_TIMEOUT}s)" >&2
  exit 1
fi
echo "::endgroup::"

echo "::group::Windowed run of the unpacked app"
# Blocking, and exactly the run that existed before the stay-up window: no dwell.
# Bounded so a hang costs UNPACKED_RUN_TIMEOUT, not the rest of the step's time.
run_status=0
bounded "$UNPACKED_RUN_TIMEOUT" smoke zip "$app" --dwell 0 || run_status=$?
if [[ "$run_status" -ne 0 ]]; then
  echo "FAIL: the windowed run of the unpacked app failed (status $run_status; 124 = timed out after ${UNPACKED_RUN_TIMEOUT}s)" >&2
  exit 1
fi
echo "::endgroup::"

info_start="$SECONDS"
dwell_status=0
if awk -v d="$DWELL_SECONDS" 'BEGIN { exit !(d > 0) }'; then
  echo "::group::Stay-up window of the unpacked app (${DWELL_SECONDS}s after the page rendered)"
  # Same exit codes as the other sections; 124 (timeout) counts as "did not finish".
  dwell_limit="$(section_limit "$DWELL_TIMEOUT")"
  if [[ "$dwell_limit" -le 0 ]]; then
    echo "SKIPPED: the stay-up section, the informational time budget (${INFO_BUDGET}s) is used up" >&2
    dwell_status=2
  else
    bounded "$dwell_limit" smoke zip-stayup "$app" --dwell "$DWELL_SECONDS" || dwell_status=$?
    if [[ "$dwell_status" -eq 124 ]]; then
      echo "TIMEOUT: the stay-up section did not finish within ${dwell_limit}s" >&2
      dwell_status=2
    fi
  fi
  echo "::endgroup::"
fi

echo "::group::Windowed run from a mounted disk image under $volumes_root"
volume_status=0
# Every step checks itself. Exit 2 means the image could not be built, mounted
# or verified, or the section timed out (the app never ran or never finished);
# exit 1 means the app ran from the mount and failed.
volumes_section() {
  local volname="CloudChromiumSmoke$$" mount
  mount="$volumes_root/$volname"
  echo "$mount" > "$work/mount-point"
  echo "dmg $mount" >> "$ledger"
  mkdir "$work/image-source" || return 2
  ditto "$app" "$work/image-source/CloudChromium.app" || return 2
  hdiutil create -quiet -volname "$volname" -srcfolder "$work/image-source" -format UDZO -ov "$work/test.dmg" || return 2
  hdiutil attach -quiet -nobrowse -readonly "$work/test.dmg" || return 2
  test -d "$mount/CloudChromium.app" || { echo "FAIL: the disk image did not mount at $mount" >&2; return 2; }
  verify_app "$mount/CloudChromium.app" || return 2
  spellings volumes "$mount/CloudChromium.app"
  smoke volumes "$mount/CloudChromium.app" --dwell "$DWELL_SECONDS" --extra-arg=--enable-sandbox-logging || { save_sandbox_denials volumes; return 1; }
}
volumes_limit="$(section_limit "$VOLUMES_TIMEOUT")"
if [[ "$volumes_limit" -le 0 ]]; then
  echo "SKIPPED: the /Volumes section, the informational time budget (${INFO_BUDGET}s) is used up" >&2
  volume_status=2
else
  bounded "$volumes_limit" volumes_section || volume_status=$?
  if [[ "$volume_status" -eq 124 ]]; then
    echo "TIMEOUT: the /Volumes section did not finish within ${volumes_limit}s" >&2
    volume_status=2
  fi
fi
if [[ -f "$work/mount-point" ]]; then mount_point="$(cat "$work/mount-point")"; fi
detach
echo "::endgroup::"

echo "::group::Windowed run from an emulated App Translocation mount"
translocation_status=0
# Same exit codes as the /Volumes section: 2 = could not set up (no root, mount
# refused, image missing), 1 = the app ran from the mount and failed.
translocation_section() {
  local base mnt src
  base="${TRANSLOCATION_ROOT:-$(getconf DARWIN_USER_TEMP_DIR 2>/dev/null || echo "${TMPDIR:-/tmp}/")}"
  mnt="${base%/}/AppTranslocation/$(uuidgen)/d"
  src="$work/translocation-source"
  mkdir -p "$src" || return 2
  ditto "$app" "$src/CloudChromium.app" || return 2
  mkdir -p "$mnt" || return 2
  echo "$mnt" > "$work/translocation-mount-point"
  echo "nullfs $mnt" >> "$ledger"
  sudo -n mount_nullfs -o rdonly "$src" "$mnt" || { echo "FAIL: could not mount $src at $mnt (needs root)" >&2; return 2; }
  test -d "$mnt/CloudChromium.app" || { echo "FAIL: the translocation mount shows no app at $mnt" >&2; return 2; }
  verify_app "$mnt/CloudChromium.app" || return 2
  spellings translocated "$mnt/CloudChromium.app"
  smoke translocated "$mnt/CloudChromium.app" --dwell "$DWELL_SECONDS" --extra-arg=--enable-sandbox-logging || { save_sandbox_denials translocated; return 1; }
}
translocation_limit="$(section_limit "$TRANSLOCATION_TIMEOUT")"
if [[ "$translocation_limit" -le 0 ]]; then
  echo "SKIPPED: the translocation section, the informational time budget (${INFO_BUDGET}s) is used up" >&2
  translocation_status=2
else
  bounded "$translocation_limit" translocation_section || translocation_status=$?
  if [[ "$translocation_status" -eq 124 ]]; then
    echo "TIMEOUT: the translocation section did not finish within ${translocation_limit}s" >&2
    translocation_status=2
  fi
fi
if [[ -f "$work/translocation-mount-point" ]]; then translocation_mount="$(cat "$work/translocation-mount-point")"; fi
untranslocate
echo "::endgroup::"

if [[ "$volume_status" -ne 0 ]]; then
  if [[ "$volume_status" -eq 1 ]]; then
    title="/Volumes run: the app failed from a mounted disk image"
    message="The app ran from a disk image under $volumes_root and failed (v2026-12-17 crashed in the sandboxed Aperitif helper, base::apple::BundleFromPath). Crash reports, the browser log and the sandbox denials are saved under $reports. A browser change for this is in the tree but UNVERIFIED ON MAC until a run passes here."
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
if [[ "$dwell_status" -ne 0 ]]; then
  if [[ "$dwell_status" -eq 1 ]]; then
    title="Stay-up window: the unpacked app did not stay up for ${DWELL_SECONDS}s"
    message="The unpacked app rendered its page and then died or stopped answering inside the ${DWELL_SECONDS}s stay-up window (the v2026-12-17 failure was a GPU process that died repeatedly). Crash reports and the browser log are saved under $reports."
  else
    title="Stay-up window: the check did not finish"
    message="The stay-up run could not finish in time (status $dwell_status). See the step output above."
  fi
  message="$message Set DWELL_CHECK_BLOCKING=1 in infra/ci/test-macos-package.sh to make this fail the build; it has not been run on a Mac yet."
  if [[ "$DWELL_CHECK_BLOCKING" == 1 ]]; then
    echo "::error title=$title (blocking)::$message" >&2
    echo "FAIL: stay-up check is blocking: $title" >&2
    exit 1
  fi
  echo "::warning title=$title (not blocking)::$message"
  echo "NOT BLOCKING: $title. $message"
fi
if [[ "$translocation_status" -ne 0 ]]; then
  if [[ "$translocation_status" -eq 1 ]]; then
    title="Translocated run: the app failed from an App Translocation mount"
    message="The app ran from an emulated App Translocation mount (a nullfs mount under AppTranslocation) and failed. Crash reports, the browser log and the sandbox denials are saved under $reports. This is where a quarantined, ad-hoc signed app that was not moved to /Applications runs."
  else
    title="Translocated run: could not mount the emulated translocation"
    message="The emulated App Translocation mount could not be set up or finished in time (status $translocation_status; it needs root for mount_nullfs), so the app never ran from there. This is a runner problem, not an app crash. See the step output above."
  fi
  message="$message Set TRANSLOCATION_CHECK_BLOCKING=1 in infra/ci/test-macos-package.sh to make this fail the build."
  if [[ "$TRANSLOCATION_CHECK_BLOCKING" == 1 ]]; then
    echo "::error title=$title (blocking)::$message" >&2
    echo "FAIL: translocation check is blocking: $title" >&2
    exit 1
  fi
  echo "::warning title=$title (not blocking)::$message"
  echo "NOT BLOCKING: $title. $message"
fi
echo "macOS package check passed (unpacked app). /Volumes check: $([[ $volume_status -eq 0 ]] && echo passed || echo "failed, non-blocking"). Translocation check: $([[ $translocation_status -eq 0 ]] && echo passed || echo "failed, non-blocking"). Stay-up check: $([[ $dwell_status -eq 0 ]] && echo passed || echo "failed, non-blocking")"
