# WP-11 read-only cloud tab rows, Linux unit tests, 2026-12-06

> Port note, 2026-12-06: this file was produced on a stale local checkout before the command bar was ported onto `origin/main`, and is copied unchanged below this note. The runs it records were not repeated on the `origin/main` base. What was and was not re-verified there is in [WP-11-command-bar-origin-port-linux-2026-12-06.md](WP-11-command-bar-origin-port-linux-2026-12-06.md).

- Platform: Linux x86_64. No macOS evidence. Nothing was shown in a browser.
- Outer revision `47cb34983a5153d1f8f599e94bccd24de5ccb3c8` plus a dirty tree. Chromium `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1` plus a dirty tree (the `cloud_chrome` trees are untracked).
- Build directory: `deps/chromium/out/Default` (component debug).
- Scope: model, provider, source seam and a disabled production source. No cloud data is read or faked; no credential is held. Fake cloud tabs exist only in `FakeCloudTabSource` (test code).

## Commands

```sh
cd deps/chromium
PATH=/data/tools/depot_tools:$PATH third_party/ninja/ninja -C out/Default cloud_chrome_command_bar_unittests
out/Default/cloud_chrome_command_bar_unittests
```

- Build: exit 0 (GN regenerated because `chrome/browser/cloud_chrome/BUILD.gn` changed).
- Run: exit 0, `[150/150]`, `SUCCESS: all tests passed.` The previous run of this binary was 108 tests; 42 are new (`cloud_tab_provider_unittest.cc`, `command_bar_cloud_tabs_unittest.cc`). Filter `CloudTab*:CommandBarCloudTabs*:DisabledCloud*` runs exactly the 42 new tests, all passing.
- Mutation check (not part of the tree): with the default-scope hiding condition disabled, `CloudTabProviderTest.OtherSpaceCloudTabsAreHiddenByDefault`, `...OtherSpaceStoppedStateIsAlsoHiddenByDefault` and `CommandBarCloudTabsTest.OtherSpaceCloudTabsAreHiddenByDefault` failed; with the own-Space generation fence disabled, `...StaleRuntimeGenerationListingForOwnSpaceIsRejected`, `...StaleRuntimeGenerationReportedOnceAndNotForMatch` and `CommandBarCloudTabsTest.StaleRuntimeGenerationNeverShowsOrOpens` failed. The source was restored and the full suite re-run green. Two earlier mutation attempts did not compile and proved nothing.

## Compile checks (no tests run)

```sh
third_party/ninja/ninja -C out/Default \
  obj/chrome/browser/cloud_chrome/command_bar_spaces/space_command_bar_environment.o \
  obj/chrome/browser/ui/webui/cloud_chrome_command_bar/cloud_chrome_command_bar/command_bar_page_handler.o \
  gen/chrome/browser/resources/cloud_chrome_command_bar/tsc/cloud_chrome_command_bar.mojom-webui.js
```

Exit 0 (2580 steps). This compiles the production environment (second flag, `DisabledCloudTabSource`, `CanOpenCloudViewer() == false`), the page handler with the new `kCloudTab` mapping, the regenerated mojom bindings, and the TypeScript page (`command_bar.js` contains the `Local`/`Cloud` badge and `kCloudTab` label). `bun test .../row_model.test.ts`: 7 pass.

## Requested test coverage

| Requirement | Tests |
| --- | --- |
| Viewer reconnecting / expired shown distinctly from runtime stopped | `CloudTabProviderTest.ViewerReconnectingAndExpiredAreDistinctFromRuntimeStopped`, `...ViewerStateOnAStoppedRuntimeDoesNotShowTabs`, `...OwnSpaceStoppedAndFailedRuntimeStatusRows`, `CommandBarCloudTabsTest.ViewerReconnectingAndExpiredAreDistinctFromRuntimeStopped` (distinct codes, row kinds, subtitles and explanations; each refused on Execute with its own reason) |
| Stale `runtimeGeneration` rejected | `CloudTabProviderTest.StaleRuntimeGenerationListingForOwnSpaceIsRejected`, `...TabsWithStaleGenerationWrongSpaceOrClosedAreDropped`, `CommandBarCloudTabsTest.StaleRuntimeGenerationNeverShowsOrOpens`, `...ListingReplacedByANewGenerationSupersedesTheRow`, `...StaleTabsInAListingAreNeverRendered` |
| Other-Space cloud tabs hidden by default | `CloudTabProviderTest.OtherSpaceCloudTabsAreHiddenByDefault`, `...UnpairedSpaceShowsNothingInDefaultScope`, `...OwnSpaceNeverYieldsTabRowsInAnyScope`, `CommandBarCloudTabsTest.OtherSpaceCloudTabsAreHiddenByDefault`, `...OtherSpaceCloudTabsAppearOnlyInAllSpacesScope` |

## Limits (do not read these results as more than they are)

- Pure-model tests against fakes. They are not native acceptance and not cloud acceptance (AGENTS.md).
- The All Spaces scope is reached in tests only through `CommandBarService::SetScopeForTesting`; the real toggle does not exist, so cloud tab rows are unreachable in the shipped build.
- No browser test, no page DOM test, no focus/placement/macOS behavior. The viewer's input gating (`surface_ready`, presented frame) was read, not run.
- `pages.list` was not called; no control-plane or Dex run; `/product/native-spaces/*` is still absent from the outer tree.
- Outer TypeScript was not touched, so the outer `bun test` and `bun run typecheck` were not re-run for this change.
