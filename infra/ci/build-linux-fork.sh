#!/usr/bin/env bash
# Build the Linux worker from the same public fork patch as the Mac client.
set -euo pipefail
repo="$GITHUB_WORKSPACE"
workspace="$RUNNER_TEMP/worker-build"
base="$(git -C "$repo" rev-parse HEAD:deps/chromium)"
depot=55a39e603bee1ad299545508bc96e2a5d29d3cc4
mkdir -p "$workspace"
cd "$workspace"
git init -q depot_tools
git -C depot_tools fetch -q --depth 1 https://chromium.googlesource.com/chromium/tools/depot_tools.git "$depot"
git -C depot_tools checkout -q --detach FETCH_HEAD
export PATH="$workspace/depot_tools:$PATH" DEPOT_TOOLS_UPDATE=0
"$workspace/depot_tools/ensure_bootstrap"
"$workspace/depot_tools/python-bin/python3" --version
git init -q chromium
git -C chromium remote add origin https://github.com/W3Dev/chromium.git
git -C chromium fetch -q --depth 1 origin "$base"
git -C chromium checkout -q --detach FETCH_HEAD
test "$(git -C chromium rev-parse HEAD)" = "$base"
git -C chromium apply "$repo/scripts/chromium/macos-source.patch"
ln -s chromium src
test -f src/.vpython3
gclient config --spec 'solutions = [{"name": "chromium", "url": "https://github.com/W3Dev/chromium.git", "managed": False}]'
gclient sync --no-history --nohooks
chromium/build/install-build-deps.sh --no-prompt --no-arm --no-chromeos-fonts
gclient runhooks
cd chromium
output="$PWD/out/CloudWorker"
gn gen "$output" --args='is_debug=false is_component_build=false symbol_level=0 blink_symbol_level=0 v8_symbol_level=0'
autoninja -C "$output" chrome/browser/resources/cloud_chrome_remote:resources
autoninja -C "$output" chrome
echo 0 > "$workspace/build.exit"
"$output/chrome" --version
python3 "$repo/infra/worker-image/stage-fork-browser.py" "$output" "$workspace/bundle" \
  --chromium "$PWD" --build-exit-file "$workspace/build.exit"
tar -czf "$RUNNER_TEMP/linux-worker.tar.gz" -C "$workspace/bundle" .
sha256sum "$repo/scripts/chromium/macos-source.patch" | cut -d' ' -f1 > "$RUNNER_TEMP/linux-worker-source.sha256"
