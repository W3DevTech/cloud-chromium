#!/usr/bin/env bash
# Local tests for the shipped-package checks.
#
#   bash infra/ci/test-package-smoke.sh            (from the repo root)
#
# Always runs: the launcher against a fake DevTools browser (good and bad
# behaviours), the glibc checker against stub ELF files, the Linux package's
# check of the cloudchromium program, and
# test-macos-package.sh against stubbed macOS tools (so the /Volumes switch and
# the failure paths are exercised on Linux).
#
# Also runs against a real Linux package when CLOUDCHROMIUM_TEST_PACKAGE points
# at a release archive (for example the v2026-12-17 linux-x86_64.tar.gz): a good
# package must pass, and a missing resource file, a non-starting binary, a
# process that never exits and a corrupted file must each fail.
set -uo pipefail
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
ci="$repo/infra/ci"
t="$(mktemp -d)"
trap 'rm -rf "$t"' EXIT
export TMPDIR="$t"  # failed launcher runs keep their profile; keep them inside the test directory
touch "$t/failed"
launch=(python3 -I "$ci/smoke-packaged-browser.py" --start-timeout 10 --step-timeout 10 --exit-timeout 5)

# run <name> <expected: pass|fail> <pattern or ""> <cmd...>
run() {
  local name="$1" expect="$2" pattern="$3"
  shift 3
  local out="$t/out.$$.$RANDOM" status=0
  "$@" >"$out" 2>&1 || status=$?
  local ok=1
  if [[ "$expect" == pass && $status -ne 0 ]]; then ok=0; fi
  if [[ "$expect" == fail && $status -eq 0 ]]; then ok=0; fi
  if [[ -n "$pattern" ]] && ! grep -qE -- "$pattern" "$out"; then ok=0; fi
  if [[ $ok -eq 1 ]]; then
    echo "ok   $name"
  else
    echo "FAIL $name (exit $status, expected $expect${pattern:+ matching /$pattern/})"
    sed 's/^/     | /' "$out" | tail -25
    echo >> "$t/failed"
  fi
}

# ---- 1. the launcher against a fake browser -------------------------------
fake_pkg() { # <dir>
  mkdir -p "$1"
  cp "$ci/fake-cdp-browser.py" "$1/CloudChromium"
  : > "$1/resources.pak"
}
fake() { # <name> <mode> <expect> <pattern> [launcher args]
  local name="$1" mode="$2" expect="$3" pattern="$4"
  shift 4
  local dir="$t/pkg-$name"
  fake_pkg "$dir"
  [[ "$mode" == nores ]] && { rm "$dir/resources.pak"; mode=needs-resources; }
  FAKE_MODE="$mode" run "launcher/$name" "$expect" "$pattern" \
    "${launch[@]}" --exe "$dir/CloudChromium" --root "$dir" --label "$name" \
    --report "$t/$name.json" --save-crashes "$t/crashes-$name" "$@"
}
fake good ok pass '"passed": true'
fake missing-resource nores fail 'exited with status 134 before DevTools'
fake has-resource needs-resources pass '"passed": true'
CLOUDCHROMIUM_UPDATE_SIGNING_KEY=secret GH_TOKEN=secret fake secrets-not-passed-to-browser ok pass '"passed": true'
fake not-starting nostart fail 'exited with status 3 before DevTools'
fake p3-profile-navy p3 pass '"passed": true'
fake generic-rgb-navy generic pass '"passed": true'
fake grey-page grey fail 'page background not rendered'
fake blank-page blank fail 'page background not rendered'
fake never-exits hang fail 'did not exit within 5s'
fake leftover-process orphan fail 'processes still running after quit'
fake gpu-crash gpucrash fail 'GPU process was started 2 times'
fake crash-report dump fail 'crash reports were created'
fake crash-in-log crashlog fail 'browser log reports crashes'
fake crash-in-default-dir homedump fail 'crash reports were created during the test: .*default-dir.dmp'
# Stay-up window: a browser that dies a moment after the page rendered must fail the run.
fake stays-up-dwell ok pass '"passed": true' --dwell 2
grep -q '"stayedUp": 2' "$t/stays-up-dwell.json" && echo "ok   launcher/dwell-recorded" || { echo "FAIL launcher/dwell-recorded"; echo >> "$t/failed"; }
FAKE_DIE_AFTER=2 fake dies-late-fails dies-late fail 'during the 6s stay-up window|exited with status 139' --dwell 6
# A watchdog stops the launcher with SIGTERM: that must be a failed run (not a traceback), the
# report must say so, and the browser and its helpers must not be left behind.
fake_pkg "$t/pkg-sigterm"
FAKE_MODE=ok "${launch[@]}" --exe "$t/pkg-sigterm/CloudChromium" --root "$t/pkg-sigterm" --label sigterm \
  --report "$t/sigterm.json" --dwell 60 >"$t/sigterm.out" 2>&1 &
launcher=$!
for _ in $(seq 1 100); do pgrep -f -- "$t/pkg-sigterm/CloudChromium" >/dev/null && break; sleep 0.1; done
sleep 3
kill -TERM "$launcher" 2>/dev/null
wait "$launcher" && status=0 || status=$?
if [[ $status -ne 0 ]] && grep -q 'interrupted by signal 15' "$t/sigterm.json" && ! pgrep -f -- "$t/pkg-sigterm/" >/dev/null; then
  echo "ok   launcher/sigterm-fails-the-run-and-stops-the-browser"
