#!/usr/bin/env bash
# Verify a previous public main run before accepting its artifact for this checkout.
set -euo pipefail
platform="$1"
run_id="$2"
[[ "$run_id" =~ ^[0-9]+$ ]]
api="repos/$GITHUB_REPOSITORY/actions/runs/$run_id"
run=$(gh api "$api")
revision=$(jq -er 'select(.head_branch == "main" and .event == "workflow_dispatch" and .status == "completed") | .head_sha' <<<"$run")
path=$(jq -er .path <<<"$run")
case "$platform/$path" in
  mac/.github/workflows/macos-fork-build.yml) job=build ;;
  mac/.github/workflows/mac-linux-acceptance.yml) job='mac / build' ;;
  linux/.github/workflows/mac-linux-acceptance.yml) job=linux ;;
  *) echo "Unexpected source workflow for $platform" >&2; exit 2 ;;
esac
gh api "$api/jobs?per_page=100" --jq '.jobs[] | select(.conclusion == "success") | .name' | grep -Fx "$job"
git fetch --depth 1 --no-tags origin "$revision"
git diff --exit-code --quiet "$revision" HEAD -- .gitmodules deps/chromium scripts/chromium/macos-source.patch
if [[ "$platform" == mac ]]; then
  # The source job packaged the app with these exact build, checkpoint and test
  # helpers. These source comparisons keep legacy artifacts usable without
  # relying on a manifest they were not required to contain.
  git diff --exit-code --quiet "$revision" HEAD -- \
    .github/workflows/macos-fork-build.yml \
    infra/ci/build-macos-fork.sh infra/ci/verify-macos-fork.sh \
    infra/ci/chromium-build-checkpoint.py infra/ci/run-with-checkpoint-budget.py \
    scripts/verify-sidebar-results.py
else
  git diff --exit-code --quiet "$revision" HEAD -- \
    infra/ci/chromium-build-checkpoint.py infra/ci/run-with-checkpoint-budget.py \
    infra/worker-image/stage-fork-browser.py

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
