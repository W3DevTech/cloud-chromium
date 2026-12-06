# WP-11 command bar, Linux acceptance run, 2026-12-06

> Port note, 2026-12-06: this file was produced on a stale local checkout before the command bar was ported onto `origin/main`, and is copied unchanged below this note. The runs it records were not repeated on the `origin/main` base. What was and was not re-verified there is in [WP-11-command-bar-origin-port-linux-2026-12-06.md](WP-11-command-bar-origin-port-linux-2026-12-06.md).

**Result: partial. Outer TypeScript checks and the native pure-logic unit tests pass on Linux. No browser test was linked or run, the command bar has never been shown in a running browser, and nothing was run on macOS.**

- Date: 2026-12-06 (run roughly 20:40 to 21:05 CET).
- Platform: Linux 6.8.0 x86_64, Bun 1.4.2, component debug build in `deps/chromium/out/Default` (`is_debug=true`, `use_siso=true`). **macOS was NOT run. Hosted-Mac acceptance was NOT run.**
- Outer revision: `47cb34983a5153d1f8f599e94bccd24de5ccb3c8` plus a dirty tree.
  - Outer tracked diff excluding `.agents/` and `deps/chromium`: 43 files, 3548 insertions, 217 deletions; `git diff` sha256 `5e168103a2bc6977b947e51665b11a3c6cf938a041cce45a0f37b3c0153e9077`.
  - Outer untracked files excluding `.agents/`: 131 paths; sorted-path-list sha256 `b2b613dfe8664ce5fb1dba22af3db396f445bdd46facdebb896722fee52b92ac`.
- Fork revision (`deps/chromium` HEAD): `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1` plus a dirty tree. Nothing was committed and the submodule pin was not advanced by this step.
  - **Pre-existing drift to note:** the outer repository's recorded gitlink at `HEAD` is `865762b814787c735817046177fc5ba300674b8a`, while the checked-out fork HEAD is `f1f1c8be`. `git diff deps/chromium` reports `f1f1c8be...-dirty`. This step did not cause or resolve it; the command bar work is therefore not contained in any pinned revision.
  - Fork tracked diff: 58 files, 1217 insertions, 33 deletions; `git diff` sha256 `7d9ab04a577f05ccb13536b1ba1c7b051aa342381e4298011870fcb3a249f57c`.
  - Fork untracked files: 155 paths (the whole `chrome/browser/cloud_chrome` tree, `BUILD.gn`, the command bar WebUI/views/resources trees, the browser test); sorted-path-list sha256 `8e11425ab362e9dbe55f77fda519b5de3673b5fbfe9671a52cb9f5a611954f24`; sha256 of per-file sha256 lines `f926cd408724f19e71cb759046c054567d8fdb3896c9daa470169e43ab79fb22`.
- Tested binary: `out/Default/cloud_chrome_command_bar_unittests`, mtime 2026-12-06 20:32:49, sha256 prefix `479def6ee412d52a`. Every source in that target is older than the binary (checked by modification time); the only command bar sources newer than it (`autocomplete_suggestion_mapping.h`, `spaces/command_bar_browsertest.cc`) are not in its link closure.
- Artifacts: logs were kept in the session scratchpad only and are not committed; no screenshots, traces or site content exist. No credentials were involved.

## 1. Outer repository checks

All run from `/data/code/cloud-chromium`.

| Command | Expected | Actual | Exit |
| --- | --- | --- | --- |
| `bun install` | links workspaces | `Checked 16 installs across 14 packages (no changes)` | 0 |
| `bun test ./packages/contracts/test ./services/control-plane/test ./tests/integration` | all pass | `161 pass, 18 skip, 0 fail, 770 expect() calls; Ran 179 tests across 56 files [20.76s]` | 0 |
| `bun run typecheck` (`tsc -p tsconfig.json`) | no diagnostics | no output | 0 |
| `bun run test:integration` (`bun test ./tests/integration`) | all pass | `16 pass, 9 skip, 0 fail, 143 expect() calls; Ran 25 tests across 15 files` | 0 |