else echo "FAIL launcher/sigterm-fails-the-run-and-stops-the-browser (exit $status)"; tail -5 "$t/sigterm.out"; echo >> "$t/failed"; fi
fake reset-during-screenshot reset fail 'DevTools connection broke|DevTools websocket closed'
fake reset-during-quit closereset pass '"passed": true'
fake bad-exit-status exitcode fail 'exited with status 7'
# A crash that resets the DevTools sockets must still give a report, saved crash
# dumps and a clean process table, not a traceback.
[[ -s "$t/reset-during-screenshot.json" ]] && grep -q reset.dmp "$t/reset-during-screenshot.json" \
  && ls "$t/crashes-reset-during-screenshot" | grep -q 'reset-during-screenshot-reset.dmp' \
  && echo "ok   launcher/reset-crash-reports-and-saves" || { echo "FAIL launcher/reset-crash-reports-and-saves"; echo >> "$t/failed"; }
run "launcher/not-executable" fail 'not an executable' "${launch[@]}" --exe "$t/pkg-good/resources.pak" --root "$t/pkg-good"
[[ -s "$t/crashes-crash-report/crash-report-abc.dmp" ]] && echo "ok   launcher/saves-crash-reports" \
  || { echo "FAIL launcher/saves-crash-reports"; echo >> "$t/failed"; }
# No process may survive a failed run either.
if pgrep -f "$t/pkg-" >/dev/null; then echo "FAIL launcher/cleans-up-after-failures"; echo >> "$t/failed"; else echo "ok   launcher/cleans-up-after-failures"; fi

# ---- 2. glibc --------------------------------------------------------------
mkdir -p "$t/bin" "$t/glibc-ok" "$t/glibc-new" "$t/glibc-none"
cat > "$t/bin/readelf" <<'STUB'
#!/bin/sh
# Fake `readelf -W --dyn-syms FILE` and `readelf -W -V FILE`: the stub ELF files
# list their imports ("import SYM") and version needs ("need NAME").
if [ "$2" = "-V" ]; then
  echo "Version needs section '.gnu.version_r' contains 1 entry:"
  sed -n 's/^need //p' "${3}" | while read -r v; do echo "  0x0010:   Name: $v  Flags: none  Version: 5"; done
  exit 0
fi
echo "Symbol table '.dynsym' contains 3 entries:"
echo "   Num:    Value          Size Type    Bind   Vis      Ndx Name"
sed -n 's/^import //p' "${3}" | while read -r sym; do
  echo "     1: 0000000000000000     0 FUNC    GLOBAL DEFAULT  UND $sym"
done
STUB
chmod +x "$t/bin/readelf"
stub_elf() { printf '\177ELF\nimport memcpy@GLIBC_2.14 (2)\nimport %s\n' "$2" > "$1"; }
stub_elf "$t/glibc-ok/browser" 'fcntl64@GLIBC_2.25 (3)'
stub_elf "$t/glibc-ok/libhelper.so" 'strlen@GLIBC_2.2.5 (4)'
echo text > "$t/glibc-ok/readme.txt"
stub_elf "$t/glibc-new/browser" 'fcntl64@GLIBC_2.25 (3)'
stub_elf "$t/glibc-new/libnew.so" 'pidfd_open@GLIBC_2.39 (5)'
printf '\177ELF\n' > "$t/glibc-none/empty"
mkdir -p "$t/glibc-relr"
printf '\177ELF\nimport memcpy@GLIBC_2.14 (2)\nneed GLIBC_2.14\nneed GLIBC_ABI_DT_RELR\n' > "$t/glibc-relr/browser"
PATH="$t/bin:$PATH" run "glibc/at-the-limit-passes" pass 'Highest GLIBC version needed: 2.25 ' \
  python3 -I "$ci/check-linux-glibc.py" "$t/glibc-ok" --write "$t/glibc.out"
[[ "$(cat "$t/glibc.out" 2>/dev/null)" == 2.25 ]] && echo "ok   glibc/writes-version" || { echo "FAIL glibc/writes-version"; echo >> "$t/failed"; }
PATH="$t/bin:$PATH" run "glibc/above-the-limit-fails" fail 'too new: libnew.so needs GLIBC_2.39' \
  python3 -I "$ci/check-linux-glibc.py" "$t/glibc-new"
PATH="$t/bin:$PATH" run "glibc/lowered-limit-fails" fail 'above the supported limit GLIBC_2.24' \
  python3 -I "$ci/check-linux-glibc.py" "$t/glibc-ok" --limit 2.24
PATH="$t/bin:$PATH" run "glibc/no-glibc-symbols-is-not-a-pass" fail 'refusing to treat the scan as a pass' \
  python3 -I "$ci/check-linux-glibc.py" "$t/glibc-none"
PATH="$t/bin:$PATH" run "glibc/relr-marker-needs-2.36" fail 'too new: browser needs GLIBC_2.36' \
  python3 -I "$ci/check-linux-glibc.py" "$t/glibc-relr" --limit 2.34
if command -v gcc >/dev/null && echo 'int main(void){return 0;}' > "$t/relr.c" && mkdir -p "$t/glibc-real" \
   && gcc "$t/relr.c" -o "$t/glibc-real/relr" -Wl,-z,pack-relative-relocs 2>/dev/null; then
  run "glibc/real-binary-with-relr-fails" fail 'needs GLIBC_2.36' python3 -I "$ci/check-linux-glibc.py" "$t/glibc-real" --limit 2.34
fi
run "glibc/no-elf-fails" fail 'no ELF files' python3 -I "$ci/check-linux-glibc.py" "$t/pkg-good" --limit 2.25 2>/dev/null
[[ "$(cat "$ci/linux-glibc-limit.txt")" == 2.25 ]] && echo "ok   glibc/committed-limit-is-2.25" || { echo "FAIL glibc/committed-limit"; echo >> "$t/failed"; }

