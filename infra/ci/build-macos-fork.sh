#!/usr/bin/env bash
set -euo pipefail
repo="$GITHUB_WORKSPACE"
source_root="$RUNNER_TEMP/chromium-workspace/chromium"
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
cd "$source_root"
test "$(sccache --version)" = "sccache 0.20.1"
gn_args='is_debug=false is_component_build=false symbol_level=0 blink_symbol_level=0 v8_symbol_level=0 use_clang_modules=false cc_wrapper="sccache"'
if [[ -n "${CLOUD_CHROME_BUILD_CHECKPOINT_DIR:-}" ]]; then
  python3 "$repo/infra/ci/chromium-build-checkpoint.py" restore \
    --platform macos --source "$PWD" --output "$PWD/out/CloudChrome" \
    --gn-args "$gn_args" \
    --checkpoint "$CLOUD_CHROME_BUILD_CHECKPOINT_DIR"
fi
mkdir -p out/CloudChrome
printf '%s\n' 'is_debug=false' 'is_component_build=false' 'symbol_level=0' 'blink_symbol_level=0' 'v8_symbol_level=0' 'use_clang_modules=false' 'cc_wrapper="sccache"' > out/CloudChrome/args.gn
gn gen out/CloudChrome
if [[ -n "${CLOUD_CHROME_BUILD_CHECKPOINT_DIR:-}" ]]; then
  python3 "$repo/infra/ci/chromium-build-checkpoint.py" retime --source "$PWD" --output "$PWD/out/CloudChrome"
fi
# Compile the product WebUI before pulling in the full browser graph.
autoninja -C out/CloudChrome chrome/browser/resources/cloud_chrome_remote:resources
# Catch Mac-only compiler errors before the full app build. Release-only
# builds skip the browser test objects they will not package.
if [[ "${CLOUD_CHROME_BUILD_ONLY:-0}" != "1" ]]; then
  autoninja -C out/CloudChrome \
    obj/chrome/browser/cloud_chrome/spaces/space_input_event_handler_mac.o \
    obj/chrome/browser/cloud_chrome/browser_tests/space_sidebar_browsertest.o
fi
autoninja -C out/CloudChrome chrome
sccache --show-stats | tee "$RUNNER_TEMP/macos-sccache-stats.txt"
stop_sccache_stats_monitor
trap - EXIT
APP="$PWD/out/CloudChrome/CloudChromium.app/Contents/MacOS/CloudChromium"
test -x "$APP"
"$APP" --version
"$APP" --headless --disable-gpu --no-first-run --no-default-browser-check --dump-dom 'data:text/html,<title>cloud-chromium-smoke</title><p>ok</p>' | tee "$RUNNER_TEMP/chromium-smoke.html"
grep -q 'cloud-chromium-smoke' "$RUNNER_TEMP/chromium-smoke.html"
"$APP" --headless --disable-gpu --no-first-run --no-default-browser-check \
  --window-size=800,600 --screenshot="$RUNNER_TEMP/chromium-smoke.png" \
  'data:text/html,<title>Cloud Chromium</title><body style="background:navy;color:white"><h1>Cloud Chromium macOS smoke</h1></body>'
PYTHONPATH=third_party/catapult/telemetry/third_party/png:third_party/catapult/third_party/six python3 - "$RUNNER_TEMP/chromium-smoke.png" <<'PYTHON'
import sys
import png

width, height, rows, _ = png.Reader(filename=sys.argv[1]).asRGBA8()
assert width >= 800 and height >= 500, (width, height)
heading_pixels = 0
for y, row in enumerate(rows):
    if y < 100:
        heading_pixels += sum(1 for x in range(0, width * 4, 4)
                              if min(row[x:x + 4]) >= 240)
    if y == height // 2:
        offset = (width // 2) * 4
        assert tuple(row[offset:offset + 4]) == (0, 0, 128, 255), "Missing navy page background"
        break
assert heading_pixels >= 100, "Missing visible heading on the smoke page"
PYTHON
cd "$PWD/out/CloudChrome"
# The linker only signs each binary on its own, which leaves the bundle's
# Info.plist and resources unsealed. macOS reports a downloaded app like that
# as "damaged" with no way to open it, so sign the whole bundle ad hoc. It is
# still not notarized: Gatekeeper asks for approval in Privacy & Security.
codesign --force --deep --sign - --timestamp=none CloudChromium.app
codesign --verify --deep --strict --verbose=2 CloudChromium.app
ditto -c -k --sequesterRsrc --keepParent CloudChromium.app "$RUNNER_TEMP/CloudChromium-macOS-arm64.zip"
shasum -a 256 "$RUNNER_TEMP/CloudChromium-macOS-arm64.zip" | awk '{print $1 "  CloudChromium-macOS-arm64.zip"}' > "$RUNNER_TEMP/CloudChromium-macOS-arm64.sha256"