Notes:
- The 18 skips (9 in `tests/integration`) are `test.skipIf` cases gated on environment (a browser binary, Dex issuer URL and credentials). They were not enabled here, so those paths were not exercised in this run.
- No outer TypeScript was changed for WP-11. These results show the outer scaffold still passes; they are not evidence about the command bar. Passing Bun tests are not a native build.

## 2. Native command bar checks (Linux)

All from `deps/chromium`.

| Command | Expected | Actual | Exit |
| --- | --- | --- | --- |
| `out/Default/cloud_chrome_command_bar_unittests` | all pass | `[256/256]`, `SUCCESS: all tests passed.` | 0 |
| `bun test row_model.test.ts` (in `chrome/browser/resources/cloud_chrome_command_bar`) | all pass | `24 pass, 0 fail, 122 expect() calls` | 0 |
| `third_party/siso/cipd/siso ninja -k 0 -C out/Default -local_jobs 16 -remote_jobs 0 obj/.../browser_tests/command_bar_browsertest.o obj/.../cloud_chrome_unit_tests/autocomplete_suggestion_mapping_unittest.o obj/.../cloud_chrome_unit_tests/command_bar_service_unittest.o` | compiles | `Build Succeeded: 9731 steps` (7m14s; included regenerated headers and WebUI resource actions such as `build_ts` and `lint_ts` for a shared target); no `FAILED` lines; all three objects freshly written at 20:52 | 0 |
| `buildtools/linux64/gn check out/Default` for `//chrome/browser/ui/webui/cloud_chrome_command_bar:*`, `//chrome/browser/cloud_chrome:*`, `//chrome/browser/ui/views/cloud_chrome:*`, `//chrome/browser/ui/browser_window/internal:*`, `//chrome/browser/ui:ui` | header dependency check OK | `Header dependency check OK` for each | 0 each |

What the 256 unit tests are: pure-logic tests of the command bar model against a fake environment and fake host (entry policy, lease policy, local tab, Space action, cloud tab, All Spaces, Move, suggestion rows, service lifecycle and rejection paths such as agent-owned Space, expired lease, unknown Space, stale or forged tokens, closed tab, window gone, disabled-row execution, host that shows nothing). **They are mock and contract tests. They do not satisfy native or cloud acceptance.** They do not prove that the bar appears, focuses, dismisses, or that Cmd+T or the "+" button reach it.

### Not runnable here, and what was tried

| Item | Result |
| --- | --- |
| `out/Default/browser_tests` with the command bar fixtures | **Not run.** The existing `browser_tests` binary is the 2026-09-23 build. `browser_tests --gtest_list_tests --gtest_filter='CommandBar*'` exited 0 and listed no tests, so the binary does not contain `CommandBarBrowserTest` or `CommandBarFlagOffBrowserTest`. The test source compiles to an object (above) but the binary has not been relinked, so the 13+ browser tests (including the All Spaces cases and the two review-fix tests) have **no pass or fail result**. |
| `out/Default/cloud_chrome_unit_tests` (the target that also holds `autocomplete_suggestion_mapping_unittest.cc`) | **Not rebuilt or run.** `siso ninja ... cloud_chrome_unit_tests` reported a 55,443-step graph (the directory has no usable build log, so it plans a near-full rebuild). I stopped it after roughly 3,000 steps, with no failed step, as impractical. The binary on disk is still the 2026-09-22 build (a `strings` count of `CommandBar` in it is 0). Consequently `AutocompleteSuggestionMappingTest` has been compiled but never linked or run, and the autocomplete provider allowlist is unproven at runtime. |
| Interactive or Xvfb run of the bar | **Not run.** Hosting (`BubbleBorder::FLOAT` over a `gfx::Rect` anchor, centering, focus, dismiss-on-blur, Esc focus restore), the `ShowUI()` handshake, page IME and press handling, and ordering of bar close against `ActivateSpace` have never executed. |
| macOS | **Not run.** Cmd+T through the Cocoa menu and `CommandDispatcher`, `IsReservedCommandOrKey`, key-window handoff and blur dismissal are unverified. |
| Hosted Mac acceptance | **Not run.** |