# ---- 3. the macOS script, with stubbed macOS tools ---------------------------
stubs="$t/macstubs"
mkdir -p "$stubs"
cat > "$stubs/ditto" <<'STUB'
#!/bin/sh
if [ "$1" = "-x" ]; then unzip -q "$3" -d "$4"; else cp -a "$1" "$2"; fi
STUB
cat > "$stubs/codesign" <<'STUB'
#!/bin/sh
[ -z "$STUB_CODESIGN_FAIL" ] || { echo "codesign: invalid signature" >&2; exit 1; }
if [ -n "$STUB_CODESIGN_FAIL_UNDER" ]; then case "$*" in *"$STUB_CODESIGN_FAIL_UNDER"*) echo "codesign: invalid signature on mounted copy" >&2; exit 1;; esac; fi
STUB
cat > "$stubs/hdiutil" <<'STUB'
#!/bin/sh
# create -volname V -srcfolder S ... image; attach ... image; detach MOUNT
# hang: sleep, recording the sleep's pid so the test can prove it was killed.
hang() { sleep 300 & echo $! >> "$STUB_HUNG_FILE"; wait; }
case "$1" in
  create) [ -z "$STUB_CREATE_HANG" ] || hang
          while [ $# -gt 0 ]; do case "$1" in -volname) v="$2";; -srcfolder) s="$2";; esac; shift; done
          echo "$v" > "$STUB_DIR/volname"; rm -rf "$STUB_DIR/image"; cp -a "$s" "$STUB_DIR/image";;
  attach) [ -z "$STUB_ATTACH_FAIL" ] || { echo "hdiutil: attach failed" >&2; exit 1; }
          mkdir -p "$VOLUMES_ROOT"; cp -a "$STUB_DIR/image" "$VOLUMES_ROOT/$(cat "$STUB_DIR/volname")";;
  detach) [ -z "$STUB_DETACH_HANG" ] || { [ "$3" = -force ] || hang; }
          rm -rf "$2"; echo detached >> "$STUB_DIR/detach.log";;
esac
STUB
cat > "$stubs/sudo" <<'STUB'
#!/bin/sh
[ -z "$STUB_NO_SUDO" ] || { echo "sudo: a password is required" >&2; exit 1; }
[ "$1" != -n ] || shift
exec "$@"
STUB
cat > "$stubs/mount_nullfs" <<'STUB'
#!/bin/sh
# mount_nullfs -o rdonly SOURCE MOUNTPOINT : the mount point shows a copy of the source folder
[ -z "$STUB_NULLFS_FAIL" ] || { echo "mount_nullfs: Operation not permitted" >&2; exit 1; }
[ "$1" != -o ] || shift 2
cp -a "$1/." "$2/"
STUB
cat > "$stubs/umount" <<'STUB'
#!/bin/sh
[ "$1" != -f ] || shift
rm -rf "$1"/* "$1"/.[!.]* 2>/dev/null
echo "$1" >> "$STUB_DIR/umount.log"
STUB
printf '#!/bin/sh\necho 0A1B2C3D-0000-4000-8000-%s\n' '000000000000' > "$stubs/uuidgen"
printf '#!/bin/sh\necho "2026-12-20 Sandbox: (CloudChromium Helper) deny(1) file-read-data /Volumes/stub"\n' > "$stubs/log"
chmod +x "$stubs"/*
export STUB_HUNG_FILE="$t/hung.pids"   # survives the per-case stub-state reset
mkdir -p "$t/zipsrc/CloudChromium.app/Contents/MacOS" "$t/zipsrc/CloudChromium.app/Contents/Resources" "$t/Volumes" "$t/DiagnosticReports"
printf '#!/bin/sh\nFAKE_SELF="$0" exec python3 "%s" "$@"\n' "$ci/fake-cdp-browser.py" > "$t/zipsrc/CloudChromium.app/Contents/MacOS/CloudChromium"
chmod +x "$t/zipsrc/CloudChromium.app/Contents/MacOS/CloudChromium"
echo '{"tag":"v2026-12-18"}' > "$t/zipsrc/CloudChromium.app/Contents/Resources/cloudchromium-release.json"
(cd "$t/zipsrc" && zip -qr "$t/CloudChromium-macOS-arm64.zip" CloudChromium.app)
mac() { # <name> <expect> <pattern> <mode> [env assignments...]
  local name="$1" expect="$2" pattern="$3" mode="$4"
  shift 4
  rm -rf "$t/mac-reports-$name" "$t/stub-state" "$t/Volumes"/* "$t/Trans"
  mkdir -p "$t/stub-state" "$t/Trans"
  (
    export PATH="$stubs:$PATH" STUB_DIR="$t/stub-state" VOLUMES_ROOT="$t/Volumes" FAKE_VOLUME_ROOT="$t/Volumes" \
      FAKE_CRASH_DIR="$t/DiagnosticReports" CLOUDCHROMIUM_CRASH_REPORT_DIRS="$t/DiagnosticReports" FAKE_MODE="$mode" \
      TRANSLOCATION_ROOT="$t/Trans" FAKE_TRANSLOCATION_ROOT="$t/Trans" CLOUDCHROMIUM_DWELL_SECONDS=1
    [[ $# -eq 0 ]] || export "$@"
    run "macos/$name" "$expect" "$pattern" \
      bash "$ci/test-macos-package.sh" "$t/CloudChromium-macOS-arm64.zip" "$t/mac-reports-$name"
  )
}
mac good pass 'macOS package check passed .*/Volumes check: passed' ok
mac volumes-crash-not-blocking pass 'NOT BLOCKING: /Volumes run: the app failed from a mounted disk image' volume-abort
ls "$t/mac-reports-volumes-crash-not-blocking/crashes" 2>/dev/null | grep -q 'volumes-CloudChromium-.*\.ips' \
  && echo "ok   macos/volumes-crash-reports-saved" || { echo "FAIL macos/volumes-crash-reports-saved"; echo >> "$t/failed"; }
