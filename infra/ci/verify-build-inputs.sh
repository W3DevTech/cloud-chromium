#!/usr/bin/env bash
# Verify a previous public main run before accepting its artifact for this checkout.
set -euo pipefail
platform="$1"
run_id="$2"
[[ "$run_id" =~ ^[0-9]+$ ]]
api="repos/$GITHUB_REPOSITORY/actions/runs/$run_id"
case "$platform" in
  mac) workflow=".github/workflows/macos-fork-build.yml"; job=build ;;
  linux) workflow=".github/workflows/mac-linux-acceptance.yml"; job=linux ;;
  *) exit 2 ;;
esac
run=$(gh api "$api")
revision=$(jq -er --arg path "$workflow" 'select(.head_branch == "main" and .path == $path and .event == "workflow_dispatch") | .head_sha' <<<"$run")
gh api "$api/jobs?per_page=100" --jq '.jobs[] | select(.conclusion == "success") | .name' | grep -Fx "$job"
git fetch --depth 1 --no-tags origin "$revision"
git diff --exit-code --quiet "$revision" HEAD -- .gitmodules deps/chromium scripts/chromium/macos-source.patch
if [[ "$platform" == linux ]]; then
  # The Linux job also verifies production code and the Linux test suite.
  git diff --exit-code --quiet "$revision" HEAD -- apps packages services package.json \
    tsconfig.json tsconfig.base.json scripts/verify-linux.sh infra/worker-image/stage-fork-browser.py \
    tests/fixtures/a4-task.ts tests/fixtures/dex-login.ts ':(glob)tests/**/*.test.ts'
fi
