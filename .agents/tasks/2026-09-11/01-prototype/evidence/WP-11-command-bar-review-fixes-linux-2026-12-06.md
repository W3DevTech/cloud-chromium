# WP-11 command bar review fixes, Linux unit tests and compile checks, 2026-12-06

> Port note, 2026-12-06: this file was produced on a stale local checkout before the command bar was ported onto `origin/main`, and is copied unchanged below this note. The runs it records were not repeated on the `origin/main` base. What was and was not re-verified there is in [WP-11-command-bar-origin-port-linux-2026-12-06.md](WP-11-command-bar-origin-port-linux-2026-12-06.md).

- Platform: Linux x86_64. No macOS evidence. **Nothing was shown in a browser and no browser test was linked or run.**
- Outer revision `47cb34983a5153d1f8f599e94bccd24de5ccb3c8` plus a dirty tree. Chromium `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1` plus a dirty tree (the `cloud_chrome` trees are untracked). Nothing was committed and the pin was not advanced. The outer TypeScript, `packages/contracts` and `services/control-plane` were not touched, so the outer `bun test` and `bun run typecheck` were not re-run.
- Build directory: `deps/chromium/out/Default` (component debug).
- File identities (sha256 prefixes, under `deps/chromium/chrome/browser/`): `cloud_chrome/command_bar/command_bar_service.cc` 6d947716, `command_bar_service.h` 12474b3b, `command_bar_host_interface.h` 542380fe, `autocomplete_suggestion_mapping.cc` cbf55ca0, `autocomplete_suggestion_mapping_unittest.cc` 4ac5237f, `command_bar_service_unittest.cc` d0eee827, `move_tab_unittest.cc` bc2d465d, `command_bar_all_spaces_unittest.cc` 6896dffb, `ui/views/cloud_chrome/command_bar_host.cc` db332b6b, `ui/webui/cloud_chrome_command_bar/command_bar_ui.cc` a5032a5f, `command_bar_page_handler.cc` 659ddbb5, `resources/cloud_chrome_command_bar/command_bar.ts` eadc1887, `row_model.ts` b3c12017, `row_model.test.ts` b614ae3f, `cloud_chrome/spaces/command_bar_browsertest.cc` caab33f2.
- Scope and the list of fixes: "Review-fix slice" in `implementation/command-bar.md`.

## Commands and results

```sh
cd deps/chromium
buildtools/linux64/gn check out/Default //chrome/browser/ui/webui/cloud_chrome_command_bar:*   # before: 1 error (webui_util); after: OK
buildtools/linux64/gn check out/Default //chrome/browser/cloud_chrome:*                         # before: 1 error (browser_actions); after: OK
buildtools/linux64/gn check out/Default //chrome/browser/ui/views/cloud_chrome:*                # OK
buildtools/linux64/gn check out/Default //chrome/browser/ui/browser_window/internal:*           # OK
buildtools/linux64/gn check out/Default //chrome/browser/ui:ui                                  # OK
PATH=/data/tools/depot_tools:$PATH third_party/ninja/ninja -C out/Default cloud_chrome_command_bar_unittests
out/Default/cloud_chrome_command_bar_unittests
```

