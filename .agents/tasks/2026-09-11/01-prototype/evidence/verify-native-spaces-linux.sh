#!/usr/bin/env bash
set -euo pipefail

repo="$(git rev-parse --show-toplevel)"
output="${1:-out/WP07-R1-Coherent}"
evidence="$repo/.agents/tasks/2026-09-11/01-prototype/evidence/wp02-wp03-wp10-coherent-linux"
mkdir -p "$evidence"
cd "$repo/deps/chromium"
export PATH="${CLOUD_CHROME_DEPOT_TOOLS:-/data/tools/depot_tools}:$PATH"

{
  printf 'UTC %s\n' "$(date -u +%FT%TZ)"
  printf 'Outer %s\n' "$(git -C "$repo" rev-parse HEAD)"
  printf 'Chromium %s\n' "$(git rev-parse HEAD)"
  uname -sm
  sha256sum "$output/args.gn"
  git diff --binary | sha256sum
} > "$evidence/source.txt"

native_chrome="$PWD/$output/CloudChromium"
viewer_smoke="$repo/.agents/tasks/2026-09-11/01-prototype/evidence/wp07-interactive-viewer-2026-11-30/interactive-smoke.ts"
viewer_args=("$PWD/$output" --native)
fixture="${CLOUD_CHROME_NATIVE_PRODUCT_FIXTURE_DIR:-}"
if [[ -z "$fixture" && -r "$evidence/product-fixture.path" ]]; then
  IFS= read -r fixture < "$evidence/product-fixture.path"
fi
viewer_env=("CLOUD_CHROME_TEST_CHROME_BINARY=$native_chrome")
if [[ -n "$fixture" && -r "$fixture/issuer.crt" && -r "$fixture/credentials.json" ]]; then
  viewer_args+=(--product)
  viewer_env+=(
    "NODE_EXTRA_CA_CERTS=$fixture/issuer.crt"
    "CLOUD_CHROME_TEST_DEX_ISSUER=${CLOUD_CHROME_TEST_DEX_ISSUER:-https://127.0.0.1:19443/dex}"
    "CLOUD_CHROME_TEST_DEX_CREDENTIALS=$fixture/credentials.json"
  )
fi
live=0
(cd "$repo" && env "${viewer_env[@]}" timeout 180s bun "$viewer_smoke" "${viewer_args[@]}") \
  > "$evidence/native-live-viewer.log" 2>&1 || live=$?
printf '%s\n' "$live" > "$evidence/native-live-viewer.exit"

multitab=0
(cd "$repo" && CLOUD_CHROME_TEST_CHROME_BINARY="$native_chrome" timeout 120s \
  bun test ./services/control-plane/test/chromium-runtime-multitab.test.ts) \
  > "$evidence/native-multitab.log" 2>&1 || multitab=$?
printf '%s\n' "$multitab" > "$evidence/native-multitab.exit"

code=0
third_party/siso/cipd/siso ninja -quiet -heartbeat_period=30s \
  -local_jobs 16 -remote_jobs 0 -C "$output" browser_tests \
  > "$evidence/browser-tests.build.log" 2>&1 || code=$?
printf '%s\n' "$code" > "$evidence/browser-tests.build.exit"
if ((code != 0)); then
  exit "$code"
fi

code=0
timeout 900s testing/xvfb.py "$output/browser_tests" --no-sandbox \
  --gtest_filter='SpaceInputEventHandlerBrowserTest.*:SpaceProfileManagerBrowserTest.*:DevToolsActionExecutorBrowserTest.*:SnapshotRefsBrowserTest.*' \
  --test-launcher-jobs=1 --test-launcher-timeout=75 --test-launcher-retry-limit=0 \
  > "$evidence/browser-tests.focused.log" 2>&1 || code=$?
printf '%s\n' "$code" > "$evidence/browser-tests.focused.exit"
exit "$code"
