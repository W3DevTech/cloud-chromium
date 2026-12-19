#!/usr/bin/env bash
# The job step of .github/workflows/macos-build-resume.yml: decide whether to
# resume a failed macOS fork build from its checkpoint and dispatch the build.
# Kept in a script so infra/ci/test-macos-build-resume.sh runs this real code
# against a fake gh.
#
# Env: GH_TOKEN RUN_ID RUN_EVENT HEAD_SHA MAX_RESUMED_RUNS GITHUB_REPOSITORY
#      GITHUB_EVENT_NAME RUNNER_TEMP
#      RESUME_RETRY_SLEEP     base seconds between artifact lookup retries (5)
#      RESUME_SWEEP_SCRIPT    the guard-resume script (tests only)
set -euo pipefail
repo="$GITHUB_REPOSITORY"

# A dispatch carries only the run id; read and check the rest.
if [[ "$GITHUB_EVENT_NAME" == workflow_dispatch ]]; then
  [[ "$RUN_ID" =~ ^[0-9]+$ ]] || { echo "bad run id" >&2; exit 2; }
  gh api "repos/$repo/actions/runs/$RUN_ID" > "$RUNNER_TEMP/run.json"
  if ! jq -e --arg repo "$repo" '.status == "completed" and .conclusion == "failure" and
      .head_branch == "main" and (.path | startswith(".github/workflows/macos-fork-build.yml")) and
      .repository.full_name == $repo and .head_repository.full_name == $repo' \
      "$RUNNER_TEMP/run.json" >/dev/null; then
    echo "Run $RUN_ID is not a failed main macOS fork build; not resuming"
    exit 0
  fi
  RUN_EVENT="$(jq -r .event "$RUNNER_TEMP/run.json")"
  HEAD_SHA="$(jq -r .head_sha "$RUNNER_TEMP/run.json")"
fi

# The resumed run builds the current main, so resume only while main
# still has the same native inputs: the Chromium fork pin and the
# fingerprint of the chromium/ source folder. Commits that change neither do not
# matter. A commit from before the folder existed (the single-patch scheme) reads
# as "no-source-layout", which differs from any fingerprint: its run is not resumed.
native() {
  local a b
  a="$(gh api "repos/$repo/contents/deps/chromium?ref=$1" --jq .sha)" || return 1
  b="$("$(dirname "${BASH_SOURCE[0]}")/read-source-fingerprint.sh" "$repo" "$1")" || return 1
  [[ "$a" =~ ^[0-9a-f]{40}$ && ( "$b" =~ ^[0-9a-f]{64}$ || "$b" == no-source-layout ) ]] || return 1
  printf '%s %s' "$a" "$b"
}
# A failed lookup must not read as "unchanged": stop the job.
head_native="$(native "$HEAD_SHA")"
main_native="$(native main)"
if [[ "$head_native" != "$main_native" ]]; then
  echo "Main changed its native inputs since run $RUN_ID built $HEAD_SHA; not resuming"
  exit 0
fi

# A failed or malformed artifact lookup must not read as "no checkpoint":
# that would end the job green with nothing dispatched, and the sweep would
# treat the check as done. Fetch first (bounded retries), fail the job when
# the call fails or .artifacts is not an array, and only then look for the
# checkpoint.
artifacts_json="$RUNNER_TEMP/artifacts.json"
fetched=0
for attempt in 1 2 3 4; do
  if gh api "repos/$repo/actions/runs/$RUN_ID/artifacts?per_page=100" > "$artifacts_json" 2>"$RUNNER_TEMP/artifacts.err"; then
    fetched=1
    break
  fi
  echo "Artifact lookup for run $RUN_ID failed (attempt $attempt of 4): $(head -c 300 "$RUNNER_TEMP/artifacts.err")" >&2
  if (( attempt < 4 )); then sleep "$(( attempt * ${RESUME_RETRY_SLEEP:-5} ))"; fi
