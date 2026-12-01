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
revision=$(jq -er --arg path "$workflow" 'select(.head_branch == "main" and .path == $path and .event == "workflow_dispatch" and .status == "completed") | .head_sha' <<<"$run")
gh api "$api/jobs?per_page=100" --jq '.jobs[] | select(.conclusion == "success") | .name' | grep -Fx "$job"
git fetch --depth 1 --no-tags origin "$revision"
git diff --exit-code --quiet "$revision" HEAD -- .gitmodules deps/chromium scripts/chromium/macos-source.patch
if [[ "$platform" == linux ]]; then
  git diff --exit-code --quiet "$revision" HEAD -- infra/worker-image/stage-fork-browser.py

  # Older successful builds pinned the same gitlink as a literal. Accept that
  # exact equivalent while requiring the current recipe to resolve the gitlink.
  old_gitlink=$(git rev-parse "$revision:deps/chromium")
  expected_dynamic='"$(git -C "$repo" rev-parse HEAD:deps/chromium)"'
  old_base=$(git show "$revision:infra/ci/build-linux-fork.sh" | sed -n 's/^base=//p')
  current_base=$(sed -n 's/^base=//p' infra/ci/build-linux-fork.sh)
  [[ "$old_base" == "$old_gitlink" || "$old_base" == "$expected_dynamic" ]]
  [[ "$current_base" == "$expected_dynamic" ]]
  diff -u \
    <(git show "$revision:infra/ci/build-linux-fork.sh" | sed 's/^base=.*/base=<resolved-gitlink>/') \
    <(sed 's/^base=.*/base=<resolved-gitlink>/' infra/ci/build-linux-fork.sh)
fi
