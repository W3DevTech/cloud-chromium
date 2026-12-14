#!/usr/bin/env bash
# Find a macOS development package that a trusted main-branch build already
# produced for one exact outer commit, so a release can publish it instead of
# rebuilding Chromium from scratch on a hosted macOS runner.
#
# A run qualifies when it built the canonical repository's main branch at the
# requested commit, its "Package the development app" step succeeded, and its
# chromium-arm64-development artifact has not expired. Its later steps (the
# native browser tests) may still have run out of time: the package is uploaded
# before them and does not depend on them.
#
# Usage: find-main-macos-package.sh <commit-sha>
# Prints the qualifying run ID (newest first), or nothing when there is none.
# Env:   GITHUB_REPOSITORY, GH_TOKEN; GITHUB_OUTPUT (optional, receives run_id=)
set -euo pipefail

sha="$1"
[[ "$sha" =~ ^[0-9a-f]{40}$ ]] || { echo "commit must be a full 40-character SHA: $sha" >&2; exit 2; }
repository="${GITHUB_REPOSITORY:?}"
[[ "$repository" == W3DevTech/cloud-chromium ]] || { echo 'package reuse is restricted to the canonical repository' >&2; exit 2; }

found=""
runs="$(gh api "repos/$repository/actions/workflows/macos-fork-build.yml/runs?branch=main&head_sha=$sha&status=completed&per_page=50" \
  | jq -r --arg repository "$repository" --arg sha "$sha" '
    .workflow_runs
    | map(select(.head_sha == $sha and .head_branch == "main" and
                 .repository.full_name == $repository and
                 .head_repository.full_name == $repository and
                 (.event == "push" or .event == "schedule" or .event == "workflow_dispatch")))
    | sort_by(.created_at) | reverse | .[].id')"

for run_id in $runs; do
  packaged="$(gh api "repos/$repository/actions/runs/$run_id/jobs" --jq '
    any(.jobs[]; .name == "build" and
        any(.steps[]; .name == "Package the development app" and .conclusion == "success"))')"
  [[ "$packaged" == true ]] || continue
  artifact="$(gh api "repos/$repository/actions/runs/$run_id/artifacts" --jq '
    any(.artifacts[]; .name == "chromium-arm64-development" and .expired == false)')"
  [[ "$artifact" == true ]] || continue
  found="$run_id"
  break
done

if [[ -n "$found" ]]; then
  echo "Main build run $found packaged macOS for $sha" >&2
else
  echo "No unexpired main macOS package for $sha; the release builds one" >&2
fi
echo "$found"
if [[ -n "${GITHUB_OUTPUT:-}" ]]; then
  printf 'run_id=%s\n' "$found" >> "$GITHUB_OUTPUT"
fi
