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
checkpoint_reader=infra/ci/chromium-build-checkpoint.py
if ! git diff --exit-code --quiet "$revision" HEAD -- "$checkpoint_reader"; then
  # Permit only reviewed checkpoint changes across previously verified packages.
  current_reader=$(git show "HEAD:$checkpoint_reader" | shasum -a 256 | cut -d' ' -f1)
  source_reader=$(git show "$revision:$checkpoint_reader" | shasum -a 256 | cut -d' ' -f1)
  # The Crashpad change only affects which compiler outputs a checkpoint saves.
  # The PNG validation change is confined to the Mac post-build smoke check.
  if [[ "$platform" == linux && "$run_id" == 47049699028 &&
        "$revision" == 25f712da719f712a6071ab8825cb9d4185435f2c &&
        "$source_reader" == 8614222792fae794f82b4e303dac736384621a5c79504889e15d842230dc72cd &&
        "$current_reader" == 1d7b42b95a2afb3c9030b089afa0d0108fb49a4a46c17a12b34fd5ce3f7e2201 ]]; then
    :
  elif [[ "$source_reader" != d32088fcaa8462611712ea80a0223d391dfb4bb0f6d360057dd72ae2302520b3 ||
        "$current_reader" != 8614222792fae794f82b4e303dac736384621a5c79504889e15d842230dc72cd ]]; then
    [[ "$revision" == 41bc432346f309a4a2e12201fe0343e4df4b8514 ]]
    [[ "$current_reader" == f5229f251e058ed4297d5e343e014bf67a54f06fc6c61b27b20866ad2939b609 ]]
  fi
fi
if [[ "$platform" == mac ]]; then
  # The source job packaged the app with these exact build and test
  # helpers. These source comparisons keep legacy artifacts usable without
  # relying on a manifest they were not required to contain.
  git diff --exit-code --quiet "$revision" HEAD -- \
    .github/workflows/macos-fork-build.yml \
    infra/ci/build-macos-fork.sh infra/ci/verify-macos-fork.sh \
    infra/ci/run-with-checkpoint-budget.py \
    scripts/verify-sidebar-results.py
else
  git diff --exit-code --quiet "$revision" HEAD -- \
    infra/ci/run-with-checkpoint-budget.py \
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
