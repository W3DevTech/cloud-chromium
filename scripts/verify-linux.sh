#!/usr/bin/env bash
set -euo pipefail

if [[ ${1:-} != /* ]]; then
  echo "Usage: bash scripts/verify-linux.sh /absolute/new-evidence-directory" >&2
  exit 2
fi
if [[ "$(uname -s)" != Linux ]]; then
  echo "This runner expects Linux." >&2
  exit 2
fi

evidence="$1"
mkdir -- "$evidence"
cd "$(git rev-parse --show-toplevel)"
root="$PWD"
{
  echo "UTC $(date -u +%FT%TZ)"
  uname -sm
  echo "Bun $(bun --version)"
  echo "Outer $(git rev-parse HEAD)"
  if [[ -d deps/chromium ]]; then
    echo "Chromium gitlink $(git ls-tree HEAD deps/chromium | awk '{print $3}')"
    if [[ -e deps/chromium/.git ]]; then
      echo "Chromium checkout $(git -C deps/chromium rev-parse HEAD)"
      git -C deps/chromium diff HEAD --binary | sha256sum
      (
        cd deps/chromium
        git ls-files --others --exclude-standard -z -- chrome/browser/cloud_chrome \
          chrome/browser/resources/cloud_chrome_remote chrome/browser/ui/views/cloud_chrome \
          chrome/browser/ui/webui/cloud_chrome_remote |
          sort -zu | xargs -0r sha256sum
      ) > "$evidence/native-untracked-feature-files.sha256"
    fi
  fi
} > "$evidence/revisions.txt"

git ls-files -m -o --exclude-standard -z -- apps infra packages services tests scripts package.json tsconfig.json |
  sort -zu | while IFS= read -r -d '' path; do
    if [[ -f "$path" ]]; then
      sha256sum "$path"
    fi
  done > "$evidence/outer-dirty-files.sha256"

failures=0
run_check() {
  local name="$1"
  local expected="$2"
  shift 2
  local code=0
  {
    printf 'Expected: %s\n' "$expected"
    printf '%q ' "$@"
    printf '\n'
  } > "$evidence/$name.log"
  "$@" >> "$evidence/$name.log" 2>&1 || code=$?
  printf '\nExit: %s\n' "$code" >> "$evidence/$name.log"
  printf '%s\t%s\n' "$name" "$code" >> "$evidence/summary.tsv"
  if ((code != 0)); then
    failures=$((failures + 1))
  fi
}

run_check typecheck "TypeScript checking passes" bun run typecheck
run_check outer "Outer package and integration suites pass" \
  env -u CLOUD_CHROME_TEST_CHROME_BINARY bun test ./packages/contracts/test ./packages/sdk/test \
  ./packages/identity/test ./services/control-plane/test ./tests/integration ./tests/fixtures/native-command-gate.test.ts ./apps/cli/test ./services/worker/test

if [[ -n ${CLOUD_CHROME_TEST_CHROME_BINARY:-} ]]; then
  chrome="$(realpath "$CLOUD_CHROME_TEST_CHROME_BINARY")"
  if [[ ! -x "$chrome" ]]; then
    echo "CLOUD_CHROME_TEST_CHROME_BINARY must select an executable." >&2
    exit 2
  fi
  export CLOUD_CHROME_TEST_CHROME_BINARY="$chrome"
  "$chrome" --version > "$evidence/browser.txt"
  sha256sum "$chrome" >> "$evidence/browser.txt"
  run_check browser "Local real-browser runtime, Task, file, clipboard, frame, transfer and recovery tests pass" \
    bun test --reporter=junit --reporter-outfile="$evidence/browser.xml" ./tests/integration/task-tabs-keep.test.ts \
    ./tests/integration/standalone-task-cli.test.ts ./tests/integration/cli-task-process.test.ts \
    ./tests/integration/chromium-file-upload.test.ts ./tests/integration/chromium-file-download.test.ts \
    ./tests/integration/chromium-popup-dialogs.test.ts ./tests/integration/chromium-frame-refs.test.ts ./tests/integration/chromium-accessibility-snapshot.test.ts \
    ./services/control-plane/test/chromium-viewer-controls-real.test.ts \
    ./services/control-plane/test/chromium-viewer-frame-scope.test.ts \
    ./services/control-plane/test/space-runtime-manager.test.ts ./services/control-plane/test/chromium-transfer-real.test.ts \
    ./services/control-plane/test/r3-active-tab-real.test.ts \
    ./services/control-plane/test/standalone-remote-move-real.test.ts \
    ./services/control-plane/test/standalone-transfer-http.test.ts ./services/control-plane/test/standalone-crash-recovery.test.ts
  if [[ -n ${CLOUD_CHROME_TEST_DEX_ISSUER:-} ]]; then
    if [[ ! -r ${CLOUD_CHROME_TEST_DEX_CREDENTIALS:-} ]]; then
      echo "Provide an existing private Dex fixture credentials file." >&2
      exit 2
    fi
    run_check identity "Real Dex product login, CLI, Space leases, transfer and logout pass" \
      bun test ./tests/integration/dex-product-identity.test.ts ./tests/integration/dex-cross-team-space-authorization.test.ts
  fi
fi

if [[ -n ${CLOUD_CHROME_NATIVE_OUTPUT:-} ]]; then
  export PATH="${CLOUD_CHROME_DEPOT_TOOLS:-/data/tools/depot_tools}:$PATH"
  native_output="$(realpath "$CLOUD_CHROME_NATIVE_OUTPUT")"
  cd "$root/deps/chromium"
  run_check sidebar "Each Space activates its own window and restores its sidebar presentation" \
    timeout 360s testing/xvfb.py "$native_output/browser_tests" --no-sandbox \
    '--gtest_filter=SpaceSidebarBrowserTest.*' --test-launcher-jobs=1 \
    --test-launcher-timeout=90 --test-launcher-retry-limit=0 \
    --test-launcher-summary-output="$evidence/sidebar-results.json"
  run_check sidebar-results "Sidebar activation, presentation restore and local Space creation cases ran and passed" \
    python3 "$root/scripts/verify-sidebar-results.py" "$evidence/sidebar-results.json"
  move_close_case=NativePageRuntimeBrowserTest.SourceCloseWaitsForWebContentsDestroyed
  run_check native-move-close "Moving an ordinary tab confirms destruction and invalidates a navigated source" \
    timeout 240s testing/xvfb.py "$native_output/browser_tests" --no-sandbox \
    "--gtest_filter=$move_close_case" --test-launcher-jobs=1 \
    --test-launcher-timeout=90 --test-launcher-retry-limit=0 \
    --test-launcher-summary-output="$evidence/native-move-close-results.json"
  run_check native-move-close-result "The native tab close confirmation test executed and passed" \
    jq -e --arg name "$move_close_case" \
    '.per_iteration_data | length > 0 and all(.[]; .[$name] |
      length > 0 and all(.[]; .status == "SUCCESS" and all(.result_parts[]?; .type != "skip")))' \
    "$evidence/native-move-close-results.json"
  run_check x11-helper "Compile the XTest helper for input to an isolated X server" \
    cc -Wall -Wextra -Werror "$root/scripts/chromium/xtest_input.c" -o "$evidence/xtest_input" -lX11 -lXtst
  run_check input "OS-dispatched input is gated for the agent Space and remains available to the human Space" \
    env CLOUD_CHROME_XTEST_HELPER="$evidence/xtest_input" timeout 360s testing/xvfb.py --use-xvfb \
    "$native_output/browser_tests" --no-sandbox '--gtest_filter=SpaceInputEventHandlerBrowserTest.*' \
    --test-launcher-jobs=1 --test-launcher-timeout=90 --test-launcher-retry-limit=0 \
    --test-launcher-summary-output="$evidence/input-results.json"
  run_check input-results "Each native input and isolation case executed successfully" \
    jq -e '[
      "OSDispatchedInputIsGatedPerSpace",
      "BlocksPhysicalPageInputButLeavesBrowserChromeAvailable",
      "KeepsHumanPageInputAvailableWhileFencingAgentSpace",
      "ConcurrentSpacesKeepCapturePopupAndTeardownScoped",
      "SidebarSnapshotSortsAndSelectsExistingSpaceWindow"
    ] as $cases | .per_iteration_data | length > 0 and all(.[];
      . as $iteration | all($cases[];
        $iteration["SpaceInputEventHandlerBrowserTest." + .] |
        length > 0 and all(.[]; .status == "SUCCESS" and all(.result_parts[]?; .type != "skip"))))' \
    "$evidence/input-results.json"
  close_cases=(
    DevToolsProtocolTest.CloseTargetIfUnchangedUsesBrowserDocumentIdentity
    DevToolsProtocolTest.CloseTargetIfUnchangedRetainsBeforeUnloadPages
  )
  close_filter=$(IFS=:; echo "${close_cases[*]}")
  run_check atomic-close "The unattended move closes a matching ordinary document and retains sources with beforeunload handlers" \
    timeout 240s testing/xvfb.py "$native_output/content_browsertests" --no-sandbox \
    "--gtest_filter=$close_filter" --test-launcher-jobs=1 --test-launcher-retry-limit=0 \
    --test-launcher-summary-output="$evidence/atomic-close-results.json"
  run_check atomic-close-result "Both conditional-close tests executed and passed every iteration" \
    jq -e --arg cases "$close_filter" \
    '($cases | split(":")) as $names | .per_iteration_data | length > 0 and all(.[];
      . as $iteration | all($names[]; $iteration[.] |
        length > 0 and all(.[]; .status == "SUCCESS" and all(.result_parts[]?; .type != "skip"))))' \
    "$evidence/atomic-close-results.json"
  capture_cases=(
    CaptureScreenshotTest.ConcurrentResizeSurvivesViewportScreenshot
    CaptureScreenshotTest.ScreencastRepeatsUnchangedSurface
    CaptureScreenshotTest.ScreencastPacedBackpressure
    CaptureScreenshotTest.ScreencastWithoutFrameRateIsIdle
    CaptureScreenshotTest.ScreencastSendsLastRepaint
  )
  capture_filter=$(IFS=:; echo "${capture_cases[*]}")
  run_check capture "Native capture preserves concurrent resizes and respects screencast backpressure" \
    timeout 240s testing/xvfb.py "$native_output/content_browsertests" --no-sandbox \
    "--gtest_filter=$capture_filter" --test-launcher-jobs=1 --test-launcher-timeout=60 \
    --test-launcher-retry-limit=0 --test-launcher-summary-output="$evidence/capture-results.json"
  run_check capture-result "Each selected native capture test executed and passed" \
    jq -e --arg cases "$capture_filter" \
    '($cases | split(":")) as $names | .per_iteration_data | length > 0 and all(.[];
      . as $iteration | all($names[]; $iteration[.] |
        length > 0 and all(.[]; .status == "SUCCESS" and all(.result_parts[]?; .type != "skip"))))' \
    "$evidence/capture-results.json"
fi

cat "$evidence/summary.tsv"
((failures == 0))
