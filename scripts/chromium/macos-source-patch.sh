#!/usr/bin/env bash
# Stage a reproducible snapshot without modifying either repository's index.
set -euo pipefail
repo="$(git rev-parse --show-toplevel)"
# CC_FORK_DIR optionally points at another checkout of the same Chromium base
# (for example a sparse worktree); it defaults to the submodule.
fork="${CC_FORK_DIR:-$repo/deps/chromium}"
base="$(git -C "$repo" rev-parse HEAD:deps/chromium)"
scratch="$(mktemp -d)"
trap 'rm -f -- "$scratch/index" "$scratch/index.lock" "$scratch/source.patch"; rmdir -- "$scratch"' EXIT
export GIT_INDEX_FILE="$scratch/index"
git -C "$fork" read-tree HEAD
# Only Chromium product paths and the source/build dependencies they touch.
git -C "$fork" add -u -- chrome content third_party/blink/public/devtools_protocol tools/gritsettings \
  ':(glob)components/*strings*.grd' ':(glob)components/*strings*.grdp' \
  ':(glob)extensions/strings/*.grdp' \
  components/tabs/public/tab_context_menu_command.h \
  components/sync/service components/sync/base components/sync/test \
  components/safe_browsing/core/browser/sync \
  tools/metrics/histograms/metadata/page/histograms.xml \
  tools/metrics/histograms/metadata/profile/enums.xml \
  tools/metrics/histograms/metadata/ui/histograms.xml
# An applied public patch leaves newly created native source files untracked.
# Include project sources in those directories on both a fork and a clean replay.
product_sources=()
while IFS= read -r -d '' path; do
  case "$path" in
    */BUILD.gn|*.cc|*.h|*.mm|*.mojom|*.ts|*.css|*.html) product_sources+=("$path") ;;
  esac
done < <(git -C "$fork" ls-files --others --exclude-standard -z -- \
  chrome/browser/cloud_chrome chrome/browser/resources/cloud_chrome_command_bar \
  chrome/browser/resources/cloud_chrome_remote chrome/browser/resources/cloud_chrome_status \
  chrome/browser/resources/settings/labs_page \
  chrome/browser/resources/settings/cloud_account_page \
  chrome/browser/ui/webui/settings/cloud_account_handler.cc \
  chrome/browser/ui/webui/settings/cloud_account_handler.h \
  chrome/browser/ui/webui/signin/cloud_account_profiles_handler.cc \
  chrome/browser/ui/webui/signin/cloud_account_profiles_handler.h \
  chrome/browser/ui/views/cloud_chrome \
  chrome/browser/ui/webui/cloud_chrome_command_bar \
  chrome/browser/ui/webui/cloud_chrome_remote \
  chrome/browser/ui/webui/cloud_chrome_status \
  components/sync/service/sync_custom_account_source.h)
if (( ${#product_sources[@]} )); then
  git -C "$fork" add -- "${product_sources[@]}"
fi
git -C "$fork" diff --cached --binary --full-index "$base" > "$scratch/source.patch"
git -C "$fork" read-tree "$base"
git -C "$fork" apply --cached --check "$scratch/source.patch"
cat "$scratch/source.patch"
rm -- "$scratch/source.patch"