[[ ! -e "$t/Volumes/$(cat "$t/stub-state/volname" 2>/dev/null)" ]] && echo "ok   macos/image-detached" \
  || { echo "FAIL macos/image-detached"; echo >> "$t/failed"; }
mac volumes-crash-blocking fail 'FAIL: /Volumes check is blocking' volume-abort CLOUDCHROMIUM_VOLUMES_CHECK_BLOCKING=1
rm -f "$t/zipsrc/CloudChromium.app/Contents/Resources/cloudchromium-release.json"
(cd "$t/zipsrc" && rm -f "$t/CloudChromium-unstamped.zip" && zip -qr "$t/CloudChromium-unstamped.zip" CloudChromium.app)
( export PATH="$stubs:$PATH" FAKE_MODE=ok CLOUDCHROMIUM_CRASH_REPORT_DIRS="$t/DiagnosticReports" VOLUMES_ROOT="$t/Volumes" STUB_DIR="$t/stub-state"
  run "macos/unstamped-zip-fails" fail 'no release identity' bash "$ci/test-macos-package.sh" "$t/CloudChromium-unstamped.zip" "$t/mac-reports-unstamped"
  CLOUDCHROMIUM_REQUIRE_RELEASE_STAMP=0 run "macos/unstamped-zip-allowed-in-build-job" pass 'macOS package check passed' \
    bash "$ci/test-macos-package.sh" "$t/CloudChromium-unstamped.zip" "$t/mac-reports-unstamped2" )
mac mount-failure-is-not-an-app-crash pass 'NOT BLOCKING: /Volumes run: could not mount or verify' ok STUB_ATTACH_FAIL=1
mac mount-failure-blocking fail 'could not mount or verify the disk image \(blocking\)' ok STUB_ATTACH_FAIL=1 CLOUDCHROMIUM_VOLUMES_CHECK_BLOCKING=1
mac bad-signature-on-mounted-copy-blocking fail 'could not mount or verify' ok "STUB_CODESIGN_FAIL_UNDER=$t/Volumes" CLOUDCHROMIUM_VOLUMES_CHECK_BLOCKING=1
# A hanging hdiutil must not hang the step: the section times out, counts as
# "could not run" (status 2), and only fails the build when blocking.
mac hanging-hdiutil-not-blocking pass 'NOT BLOCKING: /Volumes run: could not mount or verify' ok STUB_CREATE_HANG=1 CLOUDCHROMIUM_VOLUMES_TIMEOUT=4
mac hanging-hdiutil-blocking fail 'could not mount or verify the disk image \(blocking\)' ok STUB_CREATE_HANG=1 CLOUDCHROMIUM_VOLUMES_TIMEOUT=4 CLOUDCHROMIUM_VOLUMES_CHECK_BLOCKING=1
mac hanging-detach-is-bounded pass 'macOS package check passed .*/Volumes check: passed' ok STUB_DETACH_HANG=1 CLOUDCHROMIUM_DETACH_TIMEOUT=3
# Every sleep a hung stub started (pids recorded by the stub) must be dead: the
# whole process group was killed, not only the leader. Host-independent.
hung="$t/hung.pids"; alive=0 n=0
if [[ -s "$hung" ]]; then
  sleep 0.5
  while read -r p; do n=$((n + 1)); kill -0 "$p" 2>/dev/null && alive=$((alive + 1)); done < "$hung"
fi
if [[ $n -ge 3 && $alive == 0 ]]; then echo "ok   macos/hung-hdiutil-killed ($n hung sleeps, all dead)"
else echo "FAIL macos/hung-hdiutil-killed ($n recorded, $alive alive)"; echo >> "$t/failed"; fi
mac blank-page-always-fails fail 'page background not rendered' blank
mac bad-signature fail 'invalid signature' ok STUB_CODESIGN_FAIL=1

# The emulated App Translocation section (informational by default, like /Volumes).
mac translocated-crash-not-blocking pass 'NOT BLOCKING: Translocated run: the app failed from an App Translocation mount' translocated-abort
mac translocated-crash-blocking fail 'FAIL: translocation check is blocking' translocated-abort CLOUDCHROMIUM_TRANSLOCATION_CHECK_BLOCKING=1
ls "$t/mac-reports-translocated-crash-blocking/crashes" 2>/dev/null | grep -q 'translocated-CloudChromium-.*\.ips' \
  && echo "ok   macos/translocated-crash-reports-saved" || { echo "FAIL macos/translocated-crash-reports-saved"; echo >> "$t/failed"; }
[[ -s "$t/mac-reports-translocated-crash-blocking/sandbox-denials-translocated.txt" && -s "$t/mac-reports-translocated-crash-blocking/path-spellings-translocated.json" ]] \
  && echo "ok   macos/translocated-sandbox-denials-and-spellings-saved" || { echo "FAIL macos/translocated-sandbox-denials-and-spellings-saved"; echo >> "$t/failed"; }
[[ -s "$t/stub-state/umount.log" ]] && echo "ok   macos/translocation-unmounted" || { echo "FAIL macos/translocation-unmounted"; echo >> "$t/failed"; }
# No root, or a refused nullfs mount, is "could not run", never an app crash and never a pass.
mac no-root-is-not-an-app-crash pass 'NOT BLOCKING: Translocated run: could not mount the emulated translocation' ok STUB_NO_SUDO=1
mac nullfs-refused-blocking fail 'could not mount the emulated translocation \(blocking\)' ok STUB_NULLFS_FAIL=1 CLOUDCHROMIUM_TRANSLOCATION_CHECK_BLOCKING=1