done
if [[ "$fetched" != 1 ]]; then
  echo "::error::Could not read the artifacts of run $RUN_ID; failing so the check is retried, not treated as 'no checkpoint'" >&2
  exit 1
fi
if ! jq -e '(type == "object") and (.artifacts | type == "array")' "$artifacts_json" >/dev/null 2>&1; then
  echo "::error::The artifact list of run $RUN_ID is malformed (.artifacts is not an array); failing" >&2
  exit 1
fi
if ! jq -e 'any(.artifacts[]; .name == "chromium-build-checkpoint-macos" and .expired == false)' "$artifacts_json" >/dev/null; then
  echo "Run $RUN_ID uploaded no checkpoint; not resuming"
  exit 0
fi

job_id="$(gh api "repos/$repo/actions/runs/$RUN_ID/jobs" --jq '.jobs[] | select(.name == "build") | .id')"
log="$RUNNER_TEMP/build.log"
# Newer gh refuses to print logs that contain terminal colour codes,
# so fetch the raw log with curl.
curl -fsSL --retry 3 -H "Authorization: Bearer $GH_TOKEN" \
  -H "Accept: application/vnd.github+json" \
  "https://api.github.com/repos/$repo/actions/jobs/$job_id/logs" -o "$log"
if ! grep -q 'CLOUD_CHROME_BUILD_INCOMPLETE: reason=job_deadline_checkpoint_reserve' "$log"; then
  echo "Run $RUN_ID failed for a reason other than its time budget; not resuming"
  grep -m5 -E 'CLOUD_CHROME_BUILD_INCOMPLETE|##\[error\]' "$log" || true
  exit 0
fi
if grep -qE 'Build Failure: [0-9]+ done, [1-9][0-9]* failed' "$log"; then
  echo "Run $RUN_ID had failing build steps; not resuming"
  exit 0
fi

# Bound the chain: count earlier dispatched builds of this commit.
resumed="$(gh api "repos/$repo/actions/workflows/macos-fork-build.yml/runs?branch=main&head_sha=$HEAD_SHA&event=workflow_dispatch&per_page=100" \
  --jq '.total_count')"
if (( resumed >= MAX_RESUMED_RUNS )); then
  echo "Already $resumed dispatched macOS builds of $HEAD_SHA; not resuming again"
  exit 0
fi

# Push and scheduled builds verify the app only; keep that for the
# resumed run. A dispatched run keeps the mode it was started with.
build_only=true
if [[ "$RUN_EVENT" == workflow_dispatch ]] && grep -qE 'CLOUD_CHROME_BUILD_ONLY: 0$' "$log"; then
  build_only=false
fi

# Last check, serialized by the concurrency group: no later main build
# exists, so nothing resumed from this run or superseded it. Exit 1
# means no, anything else (an API failure) fails the job.
rc=0
GITHUB_REPOSITORY="$repo" python3 -I "${RESUME_SWEEP_SCRIPT:-infra/ci/sweep-rerun-unacquired.py}" guard-resume "$RUN_ID" || rc=$?
if [[ "$rc" == 1 ]]; then exit 0; fi
if [[ "$rc" != 0 ]]; then exit "$rc"; fi

dispatched_before="$(gh api "repos/$repo/actions/workflows/macos-fork-build.yml/runs?branch=main&event=workflow_dispatch&per_page=1" --jq '.total_count')"
gh workflow run macos-fork-build.yml --repo "$repo" --ref main \
  -f checkpoint_run_id="$RUN_ID" -f build_only="$build_only"
# Do not finish before the new run is listed, so the next resume
# decision (the other trigger) sees it.
for _ in $(seq 1 24); do
  now="$(gh api "repos/$repo/actions/workflows/macos-fork-build.yml/runs?branch=main&event=workflow_dispatch&per_page=1" --jq '.total_count' || echo "$dispatched_before")"
  if [[ "$now" =~ ^[0-9]+$ ]] && (( now > dispatched_before )); then break; fi
  sleep 5
done
echo "Resumed from run $RUN_ID (build_only=$build_only, earlier dispatched runs: $resumed)"
