#!/usr/bin/env bash
# Find a macOS development package that a trusted main-branch build already
# produced from the same native inputs as one outer commit, so a release can
# publish it instead of rebuilding Chromium on a hosted macOS runner.
#
# The macOS package is built only from these files; a main build whose commit
# has the same blob for each of them produced the same app:
#   deps/chromium (the fork pin), the fingerprint of the whole chromium/ source
#   folder (chromium/FINGERPRINT), infra/ci/build-macos-fork.sh and
#   .github/workflows/macos-fork-build.yml.
# A main build from before the chromium/ folder existed (the single-patch scheme)
# has no source fingerprint and never matches.
# Main builds macOS only when one of them changes, so a release tag on a later
# commit that touched none of them still finds the earlier build's package.
#
# A run qualifies when it built the canonical repository's main branch, its
# "Package the development app" step succeeded, and its
# chromium-arm64-development artifact has not expired. Its later steps (the
# native browser tests) may still have run out of time: the package is uploaded
# before them and does not depend on them.
#
# Usage: find-main-macos-package.sh <commit-sha>
# Prints the newest qualifying run ID, or nothing when there is none.
# Env:   GITHUB_REPOSITORY, GH_TOKEN; GITHUB_OUTPUT (optional, receives run_id=)
set -euo pipefail

sha="$1"
[[ "$sha" =~ ^[0-9a-f]{40}$ ]] || { echo "commit must be a full 40-character SHA: $sha" >&2; exit 2; }
repository="${GITHUB_REPOSITORY:?}"
[[ "$repository" == W3DevTech/cloud-chromium ]] || { echo 'package reuse is restricted to the canonical repository' >&2; exit 2; }

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# source-layout.py produces the branding edits and the apply order, so it decides the built tree too.
native_inputs=(deps/chromium infra/ci/build-macos-fork.sh .github/workflows/macos-fork-build.yml scripts/chromium/source-layout.py)
declare -A fingerprints=()
blob() {
  local attempt value
  for attempt in 1 2 3; do
    if value="$(gh api "repos/$repository/contents/$2?ref=$1" --jq .sha 2>/dev/null)" &&
       [[ "$value" =~ ^[0-9a-f]{40}$ ]]; then
      printf '%s' "$value"
      return 0
    fi
    sleep $((attempt * 5))
  done
  echo "could not read $2 at $1" >&2
  return 1
}
# Fails rather than returning a partial fingerprint, so an API error can only
# make a run not match, never match.
fingerprint() {
  local commit="$1" out="" path value
  if [[ -z "${fingerprints[$commit]:-}" ]]; then
    for path in "${native_inputs[@]}"; do
      value="$(blob "$commit" "$path")" || return 1
      out+="$value "
    done
    value="$("$here/read-source-fingerprint.sh" "$repository" "$commit")" || return 1
    out+="source:$value "
    fingerprints[$commit]="$out"
  fi
  printf '%s' "${fingerprints[$commit]}"
}
wanted="$(fingerprint "$sha")" || { echo "cannot fingerprint $sha" >&2; exit 1; }
# Two commits from before the chromium/ folder (the single-patch scheme) must not match each
# other either: this scheme has no source fingerprint to compare.
[[ "$wanted" != *no-source-layout* ]] || { echo "$sha has no chromium/ source folder; no package is reused" >&2; wanted=""; }

found=""
candidates="$(gh api "repos/$repository/actions/workflows/macos-fork-build.yml/runs?branch=main&status=completed&per_page=100" \
  | jq -r --arg repository "$repository" '
    .workflow_runs
    | map(select(.head_branch == "main" and
                 .repository.full_name == $repository and
                 .head_repository.full_name == $repository and
                 (.event == "push" or .event == "schedule" or .event == "workflow_dispatch")))
    | sort_by(.created_at) | reverse | .[] | "\(.id) \(.head_sha)"')"

while read -r run_id run_sha; do
  [[ -n "$run_id" ]] || continue
  artifact="$(gh api "repos/$repository/actions/runs/$run_id/artifacts" --jq '
    any(.artifacts[]; .name == "chromium-arm64-development" and .expired == false)')"
  [[ "$artifact" == true ]] || continue
  packaged="$(gh api "repos/$repository/actions/runs/$run_id/jobs" --jq '
    any(.jobs[]; .name == "build" and
        any(.steps[]; .name == "Package the development app" and .conclusion == "success"))')"
  [[ "$packaged" == true ]] || continue
  candidate="$(fingerprint "$run_sha")" || continue
  [[ -n "$wanted" && "$candidate" != *no-source-layout* && "$candidate" == "$wanted" ]] || continue
  found="$run_id"
  echo "Main build run $found at $run_sha packaged macOS from the same native inputs as $sha" >&2
  break
done <<<"$candidates"

[[ -n "$found" ]] || echo "No unexpired main macOS package matches $sha; the release builds one" >&2
echo "$found"
if [[ -n "${GITHUB_OUTPUT:-}" ]]; then
  printf 'run_id=%s\n' "$found" >> "$GITHUB_OUTPUT"
fi