# The step time budget. Informational sections share CLOUDCHROMIUM_INFO_BUDGET_SECONDS, so
# several hangs cannot add up to more than the budget (the release job's step has a
# fixed timeout and no continue-on-error).
mac info-budget-used-up-skips-sections pass 'SKIPPED: the translocation section, the informational time budget' ok CLOUDCHROMIUM_INFO_BUDGET_SECONDS=1
mac info-budget-skip-reported pass 'macOS package check passed .*/Volumes check: failed, non-blocking\. Translocation check: failed, non-blocking\. Stay-up check: failed, non-blocking' ok CLOUDCHROMIUM_INFO_BUDGET_SECONDS=1
# Blocking unpacked run is bounded and a timeout fails (as a hang ran into the step timeout before).
mac unpacked-run-timeout-fails fail 'FAIL: the windowed run of the unpacked app failed \(status 124; 124 = timed out after 1s\)' ok CLOUDCHROMIUM_UNPACKED_RUN_TIMEOUT=1
# The timed-out launcher gets GRACE seconds to stop the browser and its helpers: none may be left.
sleep 1
if pgrep -f -- "$t/" >/dev/null; then echo "FAIL macos/unpacked-run-timeout-leaves-nothing-running"; pgrep -af -- "$t/" | cut -c1-200; echo >> "$t/failed"
else echo "ok   macos/unpacked-run-timeout-leaves-nothing-running"; fi
# Hanging disk image creation plus a small shared budget: the /Volumes section is cut to what is
# left of the budget and the translocation section is skipped; the whole script ends inside
# budget + the fixed parts, not at the sum of the per-section limits (here 100 + 100 + 100).
start_budget=$SECONDS
mac budget-bounds-hanging-sections pass 'TIMEOUT: the /Volumes section did not finish within ([0-9]|1[0-2])s' ok \
  STUB_CREATE_HANG=1 CLOUDCHROMIUM_VOLUMES_TIMEOUT=100 CLOUDCHROMIUM_TRANSLOCATION_TIMEOUT=100 CLOUDCHROMIUM_DWELL_TIMEOUT=100 \
  CLOUDCHROMIUM_INFO_BUDGET_SECONDS=12 CLOUDCHROMIUM_MIN_SECTION_SECONDS=3
elapsed=$((SECONDS - start_budget))
if (( elapsed < 60 )); then echo "ok   macos/budget-total-time-bounded (${elapsed}s for 3 sections limited to 100s each)"
else echo "FAIL macos/budget-total-time-bounded (${elapsed}s)"; echo >> "$t/failed"; fi
mac good-reports-spellings pass 'Translocation check: passed' ok
[[ -s "$t/mac-reports-good-reports-spellings/path-spellings-volumes.json" ]] \
  && echo "ok   macos/spellings-saved-for-volumes" || { echo "FAIL macos/spellings-saved-for-volumes"; echo >> "$t/failed"; }
# A browser that dies a few seconds after its page rendered: the blocking unpacked run (no stay-up
# window, exactly what the release job blocked on before) still passes, and only the informational
# stay-up section reports it. Blocking only when its switch is turned on.
mac dies-after-the-first-page pass 'NOT BLOCKING: Stay-up window: the unpacked app did not stay up' dies-late FAKE_DIE_AFTER=5 CLOUDCHROMIUM_DWELL_SECONDS=10
mac dies-after-the-first-page-blocking fail 'FAIL: stay-up check is blocking' dies-late FAKE_DIE_AFTER=5 CLOUDCHROMIUM_DWELL_SECONDS=10 CLOUDCHROMIUM_DWELL_CHECK_BLOCKING=1
mac stay-up-passes pass 'Stay-up check: passed' ok CLOUDCHROMIUM_DWELL_SECONDS=2
ls "$t/mac-reports-stay-up-passes" | grep -q 'zip-stayup-report.json' && grep -q '"stayedUp": 2' "$t/mac-reports-stay-up-passes/zip-stayup-report.json" \
  && echo "ok   macos/stay-up-report-saved" || { echo "FAIL macos/stay-up-report-saved"; echo >> "$t/failed"; }
mac stay-up-off-skips-the-section pass 'Stay-up check: passed' ok CLOUDCHROMIUM_DWELL_SECONDS=0
[[ ! -e "$t/mac-reports-stay-up-off-skips-the-section/zip-stayup-report.json" ]] && echo "ok   macos/stay-up-off-has-no-extra-run" \
  || { echo "FAIL macos/stay-up-off-has-no-extra-run"; echo >> "$t/failed"; }

# The informational wrapper the build workflow runs after the build: it never fails.
printf '#!/bin/sh\nsleep 30\n' > "$t/slow-check.sh"; printf '#!/bin/sh\nexit 1\n' > "$t/failing-check.sh"
CLOUDCHROMIUM_TEST_SCRIPT="$t/slow-check.sh" run "macos/informational-timeout-never-fails" pass 'stopped after 2s' \
  bash "$ci/macos-package-check-informational.sh" "$t/CloudChromium-macOS-arm64.zip" "$t/info-reports" 2
CLOUDCHROMIUM_TEST_SCRIPT="$t/failing-check.sh" run "macos/informational-failure-never-fails" pass 'did not pass' \
  bash "$ci/macos-package-check-informational.sh" "$t/CloudChromium-macOS-arm64.zip" "$t/info-reports" 5