- `gn check`: the two reviewed failures reproduced before the edit and pass after. Only the targets above were checked, not the whole tree.
- `cloud_chrome_command_bar_unittests`: build exit 0; run `[256/256]`, `SUCCESS: all tests passed.` Previous count 245; 11 net new: 4 host-that-shows-nothing (`AHostThatCannotShowLeavesNoBarOpen`, `ARefusedShowDoesNotBlockTheNextOne`, `ARefusedShowCancelsLateWorkOfItsAttempt`, `ABarTheHostNoLongerHasIsReplacedNotFocused`), 2 Switch to Space (`SwitchToASpaceThatIsGoneReportsTargetGone`, `SwitchToARemovedSpaceIsRefusedBeforeClosing`), 3 Move (`AReplacedSourceRuntimeIsANewMoveWithANewTransferId`, `AReplacedDestinationRuntimeIsANewMoveWithANewTransferId`, `ANewLeaseEpochAtTheSameGenerationStillResumesTheTransfer`), 1 `AnUnsafeDestinationIsRefusedAtExecute`, and 1 from splitting the All Spaces background test in two. Two late-result tests were rewritten, and `ErrorCodeNamesAreStable` gained `BLOCKED_URL`.
- Mutation check (not part of the tree; one combined build, sources restored from a backup and the suite re-run green afterwards, exit 0, `[256/256]`): the host-`Show()` result ignored, the `IsShowing()` self-heal removed, the `OnSuggestions` show and query guards removed, the execute-time URL allowlist removed, the new transfer-id key fields removed and the `ActivateSpace` result ignored. 10 tests failed: `SwitchToASpaceThatIsGoneReportsTargetGone`, `AReplacedSourceRuntimeIsANewMoveWithANewTransferId`, `AReplacedDestinationRuntimeIsANewMoveWithANewTransferId`, `AHostThatCannotShowLeavesNoBarOpen`, `ARefusedShowDoesNotBlockTheNextOne`, `ARefusedShowCancelsLateWorkOfItsAttempt`, `ABarTheHostNoLongerHasIsReplacedNotFocused`, `AnUnsafeDestinationIsRefusedAtExecute`, `LateResultForOldQueryIsDropped`, `ResultFromAnEarlierShowIsDropped`. `ResultAfterTheBarClosedIsDropped` did not fail: `Refresh()` has its own `!showing_` check, so removing only the first guard changes nothing for a closed bar. A given test is not attributed to one mutation. The first attempt used `&& false` and did not compile (`-Wunreachable-code`); it proved nothing and was redone with a volatile flag.

```sh
third_party/ninja/ninja -C out/Default \
  obj/chrome/browser/ui/views/cloud_chrome/cloud_chrome/command_bar_host.o \
  obj/chrome/browser/ui/webui/cloud_chrome_command_bar/cloud_chrome_command_bar/command_bar_page_handler.o \
  obj/chrome/browser/ui/webui/cloud_chrome_command_bar/cloud_chrome_command_bar/command_bar_ui.o \
  obj/chrome/browser/cloud_chrome/command_bar_spaces/space_command_bar_environment.o \
  obj/chrome/browser/cloud_chrome/command_bar_spaces/autocomplete_suggestion_source.o \
  obj/chrome/browser/cloud_chrome/command_bar_autocomplete/autocomplete_suggestion_mapping.o \
  obj/chrome/browser/cloud_chrome/cloud_chrome_unit_tests/autocomplete_suggestion_mapping_unittest.o \
  obj/chrome/browser/cloud_chrome/browser_tests/command_bar_browsertest.o
bun test chrome/browser/resources/cloud_chrome_command_bar/row_model.test.ts
```

- Compile checks: exit 0 for each object, the regenerated mojom (`PageHandler.ShowUI`), and the WebUI resources including the TypeScript build, `lint_ts` and `lint_css`. The first compile of the mapping header failed (`-Wmismatched-tags`: `AutocompleteMatch` is a struct); fixed and rebuilt. These are compile checks only.
- `bun test row_model.test.ts`: 24 pass, 0 fail (8 new: pending query and settling, new-vs-refresh snapshot, show and reset forgetting, selection reset on a new query, composition keys, Home/End left alone, modifier chords, count announcement).

## Not run, and why

- `autocomplete_suggestion_mapping_unittest.cc` (provider allowlist, mapping, provider actions never run) compiles but **was not linked or run**. It needs the omnibox library, whose link closure is most of the browser; adding it to the fast target pulled about 11,000 build steps and was stopped. It is only in `cloud_chrome_unit_tests`, which was not relinked.
- `command_bar_browsertest.cc` (including the two new tests `BarWidgetBecomesVisibleOncePageAsksToBeShown` and `ReopeningWhileTheDismissedBubbleCloseIsPendingNeverLeavesADeadBar`) compiles; `browser_tests` was not linked and nothing ran. The `ShowUI` fix, the host retire-on-closing change and the page changes (IME, press activation, deferred Enter, selection, wrapping) are therefore **untested at runtime**; the page logic is covered only through the `bun` model tests.
- No macOS run. Windows and ChromeOS desktop configurations were not checked (see open item 12).
