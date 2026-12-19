#!/usr/bin/env bash
# Runs the REAL infra/ci/macos-build-resume.sh against a fake gh (and curl).
#
#   bash infra/ci/test-macos-build-resume.sh
#
# The artifact lookup must never read a failed or malformed answer as "no
# checkpoint": failure, a non-array .artifacts, or garbage fail the job (and
# dispatch nothing); an absent or expired checkpoint ends green without a
# dispatch; a present one dispatches exactly once.
set -u
repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
script="$repo_root/infra/ci/macos-build-resume.sh"
t="$(mktemp -d)"
trap 'rm -rf "$t"' EXIT
mkdir "$t/bin"
fails=0

# ---- fake gh ---------------------------------------------------------------
cat > "$t/bin/gh" <<'FAKE'
#!/usr/bin/env bash
# Behaviour is chosen by FAKE_ART (artifacts) and FAKE_DIR (state files).
echo "gh $*" >> "$FAKE_DIR/calls"
sha40() { printf '%040d' "$1"; }
if [[ "$1" == workflow && "$2" == run ]]; then echo "$*" >> "$FAKE_DIR/dispatches"; exit 0; fi
[[ "$1" == api ]] || exit 64
path="$2"; shift 2
jq_filter=""
while [[ $# -gt 0 ]]; do [[ "$1" == --jq ]] && jq_filter="$2"; shift; done
emit() { if [[ -n "$jq_filter" ]]; then printf '%s' "$1" | jq -r "$jq_filter"; else printf '%s' "$1"; fi; }
case "$path" in
  repos/*/contents/deps/chromium*) emit "{\"sha\":\"$(sha40 1)\"}" ;;
  repos/*/contents/chromium/FINGERPRINT*)
    # The recorded fingerprint of the chromium/ folder. FAKE_OLD_HEAD: the run's commit is from the
    # single-patch scheme and has no such file; FAKE_FP_ERROR: the lookup itself fails.
    if [[ -n "${FAKE_FP_ERROR:-}" ]]; then echo "HTTP 502" >&2; exit 1; fi
    if [[ -n "${FAKE_OLD_HEAD:-}" && "$path" == *"ref=$(sha40 9)" ]]; then echo "gh: Not Found (HTTP 404)" >&2; exit 1; fi
    emit "{\"content\":\"$(printf '%064d\n' 2 | base64 | tr -d '\n')\"}" ;;
  repos/*/actions/runs/*/artifacts*)
    n=$(( $(cat "$FAKE_DIR/art_calls" 2>/dev/null || echo 0) + 1 )); echo "$n" > "$FAKE_DIR/art_calls"
    case "$FAKE_ART" in
      fail) echo "HTTP 502" >&2; exit 1 ;;
      flaky) if (( n <= 2 )); then echo "HTTP 502" >&2; exit 1; fi
             emit '{"artifacts":[{"name":"chromium-build-checkpoint-macos","expired":false}]}' ;;
      nonarray) emit '{"total_count":0,"artifacts":null}' ;;
      missing) emit '{"total_count":0}' ;;
      garbage) printf 'not json' ;;
      array_top) emit '[]' ;;
      absent) emit '{"total_count":1,"artifacts":[{"name":"something-else","expired":false}]}' ;;
      empty) emit '{"total_count":0,"artifacts":[]}' ;;
      expired) emit '{"total_count":1,"artifacts":[{"name":"chromium-build-checkpoint-macos","expired":true}]}' ;;
      present) emit '{"total_count":1,"artifacts":[{"name":"chromium-build-checkpoint-macos","expired":false}]}' ;;
    esac ;;
  repos/*/actions/runs/*/jobs*) emit '{"jobs":[{"name":"build","id":777}]}' ;;
  repos/*/actions/workflows/macos-fork-build.yml/runs*head_sha*) emit '{"total_count":0}' ;;
  repos/*/actions/workflows/macos-fork-build.yml/runs*)
    n=$(( $(cat "$FAKE_DIR/runs_calls" 2>/dev/null || echo 0) + 1 )); echo "$n" > "$FAKE_DIR/runs_calls"
    # the first read is "before the dispatch"; once a dispatch happened the count grows
    c=0; [[ -s "$FAKE_DIR/dispatches" ]] && c=1
    emit "{\"total_count\":$c}" ;;
  repos/*/actions/runs/*) emit '{"status":"completed","conclusion":"'"$([[ -n "${FAKE_RUN_BAD:-}" ]] && echo success || echo failure)"'","head_branch":"main","path":".github/workflows/macos-fork-build.yml","event":"push","head_sha":"'"$(sha40 9)"'","repository":{"full_name":"W3DevTech/cloud-chromium"},"head_repository":{"full_name":"W3DevTech/cloud-chromium"}}' ;;
  *) echo "fake gh: unexpected $path" >&2; exit 65 ;;
esac
FAKE
cat > "$t/bin/curl" <<'FAKE'
#!/usr/bin/env bash
out=""
while [[ $# -gt 0 ]]; do [[ "$1" == -o ]] && out="$2"; shift; done
printf '%s\n' "${FAKE_LOG:-CLOUD_CHROME_BUILD_INCOMPLETE: reason=job_deadline_checkpoint_reserve}" > "$out"
FAKE
cat > "$t/bin/sleep" <<'FAKE'
#!/usr/bin/env bash
echo "sleep $*" >> "$FAKE_DIR/sleeps"
FAKE
printf '#!/usr/bin/env bash\nexit "${FAKE_GUARD_RC:-0}"\n' > "$t/guard.sh"
chmod +x "$t/bin/"* "$t/guard.sh"

# case <name> <ART mode> <expected exit> <expected dispatches> <expected artifact calls|-> [VAR=value ...]
n=0
case_() {
  local name="$1" art="$2" want_rc="$3" want_disp="$4" want_calls="$5"
  shift 5
  n=$((n + 1))
  local d="$t/case$n"; mkdir -p "$d/tmp"; : > "$d/dispatches"
  local rc=0
  env -i PATH="$t/bin:/usr/bin:/bin" FAKE_DIR="$d" FAKE_ART="$art" RUNNER_TEMP="$d/tmp" GH_TOKEN=x \
    GITHUB_REPOSITORY=W3DevTech/cloud-chromium GITHUB_EVENT_NAME=workflow_run RUN_ID=4242 RUN_EVENT=push \
    HEAD_SHA="$(printf '%040d' 9)" MAX_RESUMED_RUNS=10 RESUME_SWEEP_SCRIPT="$t/guard.sh" "$@" \
    bash "$script" > "$d/out" 2>&1 || rc=$?
  # The guard stub is run as `python3 -I <script>`; give python3 a shim that execs it.
  local disp calls
  disp="$(wc -l < "$d/dispatches" 2>/dev/null | tr -d ' ')"; disp="${disp:-0}"
  calls="$(cat "$d/art_calls" 2>/dev/null || echo 0)"
  local ok=1
  [[ "$rc" == "$want_rc" ]] || ok=0
  [[ "$disp" == "$want_disp" ]] || ok=0
  [[ "$want_calls" == - || "$calls" == "$want_calls" ]] || ok=0
  if [[ $ok == 1 ]]; then echo "ok   $name"; else
    echo "FAIL $name: exit $rc (want $want_rc), dispatches $disp (want $want_disp), artifact calls $calls (want $want_calls)"
    sed 's/^/     | /' "$d/out" | tail -15; fails=$((fails + 1)); fi
}
# python3 shim: `python3 -I script args` runs the stub guard.
cat > "$t/bin/python3" <<'FAKE'
#!/usr/bin/env bash
shift; script="$1"; shift; exec "$script" "$@"
FAKE
chmod +x "$t/bin/python3"
# jq must be the real one
command -v jq >/dev/null || { echo "FAIL: jq is required"; exit 1; }

case_ "lookup fails every time: job fails, nothing dispatched, 4 tries" fail 1 0 4
case_ "lookup fails twice then works: resumes" flaky 0 1 3
case_ "artifacts is null: job fails" nonarray 1 0 1
case_ "artifacts missing: job fails" missing 1 0 1
case_ "garbage body: job fails" garbage 1 0 1
case_ "top level array: job fails" array_top 1 0 1
case_ "other artifact only: no checkpoint, green, no dispatch" absent 0 0 1
case_ "empty artifact list: no checkpoint, green" empty 0 0 1
case_ "expired checkpoint: green, no dispatch" expired 0 0 1
case_ "present checkpoint: dispatches once" present 0 1 1
case_ "present checkpoint, guard says no (1): no dispatch, green" present 0 0 1 FAKE_GUARD_RC=1
case_ "present checkpoint, guard fails (3): job fails" present 3 0 1 FAKE_GUARD_RC=3
case_ "present, job died for another reason: no dispatch" present 0 0 1 FAKE_LOG="some other failure"
case_ "present, failing build steps: no dispatch" present 0 0 1 'FAKE_LOG=CLOUD_CHROME_BUILD_INCOMPLETE: reason=job_deadline_checkpoint_reserve
Build Failure: 5 done, 2 failed'
case_ "run from the single-patch scheme (no chromium/FINGERPRINT at its commit): not resumed, green" present 0 0 0 FAKE_OLD_HEAD=1
case_ "fingerprint lookup fails: job fails, nothing dispatched" present 1 0 0 FAKE_FP_ERROR=1 READ_FINGERPRINT_SLEEP=0
case_ "dispatch event of a non-main run is declined before the lookup" present 0 0 0 GITHUB_EVENT_NAME=workflow_dispatch FAKE_RUN_BAD=1
# The retry sleeps are real calls to the (fake) sleep, never the system one.
d="$t/case1"; grep -q '^sleep 5$' "$d/sleeps" && grep -q '^sleep 10$' "$d/sleeps" && echo "ok   retries back off (5, 10, 15 s)" || { echo "FAIL retries back off"; fails=$((fails + 1)); }

[[ $fails == 0 ]] && echo "all macos-build-resume checks passed" || { echo "$fails macos-build-resume check(s) failed"; exit 1; }