# Process group: a checker that starts background children (like the browser launcher and hdiutil do)
# must not leave them behind when the watchdog fires. The pids are recorded and must all be dead.
cat > "$t/group-check.sh" <<'CHECK'
#!/bin/bash
# $1 zip, $2 reports. Children in the checker's group, one that ignores TERM, one in its own group.
sleep 300 & echo $! >> "$GROUP_PIDS"
( trap '' TERM; sleep 300 ) & echo $! >> "$GROUP_PIDS"
set -m; sleep 300 & echo $! >> "$GROUP_PIDS"; set +m
sleep 300 & echo $! >> "$GROUP_PIDS"
wait
CHECK
export GROUP_PIDS="$t/group.pids"; : > "$GROUP_PIDS"
CLOUDCHROMIUM_TEST_SCRIPT="$t/group-check.sh" CLOUDCHROMIUM_KILL_GRACE_SECONDS=2 run "macos/informational-timeout-kills-the-process-group" pass 'stopped after 3s' \
  bash "$ci/macos-package-check-informational.sh" "$t/CloudChromium-macOS-arm64.zip" "$t/info-reports-group" 3
sleep 0.5
alive=0 n=0
while read -r p; do n=$((n + 1)); kill -0 "$p" 2>/dev/null && alive=$((alive + 1)); done < "$GROUP_PIDS"
# The child that made its own group (set -m) is the checker's own business (its handler stops
# those); the wrapper only guarantees the checker's group. Count that one separately.
if [[ $n -ge 4 && $alive -le 1 ]]; then echo "ok   macos/watchdog-killed-the-group ($n children, $alive alive: the own-group one)"
else echo "FAIL macos/watchdog-killed-the-group ($n recorded, $alive alive)"; echo >> "$t/failed"; fi
while read -r p; do kill -KILL "$p" 2>/dev/null; done < "$GROUP_PIDS"