Side effect of this step: the interrupted `cloud_chrome_unit_tests` build and the object build above partially refreshed `out/Default`. The fast unit-test binary is unchanged and still passes; no source file was modified by this step.

## 3. What this evidence does and does not support

Supported (Linux, pure logic and compile level):
- The command bar model, policy, providers, All Spaces scope gating, Move state machine against a fake source, suggestion rows, and host-failure rollback behave as the 256 unit tests and 24 bun model tests specify.
- The production environment, page handler, mojom, TypeScript page, views host, hook sites, registration, and the browser test source compile, and the touched GN targets pass `gn check`.
- Behaviors enforced by those tests include current-Space-only default scope, `SetScope(kAllSpaces)` acceptance only for a live show of a registered non-incognito window, and rejection (not silent success) for stale or forged tokens.

NOT supported / unverified:
- **macOS Cmd+T behavior and hosted-Mac acceptance are unverified.** The accelerator path (`IDC_NEW_TAB` in `accelerators_cocoa.mm`, `main_menu_builder.mm`) is from source reading only.
- Any runtime behavior of the bar in a browser on any platform, including that the startup window is a registered Space window (otherwise Cmd+T falls back to a stock tab).
- Cross-Space activation through `SpaceBrowserService::ActivateSpace` in a real browser, and the guarantee that no `WebContents` crosses profiles.
- Cloud rows: no cloud tab can appear in this build. The production source is a disabled provider; there is no product session, no `pages.list` access path, and no native viewer deep link. Take over, Hand back and Sign in rows are always disabled with a reason. The Move row is disabled (`MOVE_UNAVAILABLE`); no move was started and no destination was listed.
- Transfers remain URL-reopen only. Nothing here promises page-state or login migration.
- Open decisions not resolved by this evidence: policy P1 acknowledgement, other Spaces' names in the default-scope Switch to Space rows, remote search suggestions sent to the default search provider, whether the context-menu New tab should divert to the bar, whether an expired lease blocks effects, target-Space lease consultation on cross-Space activation (open item 16), the "+" button has no toggle semantics (closes on blur then reopens), `EnsureProfile` failure for a Space with no window is not observable, and Windows/ChromeOS desktop builds remain unsupported.

## 4. Prior step reports (inputs, not re-verified except as listed)

Earlier steps reported 65, 108, 150, 179, 245 and 256 unit tests as the suite grew; only the final 256/256 and 24/24 were re-run here. Earlier per-slice evidence: `WP-11-command-bar-browsertests-linux-2026-12-06.md`, `WP-11-command-bar-cloud-tabs-linux-2026-12-06.md`, `WP-11-command-bar-all-spaces-linux-2026-12-06.md`, `WP-11-command-bar-move-tab-linux-2026-12-06.md`, `WP-11-command-bar-review-fixes-linux-2026-12-06.md`. Mutation-check claims in those files were not repeated here.

## 5. Commands to finish the missing checks

```sh
cd deps/chromium
# needs a full or incremental link; the current out/Default plans ~36k to 55k steps
third_party/siso/cipd/siso ninja -C out/Default browser_tests cloud_chrome_unit_tests
testing/xvfb.py out/Default/browser_tests --no-sandbox --test-launcher-jobs=1 --test-launcher-retry-limit=0 \
  --gtest_filter='CommandBarBrowserTest.*:CommandBarFlagOffBrowserTest.*'
out/Default/cloud_chrome_unit_tests --gtest_filter='AutocompleteSuggestionMapping*'
```

A failure in the browser tests before the bar opens may come from the unresolved WP-10 Space-window baseline or from Shortcuts database locking in autocomplete under a Space profile. Then repeat on macOS (Cmd+T, "+" button, key-window handoff, blur) and on a hosted Mac runner.
