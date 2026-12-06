# WP-11 All Spaces toggle, Linux unit tests and compile checks, 2026-12-06

> Port note, 2026-12-06: this file was produced on a stale local checkout before the command bar was ported onto `origin/main`, and is copied unchanged below this note. The runs it records were not repeated on the `origin/main` base. What was and was not re-verified there is in [WP-11-command-bar-origin-port-linux-2026-12-06.md](WP-11-command-bar-origin-port-linux-2026-12-06.md).

- Platform: Linux x86_64. No macOS evidence. Nothing was shown in a browser; no browser test was linked or run.
- Outer revision `47cb34983a5153d1f8f599e94bccd24de5ccb3c8` plus a dirty tree. Chromium `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1` plus a dirty tree (the `cloud_chrome` trees are untracked). The pin was not advanced and nothing was committed.
- Build directory: `deps/chromium/out/Default` (component debug).
- File identities (sha256 prefixes, under `deps/chromium/chrome/browser/`): `cloud_chrome/command_bar/all_spaces_tab_provider.cc` 5587d896, `command_bar_service.cc` bba01468, `command_bar_environment.h` 626e50f8, `space_command_bar_environment.cc` c80a6ca3, `command_bar_all_spaces_unittest.cc` 0d019c60, `all_spaces_tab_provider_unittest.cc` 35f26e4f, `cloud_chrome/spaces/command_bar_browsertest.cc` e3a0f284, `resources/cloud_chrome_command_bar/command_bar.ts` eafd5c0b, `row_model.ts` 4fb8647c.
- Scope: the explicit All Spaces toggle (default off on every open, not persisted), other local Spaces' tab rows labelled with the Space name, cross-Space selection through `SpaceBrowserService::ActivateSpace` plus in-place tab activation. Design and deviations are in `implementation/command-bar.md`, "All Spaces slice".

## Commands and results

```sh
cd deps/chromium
PATH=/data/tools/depot_tools:$PATH third_party/ninja/ninja -C out/Default cloud_chrome_command_bar_unittests
out/Default/cloud_chrome_command_bar_unittests
```

- Build: exit 0 (GN regenerated: `BUILD.gn` gained `all_spaces_tab_provider.{h,cc}` and two test sources).
- Run: exit 0, `[179/179]`, `SUCCESS: all tests passed.` Previous count was 150; 29 are new or changed: `AllSpacesTabProviderTest` (6) and `AllSpacesTest` (23). Two existing tests that asserted the old `SCOPE_UNAVAILABLE` behavior were rewritten (`CommandBarServiceTest.ScopeIsCurrentSpaceUntilTheToggleIsUsed`, and the assertion in `CommandBarCloudTabsTest.OtherSpaceCloudTabsAreHiddenByDefault`).
- Mutation check (not part of the tree): with the provider's scope gate disabled, `ClearSession` no longer resetting the scope, the environment check in `SetScope` removed and the execute-time scope check removed, 9 tests failed, among them `AllSpacesTabProviderTest.DefaultScopeProducesNothingAndReadsNothing`, `AllSpacesTest.DefaultsToOffAndProducesNoOtherSpaceRows`, `...OffAgainOnEveryOpenAndNothingIsRemembered`, `...ToggleIsRefusedWhenTheEnvironmentForbidsIt`, `...TokenIsUnusableAfterTheScopeChanged`, `...ToggleOffRemovesRowsAndInvalidatesTheirTokens`. The four mutations were applied together, so a given test is not attributed to one mutation. Sources were restored from backups and the suite re-run green (exit 0, 179/179). One earlier mutation attempt (`if (false)`) did not compile (`-Wunreachable-code-return`) and proved nothing.

```sh
third_party/ninja/ninja -C out/Default \
  obj/chrome/browser/cloud_chrome/command_bar_spaces/space_command_bar_environment.o \
  obj/chrome/browser/ui/webui/cloud_chrome_command_bar/cloud_chrome_command_bar/command_bar_page_handler.o \
  gen/chrome/browser/resources/cloud_chrome_command_bar/tsc/cloud_chrome_command_bar.mojom-webui.js
third_party/ninja/ninja -C out/Default obj/chrome/browser/cloud_chrome/browser_tests/command_bar_browsertest.o
bun test chrome/browser/resources/cloud_chrome_command_bar/row_model.test.ts
```