# The real checker stopped by the watchdog: its handler stops the launcher and the browser, and
# the disk image and the translocation mount it made are unmounted (stub hdiutil detach logs).
(
  export PATH="$stubs:$PATH" STUB_DIR="$t/stub-state" VOLUMES_ROOT="$t/Volumes" FAKE_VOLUME_ROOT="$t/Volumes" \
    FAKE_CRASH_DIR="$t/DiagnosticReports" CLOUDCHROMIUM_CRASH_REPORT_DIRS="$t/DiagnosticReports" FAKE_MODE=ok \
    TRANSLOCATION_ROOT="$t/Trans" FAKE_TRANSLOCATION_ROOT="$t/Trans" CLOUDCHROMIUM_DWELL_SECONDS=300 \
    CLOUDCHROMIUM_KILL_GRACE_SECONDS=30
  rm -rf "$t/stub-state" "$t/Volumes"/* "$t/Trans"; mkdir -p "$t/stub-state" "$t/Trans"
  run "macos/real-checker-stopped-by-the-watchdog" pass 'stopped after 6s' \
    bash "$ci/macos-package-check-informational.sh" "$t/CloudChromium-macOS-arm64.zip" "$t/info-reports-real" 6
)
sleep 1
# Only this test's own processes count: every path they use is under $t (TMPDIR is $t).
if pgrep -f -- "$t/" >/dev/null; then
  echo "FAIL macos/real-checker-leaves-nothing-running"; pgrep -af -- "$t/" | cut -c1-200; echo >> "$t/failed"
else echo "ok   macos/real-checker-leaves-nothing-running"; fi

# Mounts: a checker that is killed hard (ignores TERM) leaves its ledger; the wrapper unmounts from it.
cat > "$t/mount-check.sh" <<'CHECK'
#!/bin/bash
mkdir -p "$STUB_DIR" "$VOLUMES_ROOT/Leftover" "$2"
echo "dmg $VOLUMES_ROOT/Leftover" > "$2/mounts.ledger"
trap '' TERM
while :; do sleep 1; done
CHECK
(
  export PATH="$stubs:$PATH" STUB_DIR="$t/stub-state2" VOLUMES_ROOT="$t/Volumes2"
  rm -rf "$t/stub-state2" "$t/Volumes2"
  CLOUDCHROMIUM_TEST_SCRIPT="$t/mount-check.sh" CLOUDCHROMIUM_KILL_GRACE_SECONDS=1 run "macos/killed-checker-mounts-are-unmounted" pass 'Unmounting what the packaged macOS app check left mounted' \
    bash "$ci/macos-package-check-informational.sh" "$t/CloudChromium-macOS-arm64.zip" "$t/info-reports-mount" 2
)
[[ ! -e "$t/Volumes2/Leftover" && -s "$t/stub-state2/detach.log" && ! -e "$t/info-reports-mount/mounts.ledger" ]] \
  && echo "ok   macos/killed-checker-leftover-image-detached" || { echo "FAIL macos/killed-checker-leftover-image-detached"; echo >> "$t/failed"; }

# The job time budget: a check that would run past the 360 minute job limit is skipped, not run.
printf '#!/bin/sh\ntouch "%s/budget-ran"\n' "$t" > "$t/budget-check.sh"
now="$(date +%s)"
rm -f "$t/budget-ran"
CLOUDCHROMIUM_TEST_SCRIPT="$t/budget-check.sh" CLOUD_CHROME_JOB_START_EPOCH=$((now - 21600 + 1000)) run "macos/budget-too-little-time-skips" pass 'SKIPPED: packaged macOS app check, not enough job time left' \
  bash "$ci/macos-package-check-informational.sh" "$t/CloudChromium-macOS-arm64.zip" "$t/info-reports-budget" 1800
[[ ! -e "$t/budget-ran" ]] && echo "ok   macos/budget-skip-did-not-run-the-check" || { echo "FAIL macos/budget-skip-did-not-run-the-check"; echo >> "$t/failed"; }
# a successful build that ended right at its 900 s reserve, plus the 600 s later steps need: skipped
CLOUDCHROMIUM_TEST_SCRIPT="$t/budget-check.sh" CLOUD_CHROME_JOB_START_EPOCH=$((now - 21600 + 900)) CLOUDCHROMIUM_AFTER_RESERVE_SECONDS=600 \
  run "macos/budget-build-ended-at-its-deadline-skips" pass 'SKIPPED: packaged macOS app check' \
  bash "$ci/macos-package-check-informational.sh" "$t/CloudChromium-macOS-arm64.zip" "$t/info-reports-budget" 1800
# a failing job keeps 3900 s for checkpoint steps: 1 hour left is not enough
CLOUDCHROMIUM_TEST_SCRIPT="$t/budget-check.sh" CLOUD_CHROME_JOB_START_EPOCH=$((now - 21600 + 3600 + 600)) CLOUDCHROMIUM_AFTER_RESERVE_SECONDS=3900 \
  run "macos/budget-failing-job-keeps-checkpoint-reserve" pass 'SKIPPED: packaged macOS app check' \
  bash "$ci/macos-package-check-informational.sh" "$t/CloudChromium-macOS-arm64.zip" "$t/info-reports-budget" 1800
[[ ! -e "$t/budget-ran" ]] && echo "ok   macos/budget-skips-did-not-run" || { echo "FAIL macos/budget-skips-did-not-run"; echo >> "$t/failed"; }
# a typical 5 hour build leaves plenty: the check runs
CLOUDCHROMIUM_TEST_SCRIPT="$t/budget-check.sh" CLOUD_CHROME_JOB_START_EPOCH=$((now - 18000)) run "macos/budget-typical-build-runs" pass 'Packaged macOS app check passed' \
  bash "$ci/macos-package-check-informational.sh" "$t/CloudChromium-macOS-arm64.zip" "$t/info-reports-budget" 1800
[[ -e "$t/budget-ran" ]] && echo "ok   macos/budget-typical-build-ran-the-check" || { echo "FAIL macos/budget-typical-build-ran-the-check"; echo >> "$t/failed"; }
# less time left than the limit: the limit is lowered to what is left (905 usable seconds here)
CLOUDCHROMIUM_TEST_SCRIPT="$t/budget-check.sh" CLOUD_CHROME_JOB_START_EPOCH=$((now - 21600 + 600 + 300 + 240 + 905)) run "macos/budget-lowers-the-limit" pass 'limit lowered from 1800s to (9[0-9][0-9]|1[0-9]{3})s' \
  bash "$ci/macos-package-check-informational.sh" "$t/CloudChromium-macOS-arm64.zip" "$t/info-reports-budget" 1800
# no zip: nothing to check, no time spent
run "macos/no-zip-skips" pass 'does not exist' bash "$ci/macos-package-check-informational.sh" "$t/missing.zip" "$t/info-reports-nozip" 1800

# ---- 4. the cloudchromium program a Linux package ships ----------------------
# A stand-in for the program: it says the tag of the release file beside it, as the real one does.
# It fails where it can see the release secrets, which the program that is checked must not.
echo on > "$t/machine-on"
echo off > "$t/machine-off"
export CLOUDCHROMIUM_MACHINE_SWITCH="$t/machine-on"
fake_program() { # <file>
  cat > "$1" <<'PROGRAM'
#!/bin/sh
[ -z "$CLOUDCHROMIUM_UPDATE_SIGNING_KEY$GH_TOKEN" ] || exit 9
sed -n 's/.*"tag":"\([^"]*\)".*/\1/p' "$(dirname "$0")/cloudchromium-release.json"
PROGRAM
  chmod +x "$1"
}
linux_pkg() { # <name> : a stamped package without a browser; these cases fail before it would open
  local dir="$t/lp-$1"
  mkdir -p "$dir"
  printf '#!/bin/sh\nexit 3\n' > "$dir/CloudChromium"; chmod +x "$dir/CloudChromium"
  printf '{"tag":"v2026-12-18","commit":"0","platform":"linux-x86_64"}\n' > "$dir/cloudchromium-release.json"
  fake_program "$dir/cloudchromium"
}
linux_check() { # <name> <expect> <pattern> [files listed in SHA256SUMS]
  local dir="$t/lp-$1"
  (cd "$dir" && sha256sum ${4:-CloudChromium cloudchromium} > SHA256SUMS)
  tar -czf "$dir.tar.gz" -C "$dir" .
  run "linux-program/$1" "$2" "$3" bash "$ci/check-linux-package.sh" "$dir.tar.gz" "$t/lp-reports-$1"
}
linux_pkg missing; rm "$t/lp-missing/cloudchromium"; linux_check missing fail 'no cloudchromium program' CloudChromium
linux_pkg unlisted; linux_check unlisted fail 'cloudchromium is not listed in SHA256SUMS' CloudChromium
linux_pkg broken; printf '#!/bin/sh\nexit 1\n' > "$t/lp-broken/cloudchromium"; linux_check broken fail 'cloudchromium does not run'
linux_pkg other-release; printf '#!/bin/sh\necho v2026-12-17\n' > "$t/lp-other-release/cloudchromium"
linux_check other-release fail 'says it is v2026-12-17, the package is v2026-12-18'
# A good program gets past these checks, to the glibc scan (which finds no ELF file in this fake).
linux_pkg accepted; linux_check accepted fail 'no ELF files found'
linux_pkg secrets
CLOUDCHROMIUM_UPDATE_SIGNING_KEY=a-key GH_TOKEN=a-token linux_check secrets fail 'no ELF files found'
# Before the security review the switch is off: a package with a program is refused, one without passes on.
export CLOUDCHROMIUM_MACHINE_SWITCH="$t/machine-off"
linux_pkg unreleased; linux_check unreleased fail 'not released yet'
linux_pkg without; rm "$t/lp-without/cloudchromium"; linux_check without fail 'no ELF files found' CloudChromium
export CLOUDCHROMIUM_MACHINE_SWITCH="$t/machine-on"

