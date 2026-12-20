#!/usr/bin/env bash
# Informational packaged-app check for the unstamped zip a build just made.
# Run it as its own workflow step AFTER the package has been uploaded (never
# inside the build script, whose time budget it would eat). It cannot fail the
# job: any failure or timeout becomes a warning. The release job's stamp-macos
# step repeats the check on the shipped zip and blocks there.
#
# Two things keep it from hurting the job around it:
#  1. A time budget. A hosted runner kills a job at 360 minutes and marks it
#     failed, and continue-on-error cannot prevent that. The build step leaves
#     only a short reserve, and a successful build can end close to it. So this
#     script computes how much of the 360 minutes is left (from
#     CLOUD_CHROME_JOB_START_EPOCH, which the workflow records in its first
#     step), keeps back what the later steps need
#     (CLOUDCHROMIUM_AFTER_RESERVE_SECONDS), a start-up margin and its own
#     clean-up time, and SKIPS the check when less than CLOUDCHROMIUM_MIN_CHECK_SECONDS
#     remain. When it runs, its limit is never longer than what is left.
#  2. A process-group watchdog. At the limit the whole group of the checker is
#     stopped (TERM, then KILL after CLOUDCHROMIUM_KILL_GRACE_SECONDS), not only
#     its bash process. The checker's own handler stops the browser launcher
#     and unmounts what it mounted; if it had to be killed, this script
#     unmounts whatever the checker's ledger (<reports>/mounts.ledger) still
#     lists. Nothing is left running into the next workflow step.
#
# Usage: macos-package-check-informational.sh <zip> <report-dir> [timeout-seconds]
# Env:   CLOUDCHROMIUM_TEST_SCRIPT           overrides the checker (tests only)
#        CLOUD_CHROME_JOB_START_EPOCH        when the job started; unset means no budget guard (local runs)
#        CLOUDCHROMIUM_JOB_TIMEOUT_SECONDS   the runner's hard limit (default 21600 = 360 minutes)
#        CLOUDCHROMIUM_AFTER_RESERVE_SECONDS what the steps after this one still need (default 600)
#        CLOUDCHROMIUM_MIN_CHECK_SECONDS     skip below this much usable time (default 900)
#        CLOUDCHROMIUM_KILL_GRACE_SECONDS    TERM to KILL delay at the limit (default 45)
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
zip="$1"; reports="$2"; limit="${3:-1200}"
checker="${CLOUDCHROMIUM_TEST_SCRIPT:-$here/test-macos-package.sh}"
job_timeout="${CLOUDCHROMIUM_JOB_TIMEOUT_SECONDS:-21600}"
after_reserve="${CLOUDCHROMIUM_AFTER_RESERVE_SECONDS:-600}"
min_check="${CLOUDCHROMIUM_MIN_CHECK_SECONDS:-900}"
grace="${CLOUDCHROMIUM_KILL_GRACE_SECONDS:-45}"
start_margin=300   # the epoch is recorded a little after the runner started the job
cleanup_reserve=240

# The step also runs after a failed build (it is not skipped by an earlier failure).
# No zip means nothing was built: there is nothing to check, and no time to spend.
if [[ ! -s "$zip" ]]; then
  echo "SKIPPED: packaged macOS app check, $zip does not exist (the build did not produce a package)"
  exit 0
fi

if [[ -n "${CLOUD_CHROME_JOB_START_EPOCH:-}" ]]; then
  now="$(date +%s)"
  left=$(( CLOUD_CHROME_JOB_START_EPOCH + job_timeout - now - after_reserve - start_margin - cleanup_reserve ))
  if (( left < min_check )); then
    echo "::warning title=Packaged macOS app check skipped (job time budget)::only ${left}s of the ${job_timeout}s job limit are usable after keeping ${after_reserve}s for later steps (minimum ${min_check}s). The release job still tests the shipped zip."
    echo "SKIPPED: packaged macOS app check, not enough job time left (${left}s usable, ${min_check}s needed)"
    exit 0
  fi
  if (( left < limit )); then
    echo "Packaged macOS app check: limit lowered from ${limit}s to ${left}s (what is left of the job)"
    limit="$left"
  fi
else
  echo "NOTE: CLOUD_CHROME_JOB_START_EPOCH is not set; the job time budget is not checked"
fi

mkdir -p "$reports"
marker="$(mktemp -d)"
# Job control gives the checker and the watchdog a process group each. At the
# limit the watchdog TERMs the checker's whole group, gives its handler time to
# stop the browser and unmount, then KILLs whatever is still there.
set -m
CLOUDCHROMIUM_REQUIRE_RELEASE_STAMP=0 bash "$checker" "$zip" "$reports" &
pid=$!
(
  sleep "$limit"
  : > "$marker/timedout"
  kill -TERM -- "-$pid" 2>/dev/null
  sleep "$grace"
  kill -KILL -- "-$pid" 2>/dev/null
) </dev/null >/dev/null 2>&1 &
dog=$!
set +m

status=0
wait "$pid" || status=$?
if [[ -e "$marker/timedout" ]]; then
  echo "::warning title=Packaged macOS app check timed out::stopped after ${limit}s"
  echo "TIMEOUT: stopped after ${limit}s: the packaged macOS app check (whole process group)"
  # The watchdog may still be in its grace sleep; make sure nothing of the group is left.
  kill -KILL -- "-$pid" 2>/dev/null || true
elif [[ "$status" -eq 0 ]]; then
  echo "Packaged macOS app check passed"
else
  echo "::warning title=Packaged macOS app check failed::the zip did not pass infra/ci/test-macos-package.sh; the release job blocks on it. Reports are in $reports"
fi
# Stop the watchdog and its sleeps (its own group).
kill -TERM -- "-$dog" 2>/dev/null || true
kill "$dog" 2>/dev/null || true
wait "$dog" 2>/dev/null || true

# Unmount what a killed checker left behind (hdiutil volumes and the nullfs
# emulation of App Translocation). Bounded, best effort, never fails.
limited() { # <seconds> <command...>: kill the command's group after the deadline
  local secs="$1" cmd_pid watcher rc=0
  shift
  set -m
  "$@" </dev/null >/dev/null 2>&1 &
  cmd_pid=$!
  ( sleep "$secs"; kill -KILL -- "-$cmd_pid" 2>/dev/null ) </dev/null >/dev/null 2>&1 &
  watcher=$!
  set +m
  wait "$cmd_pid" || rc=$?
  kill -TERM -- "-$watcher" 2>/dev/null || true
  kill "$watcher" 2>/dev/null || true
  wait "$watcher" 2>/dev/null || true
  return "$rc"
}
ledger="$reports/mounts.ledger"
if [[ -s "$ledger" ]]; then
  echo "Unmounting what the packaged macOS app check left mounted (from $ledger)"
  while read -r kind path; do
    [[ -n "$path" ]] || continue
    case "$kind" in
      dmg)
        limited 30 hdiutil detach "$path" -quiet || limited 30 hdiutil detach "$path" -force -quiet \
          || echo "WARNING: could not detach $path" >&2 ;;
      nullfs)
        limited 30 sudo -n umount "$path" || limited 30 sudo -n umount -f "$path" \
          || echo "WARNING: could not unmount $path" >&2
        rmdir "$path" 2>/dev/null || true ;;
    esac
  done < "$ledger"
  rm -f "$ledger"
fi
rm -rf "$marker"
exit 0