- Compile checks: exit 0 for the production environment (with the new cross-Space listing and activation), the page handler with the new `kOtherSpaceTab` mapping and `space_label`, the regenerated mojom, and the TypeScript page (including its `lint_ts` and `lint_css` actions). `command_bar.js` contains the toggle. These are compile checks only; nothing was run.
- Browser test object: compiled (after one fix: `GetLocalSpaceName` is private, the test now reads the display name from the sidebar snapshot). It was not linked into `browser_tests`.
- `bun test row_model.test.ts`: 12 pass, 0 fail (5 new `ScopeToggle` tests).

## Browser tests: written, compile-checked, not run

Linking `browser_tests` was started (`ninja -C out/Default browser_tests`, 36,372 steps because the tree is stale) and stopped by me after about 1,600 steps (roughly 10 minutes), when the rate projected hours. The existing `out/Default/browser_tests` binary predates this change and does not contain these tests. Four new tests exist in `spaces/command_bar_browsertest.cc` and have never run: `AllSpacesTabsAppearOnlyAfterTheExplicitToggle`, `AllSpacesSelectionActivatesTheOtherSpacesWindowAndTab`, `AllSpacesNeverInsertsWebContentsAcrossProfiles`, `AllSpacesBackgroundChangesNeverStealFocus`. `OtherSpacesTabsNeverAppearByDefault` was edited (the old `SCOPE_UNAVAILABLE` assertion removed) and also has not run. The WP-10 baseline (null active `WebContents` after `CreateWindowForSpace`, Shortcuts database lock) remains unresolved at runtime and would be the first suspect for any failure.

## Requested coverage

| Requirement | Evidence level |
| --- | --- |
| Default off, every open, not persisted | Unit, run: `DefaultsToOffAndProducesNoOtherSpaceRows`, `OffAgainOnEveryOpenAndNothingIsRemembered`, `AllSpacesTabProviderTest.DefaultScopeProducesNothingAndReadsNothing`; browser test written, not run |
| Toggle-on visibility, labelled with the Space name | Unit, run: `ToggleOnListsOtherSpacesTabsLabelledWithTheSpaceName`, `QueryFiltersOtherSpacesRowsByTitleUrlAndSpaceName`, `ToggleOffRemovesRowsAndInvalidatesTheirTokens`; browser test written, not run |
| Activation: `ActivateSpace` then the tab in the target window; bar closes first; toggle reset | Unit (fake environment), run: `SelectingAnotherSpacesTabActivatesTheSpaceThenTheTab`, plus target-gone, window-gone and spent-token cases. The production `ActivateOtherSpaceTab` is compile-checked only; browser test written, not run |
| Cross-profile insertion impossible | Structural (the environment seam has no move or insert operation; tabs are resolved only with their Space id and that Space's own profile), unit-asserted against the fake (`SelectingNeverMovesOrInsertsATabAcrossSpaces`); real-profile assertion is the not-run browser test |
| Focus rules: explicit selection activates, background never steals focus | Unit, run: `BackgroundChangesNeverActivateAnythingOrMoveFocus`, `TogglingIsPurePresentationAndMovesNoFocus`; browser test written, not run |

## Limits (do not read these results as more than they are)

- Pure-model tests against fakes are not native acceptance (AGENTS.md). Nothing here shows the toggle, the row badges or the keyboard shortcut in a rendered page; the page logic is covered by the `ScopeToggle` bun model and a TypeScript compile and lint.
- Only Spaces that currently have a window contribute tabs. Child-window Spaces, a Space with no window, and cloud Spaces (production source still the disabled provider) are untested.
- The agent-leased target Space behavior is pinned as parity with a sidebar click, not decided (open item 16). The environment does not read the target's lease.
- No macOS run: key-window handoff, `ActivateSpace` window activation behavior and the Control+Alt+A shortcut on a Mac are unverified.
- Outer TypeScript was not touched, so the outer `bun test` and `bun run typecheck` were not re-run.
