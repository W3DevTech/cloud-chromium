#!/usr/bin/env bash
# Build the Linux worker from the same pinned fork and chromium/ source layout as the Mac client.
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
# The folder must be what its FINGERPRINT says (a stale one would be built and recorded as another source).
bash "$repo/scripts/chromium/source-fingerprint.sh" --check > "$workspace/source.fingerprint"
python3 "$repo/scripts/chromium/source-layout.py" apply --layout "$repo/chromium" --fork "$PWD/chromium" --base "$base"
git -C chromium diff --check
ln -s chromium src
test -f src/.vpython3 || test -f src/vpython.toml  # 160 replaced .vpython3 with vpython.toml
gclient config --spec 'solutions = [{"name": "chromium", "url": "https://github.com/W3Dev/chromium.git", "managed": False}]'
gclient sync --no-history --nohooks
chromium/build/install-build-deps.sh --no-prompt --no-arm --no-chromeos-fonts
gclient runhooks
cd chromium
output="$PWD/out/CloudWorker"
test "$(sccache --version)" = "sccache 0.20.1"
# The GN arguments live in one file per platform (release without DCHECKs, H.264 and AAC on).
gn_args="$(python3 "$repo/infra/ci/gn-args.py" linux)"
if [[ -n "${CLOUD_CHROME_BUILD_CHECKPOINT_DIR:-}" ]]; then
  python3 "$repo/infra/ci/chromium-build-checkpoint.py" restore \
    --platform linux --source "$PWD" --output "$output" \
    --gn-args "$gn_args" \
    --checkpoint "$CLOUD_CHROME_BUILD_CHECKPOINT_DIR"
fi
gn gen "$output" --args="$gn_args"
if [[ -n "${CLOUD_CHROME_BUILD_CHECKPOINT_DIR:-}" ]]; then
  python3 "$repo/infra/ci/chromium-build-checkpoint.py" retime --source "$PWD" --output "$output"
fi
(
  while sleep 900 </dev/null >/dev/null 2>&1; do
    printf 'Periodic sccache statistics at %s\n' "$(date -u +%FT%TZ)"
    sccache --show-stats || true
  done
) &
stats_monitor_pid=$!
stop_sccache_stats_monitor() {
  kill "$stats_monitor_pid" 2>/dev/null || true
  wait "$stats_monitor_pid" 2>/dev/null || true
}
trap stop_sccache_stats_monitor EXIT
autoninja -C "$output" chrome/browser/resources/cloud_chrome_remote:resources
autoninja -C "$output" chrome
echo 0 > "$workspace/build.exit"
"$output/CloudChromium" --version
python3 "$repo/infra/worker-image/stage-fork-browser.py" "$output" "$workspace/bundle" \
  --chromium "$PWD" --build-exit-file "$workspace/build.exit"
tar -czf "$RUNNER_TEMP/linux-worker.tar.gz" -C "$workspace/bundle" .
# The package is bound to the fingerprint of the whole chromium/ folder it was built from.
cp "$workspace/source.fingerprint" "$RUNNER_TEMP/linux-worker-source.fingerprint"
sccache --show-stats | tee "$RUNNER_TEMP/linux-sccache-stats.txt"
stop_sccache_stats_monitor
trap - EXIT
