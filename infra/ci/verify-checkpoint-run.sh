#!/usr/bin/env bash
set -euo pipefail
kind="$1"
run_id="$2"
[[ "$run_id" =~ ^[0-9]+$ ]] || { echo 'checkpoint run ID must be numeric' >&2; exit 2; }
[[ "$GITHUB_REPOSITORY" == W3DevTech/cloud-chromium ]] || { echo 'checkpoint restore is restricted to the canonical repository' >&2; exit 2; }
[[ "$GITHUB_REF" == refs/heads/main ]] || { echo 'checkpoint restore is restricted to main' >&2; exit 2; }
run_json="$(gh api "repos/$GITHUB_REPOSITORY/actions/runs/$run_id")"
jq -e --arg repository "$GITHUB_REPOSITORY" --arg kind "$kind" '
  .repository.full_name == $repository and
  .head_branch == "main" and
  .head_repository.full_name == $repository and
  .status == "completed" and
  .conclusion == "failure" and
  (((.path | split("@")[0] | endswith(".github/workflows/mac-linux-acceptance.yml")) and .event == "workflow_dispatch") or
   ($kind == "macos" and ((.path | split("@")[0] | endswith(".github/workflows/macos-fork-build.yml")) and (.event == "workflow_dispatch" or .event == "push" or .event == "schedule"))))
' <<<"$run_json" >/dev/null
artifact_name="chromium-build-checkpoint-$kind"
gh api "repos/$GITHUB_REPOSITORY/actions/runs/$run_id/artifacts" \
  | jq -e --arg name "$artifact_name" 'any(.artifacts[]; .name == $name and .expired == false)' >/dev/null
echo "Verified failed main workflow run $run_id contains $artifact_name"
if [[ -n "${GITHUB_OUTPUT:-}" ]]; then
  printf 'head_sha=%s\n' "$(jq -r .head_sha <<<"$run_json")" >> "$GITHUB_OUTPUT"
fi
