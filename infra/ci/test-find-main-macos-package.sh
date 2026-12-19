#!/usr/bin/env bash
# Runs the REAL infra/ci/find-main-macos-package.sh (and read-source-fingerprint.sh) against a
# fake gh: a main build is reused only when its commit has the same fork pin, the same
# fingerprint of the chromium/ source folder, and the same build recipe. A build from before
# the folder existed (the single-patch scheme, no chromium/FINGERPRINT) never matches, and a
# failed lookup never reads as a match.
#
#   bash infra/ci/test-find-main-macos-package.sh
set -u
repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
script="$repo_root/infra/ci/find-main-macos-package.sh"
command -v jq >/dev/null || { echo "FAIL: jq is required"; exit 1; }
t="$(mktemp -d)"
trap 'rm -rf "$t"' EXIT
mkdir "$t/bin"
fails=0
W="$(printf '%040d' 1)"   # the commit being released
A="$(printf '%040d' 2)"   # newest main build
B="$(printf '%040d' 3)"   # an older main build
FP_X="$(printf '%064d' 7)"
FP_Y="$(printf '%064d' 8)"

cat > "$t/bin/gh" <<'FAKE'
#!/usr/bin/env bash
# FAKE_DIR/fp-<sha>: the recorded chromium/FINGERPRINT of a commit (absent: 404; "error": HTTP 502).
# FAKE_DIR/recipe-<sha>: a marker mixed into the build recipe blobs of a commit.
[[ "$1" == api ]] || exit 64
path="$2"; shift 2
jq_filter=""
while [[ $# -gt 0 ]]; do [[ "$1" == --jq ]] && jq_filter="$2"; shift; done
emit() { if [[ -n "$jq_filter" ]]; then printf '%s' "$1" | jq -r "$jq_filter"; else printf '%s' "$1"; fi; }
ref="${path##*ref=}"
case "$path" in
  repos/*/contents/chromium/FINGERPRINT*)
    f="$FAKE_DIR/fp-$ref"
    if [[ ! -f "$f" ]]; then echo "gh: Not Found (HTTP 404)" >&2; exit 1; fi
    if [[ "$(cat "$f")" == error ]]; then echo "HTTP 502" >&2; exit 1; fi
    emit "{\"content\":\"$(cat "$f" | base64 | tr -d '\n')\"}" ;;
  repos/*/contents/*)
    file="${path#repos/*/contents/}"; file="${file%%\?*}"
    mark="$(cat "$FAKE_DIR/recipe-$ref" 2>/dev/null || true)"
    case "$file" in infra/ci/build-macos-fork.sh) ;; *) mark="" ;; esac
    emit "{\"sha\":\"$(printf '%s' "$file$mark" | sha1sum | cut -d' ' -f1)\"}" ;;
  repos/*/actions/workflows/macos-fork-build.yml/runs*)
    emit "$(cat "$FAKE_DIR/runs.json")" ;;
  repos/*/actions/runs/*/artifacts) emit '{"artifacts":[{"name":"chromium-arm64-development","expired":false}]}' ;;
  repos/*/actions/runs/*/jobs) emit '{"jobs":[{"name":"build","steps":[{"name":"Package the development app","conclusion":"success"}]}]}' ;;
  *) echo "fake gh: unexpected $path" >&2; exit 65 ;;
esac
FAKE
printf '#!/usr/bin/env bash\n:\n' > "$t/bin/sleep"
chmod +x "$t/bin/"*

run() { # name want_output sha-of-A-fp sha-of-B-fp [W-fp]
  local name="$1" want="$2" fpa="$3" fpb="$4" fpw="${5:-$FP_X}" d out rc=0
  n=$((${n:-0} + 1)); d="$t/case$n"; mkdir -p "$d"
  [[ "$fpw" == none ]] || printf '%s\n' "$fpw" > "$d/fp-$W"
  [[ "$fpa" == none ]] || printf '%s\n' "$fpa" > "$d/fp-$A"
  [[ "$fpb" == none ]] || printf '%s\n' "$fpb" > "$d/fp-$B"
  [[ -z "${RECIPE_A:-}" ]] || printf '%s' "$RECIPE_A" > "$d/recipe-$A"
  cat > "$d/runs.json" <<JSON
{"workflow_runs":[
 {"id":201,"head_sha":"$A","head_branch":"main","event":"push","created_at":"2026-12-18T10:00:00Z","repository":{"full_name":"W3DevTech/cloud-chromium"},"head_repository":{"full_name":"W3DevTech/cloud-chromium"}},
 {"id":101,"head_sha":"$B","head_branch":"main","event":"push","created_at":"2026-12-17T10:00:00Z","repository":{"full_name":"W3DevTech/cloud-chromium"},"head_repository":{"full_name":"W3DevTech/cloud-chromium"}}]}
JSON
  out="$(env -i PATH="$t/bin:/usr/bin:/bin" FAKE_DIR="$d" GH_TOKEN=x GITHUB_REPOSITORY=W3DevTech/cloud-chromium \
         READ_FINGERPRINT_SLEEP=0 bash "$script" "$W" 2>"$d/err")" || rc=$?
  if [[ "$rc" == "${WANT_RC:-0}" && "$out" == "$want" ]]; then echo "ok   $name"; else
    echo "FAIL $name: exit $rc, output '$out' (want exit ${WANT_RC:-0}, '$want')"; sed 's/^/     | /' "$d/err" | tail -8; fails=$((fails + 1)); fi
}
run "newest main build with the same fingerprint is reused" 201 "$FP_X" "$FP_X"
run "a different fingerprint is skipped, an older matching build is reused" 101 "$FP_Y" "$FP_X"
run "no build has the fingerprint: nothing is reused" "" "$FP_Y" "$FP_Y"
run "a build from the single-patch scheme (no chromium/FINGERPRINT) never matches" "" none none
run "the single-patch scheme build is skipped, an older matching build is reused" 101 none "$FP_X"
RECIPE_A="other recipe" run "same fingerprint but another build recipe is skipped" 101 "$FP_X" "$FP_X"
WANT_RC=1 run "a failed lookup for the released commit fails the step" "" "$FP_X" "$FP_X" error
run "a released commit without a source folder reuses nothing" "" "$FP_X" "$FP_X" none
run "two commits of the single-patch scheme never match each other" "" none none none
run "a failed lookup for one candidate skips it, never matches" 101 error "$FP_X"
[[ $fails == 0 ]] && echo "all find-main-macos-package checks passed" || { echo "$fails find-main-macos-package check(s) failed"; exit 1; }