# ---- 5. a real Linux package -------------------------------------------------
if [[ -n "${CLOUDCHROMIUM_TEST_PACKAGE:-}" ]]; then
  src="$t/real-src"
  mkdir "$src"
  tar -xzf "$CLOUDCHROMIUM_TEST_PACKAGE" -C "$src"
  printf '{"tag":"v2026-12-18","commit":"0","platform":"linux-x86_64"}\n' > "$src/cloudchromium-release.json"
  # A package from before the program, or an artifact that never had it, gets a stand-in, as a release
  # gets the built one (publish-release-platform.sh).
  if [[ ! -e "$src/cloudchromium" ]]; then
    fake_program "$src/cloudchromium"
    (cd "$src" && sha256sum cloudchromium >> SHA256SUMS)
  fi
  gz() { tar -cf - -C "$1" . | gzip -1 > "$2"; }
  variant() { # <name> : hard-link copy of the package, to be changed by the caller
    rm -rf "$t/v-$1"
    cp -al "$src" "$t/v-$1"
  }
  resum() { (cd "$t/v-$1" && find . -type f ! -name SHA256SUMS ! -name SHA256SUMS.new ! -name cloudchromium-release.json -printf '%P\0' | sort -z | xargs -0 sha256sum > SHA256SUMS.new && mv SHA256SUMS.new SHA256SUMS); }
  check() { # <name> <expect> <pattern> [env]
    gz "$t/v-$1" "$t/v-$1.tar.gz"
    (
      [[ -z "${4:-}" ]] || export "$4"
      run "real/$1" "$2" "$3" bash "$ci/check-linux-package.sh" "$t/v-$1.tar.gz" "$t/real-reports-$1"
    )
  }
  variant good; check good pass 'Linux package check passed: glibc 2.25 needed'
  variant missing-resource; rm "$t/v-missing-resource/resources.pak"; resum missing-resource
  check missing-resource fail 'exited with status -?[0-9]+ before DevTools|DevTools was not ready|page target never appeared'
  variant not-starting; rm "$t/v-not-starting/CloudChromium"; printf '#!/bin/sh\nexit 3\n' > "$t/v-not-starting/CloudChromium"
  chmod +x "$t/v-not-starting/CloudChromium"; resum not-starting
  check not-starting fail 'exited with status 3 before DevTools'
  variant never-exits; mv "$t/v-never-exits/CloudChromium" "$t/v-never-exits/CloudChromium.real"
  printf '#!/bin/sh\ntrap "" TERM\n"$0.real" "$@"\nsleep 600\n' > "$t/v-never-exits/CloudChromium"
  chmod +x "$t/v-never-exits/CloudChromium"; resum never-exits
  check never-exits fail 'did not exit within 5s' 'CLOUDCHROMIUM_SMOKE_ARGS=--exit-timeout 5'
  variant corrupted; rm "$t/v-corrupted/icudtl.dat"; echo corrupt > "$t/v-corrupted/icudtl.dat"
  check corrupted fail 'files do not match SHA256SUMS'
  variant unstamped; rm "$t/v-unstamped/cloudchromium-release.json"
  check unstamped fail 'no release identity'
  # A real crash: SIGSEGV to a helper of the real browser mid-run. Chromium writes the
  # dump under the default user data directory (here the launcher's fresh HOME), not in
  # the profile, so only a scan of that directory finds it.
  gz "$src" "$t/v-crash.tar.gz"; mkdir "$t/v-crash"; tar -xzf "$t/v-crash.tar.gz" -C "$t/v-crash"
  python3 -I "$ci/smoke-packaged-browser.py" --exe "$t/v-crash/CloudChromium" --root "$t/v-crash" --xvfb --no-sandbox \
    --label crash --report "$t/real-crash.json" --save-crashes "$t/real-crash-saved" --crash-settle 3 \
    --exit-timeout 10 >"$t/real-crash.out" 2>&1 &
  launcher=$!
  for _ in $(seq 1 600); do
    victim="$(pgrep -f -- "$t/v-crash/CloudChromium .*StorageService" | head -1)"
    [[ -n "$victim" ]] && { kill -SEGV "$victim" 2>/dev/null; break; }
    sleep 0.1
  done
  wait "$launcher" && status=0 || status=$?
  if [[ $status -ne 0 ]] && python3 -I -c "import json,sys; r=json.load(open(sys.argv[1])); sys.exit(0 if r['crashReports'] else 1)" "$t/real-crash.json" \
     && ls "$t/real-crash-saved" | grep -q '\.dmp$'; then
    echo "ok   real/real-crash-dump-found-and-saved"
  else echo "FAIL real/real-crash-dump-found-and-saved (exit $status)"; tail -20 "$t/real-crash.out"; echo >> "$t/failed"; fi
  if pgrep -f "$t/" | xargs -r ps -o args= -p 2>/dev/null | grep -q "CloudChromium"; then
    echo "FAIL real/no-processes-left-behind"; echo >> "$t/failed"; else echo "ok   real/no-processes-left-behind"; fi
else
  echo "skip real-package tests (set CLOUDCHROMIUM_TEST_PACKAGE to a linux-x86_64.tar.gz)"
fi

failures="$(wc -l < "$t/failed")"
if [[ $failures -ne 0 ]]; then echo "$failures check(s) failed"; exit 1; fi
echo "package smoke tests: OK"
