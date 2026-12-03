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
autoninja -C out/CloudChrome browser_tests
out/CloudChrome/browser_tests --gtest_filter='SpaceSidebarBrowserTest.*:SpaceProfileManagerBrowserTest.*:DevToolsActionExecutorBrowserTest.*:SnapshotRefsBrowserTest.*:NativePageRuntimeBrowserTest.SourceCloseWaitsForWebContentsDestroyed' --test-launcher-jobs=1 --test-launcher-retry-limit=0 --test-launcher-summary-output="$RUNNER_TEMP/sidebar-results.json"
python3 "$repo/scripts/verify-sidebar-results.py" "$RUNNER_TEMP/sidebar-results.json"
jq -e --arg name NativePageRuntimeBrowserTest.SourceCloseWaitsForWebContentsDestroyed \
  '.per_iteration_data | length > 0 and all(.[]; .[$name] |
    length > 0 and all(.[]; .status == "SUCCESS" and all(.result_parts[]?; .type != "skip")))' \
  "$RUNNER_TEMP/sidebar-results.json"
sccache --show-stats | tee "$RUNNER_TEMP/macos-sccache-stats.txt"
stop_sccache_stats_monitor
trap - EXIT
