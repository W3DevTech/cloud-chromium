# WP-11 Move this tab to a Cloud Space, Linux unit tests and compile checks, 2026-12-06

> Port note, 2026-12-06: this file was produced on a stale local checkout before the command bar was ported onto `origin/main`, and is copied unchanged below this note. The runs it records were not repeated on the `origin/main` base. What was and was not re-verified there is in [WP-11-command-bar-origin-port-linux-2026-12-06.md](WP-11-command-bar-origin-port-linux-2026-12-06.md).

- Platform: Linux x86_64. No macOS evidence. Nothing was shown in a browser; no browser test was linked or run.
- Outer revision `47cb34983a5153d1f8f599e94bccd24de5ccb3c8` plus a dirty tree. Chromium `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1` plus a dirty tree (the `cloud_chrome` trees are untracked). The pin was not advanced and nothing was committed. The outer TypeScript, `packages/contracts` and `services/control-plane` were not touched, so the outer `bun test` and `bun run typecheck` were not re-run.
- Build directory: `deps/chromium/out/Default` (component debug).
- File identities (sha256 prefixes, under `deps/chromium/chrome/browser/`): `cloud_chrome/command_bar/command_bar_move.h` a58df3c2, `command_bar_move.cc` 75ef57ae, `move_tab_provider.cc` 33e12ec2, `command_bar_service.cc` 84e5d0a0, `command_bar_service.h` 9ae2a8c8, `command_bar_lease_policy.cc` 13181347, `command_bar_item.h` 445a406c, `space_command_bar_environment.cc` 3f40e6fc, `move_tab_unittest.cc` 5babe4f8, `resources/cloud_chrome_command_bar/command_bar.ts` 70e7cf84, `row_model.ts` 5d45adec, `ui/webui/cloud_chrome_command_bar/cloud_chrome_command_bar.mojom` 250fe3e0, `command_bar_page_handler.cc` 140e9d22.
- Scope: the "Move this tab to a Cloud Space" row, destination picker, creating/connecting/opening/ready/failed states, strong lease check and execute-time fences, over the existing URL-only transfer. **Starting a move is not wired**: the only production `MoveTabSource` is `DisabledMoveTabSource` (the bar cannot reach the product session; open item 18 in `implementation/command-bar.md`). Design and deviations are in the "Move slice" section there.

## Commands and results

```sh
cd deps/chromium
PATH=/data/tools/depot_tools:$PATH third_party/ninja/ninja -C out/Default cloud_chrome_command_bar_unittests
out/Default/cloud_chrome_command_bar_unittests
```

- Build: exit 0 (GN regenerated: `BUILD.gn` gained `command_bar_move.{h,cc}`, `move_tab_provider.{h,cc}` and `move_tab_unittest.cc` in both test targets).
- First run: all 66 new `MoveTabTest` cases crashed in the fixture destructor on a dangling `raw_ptr` (the test's own member order, `env_` declared before the owning `service_`). Fixed in the test, not in production code; rebuilt.
- Run after the fix: `[245/245]`, `SUCCESS: all tests passed.` The previous count was 179; 66 are new (`MoveModelTest` 7, `MoveStrongCheckTest` 8, `MoveTabTest` 51). No existing test needed a change.
- Mutation check (not part of the tree), applied together: the strong check disabled, the execute-time destination rule removed, the execute-time source-tab check removed, transfer-id reuse disabled, the settled-is-final guard removed. 13 tests failed and 1 crashed, among them `MoveStrongCheckTest.AgentLeaseIsRefused`, `...NoUnownedOrExpiredLeaseIsRefusedUnlikeP1`, `MoveTabTest.ALeaseThatFlipsBetweenRenderAndClickIsRefusedAndRefreshed`, `...ATabThatNavigatedAfterThePickerOpenedIsNeverMoved`, `...ADestinationLeaseThatExpiredBeforeTheClickIsRefused`, `...ASettledMoveIsFinalAndLateReportsAreIgnored`, `...TheSameTabAndDestinationResumeTheSameTransferAcrossShows`. A given test is not attributed to one mutation. One earlier attempt (`if (false && ...)`) did not compile (`-Wunreachable-code`) and proved nothing. Sources were restored from backups and the suite re-run green (exit 0, `[245/245]`).

```sh
third_party/ninja/ninja -C out/Default \
  obj/chrome/browser/ui/webui/cloud_chrome_command_bar/cloud_chrome_command_bar/command_bar_page_handler.o \
  obj/chrome/browser/cloud_chrome/command_bar_spaces/space_command_bar_environment.o \
  gen/chrome/browser/resources/cloud_chrome_command_bar/tsc/cloud_chrome_command_bar.mojom-webui.js
third_party/ninja/ninja -C out/Default obj/chrome/browser/cloud_chrome/browser_tests/command_bar_browsertest.o
bun test chrome/browser/resources/cloud_chrome_command_bar/row_model.test.ts
```

- Compile checks: exit 0 for the production environment (`GetCurrentTab`, `CreateMoveTabSource`), the page handler with the five new kinds, `Mode` and `move_state`, the regenerated mojom, and the TypeScript page (including its `lint_ts` and `lint_css` actions). The existing browser test object still compiles against the changed headers. These are compile checks only; nothing was run.
- `bun test row_model.test.ts`: 16 pass, 0 fail (4 new: `ModeTracker` clears the input on mode changes only, reset leaves the picker, a move state change is announced once with its explanation, nothing is announced without a move row).
- `cloud_chrome_unit_tests` and `browser_tests` were not rebuilt or linked.

## Requested coverage

| Requirement | Evidence level |
| --- | --- |
| Reuse the URL-only transfer; transfer phase semantics unchanged | Structural: no outer file changed; phase mapping pinned by `MoveModelTest.TransferPhasesMapToTheShownStates` (unit, run). A real transfer was not run |
| Idempotent transfer ids reused | Unit against a fake source, run: `AnUncertainMoveCanBeRetriedWithTheSameTransferId` (Retry names the same id, no second `Start`), `TheSameTabAndDestinationResumeTheSameTransferAcrossShows`, `ASettledMoveNeverReusesItsTransferId`, `ANavigatedTabIsANewMoveWithANewTransferId`. Server-side idempotency is not exercised |
| Destination picker limited to Spaces the user may access | Unit, run: only server-listed Cloud Spaces, own Space and local Spaces dropped, failed statuses never render destinations, disabled reasons for stopped/failed/not-controlled. The server-side filter (`acl.listSpaces`) was read, not run |
| States creating/connecting/opening/ready/failed | Unit, run (`TheMoveShowsCreatingConnectingOpeningAndReady`, `AFailedMoveRetainsTheSourceAndOffersOnlyBack`, uncertain, cancelled, retrying, cancelling). The rendered page was not run |
| Source retained on failure | Unit, run: failure, unknown-source, cancelled rows say so; the environment has no close operation; stale tab, navigated tab and closed tab are never moved. Real tab closing after `source_close_requested` belongs to the source and was not run |
| Explicit text: page state not migrated, login may be required | Unit, run: `ThePickerStatesTheLimitsOfAMove`, `EveryProgressStateKeepsTheLimitsNoticeVisible`. Wrapping and visibility in the page are CSS compile and lint only |
| Strong lease check and rejection paths | Unit, run: `MoveStrongCheckTest.*` (8) and the execute-time cases in `MoveTabTest` |
| Native initiation | **Not delivered.** `DisabledMoveTabSource`; the row is disabled `MOVE_UNAVAILABLE`. Needs the Profile-keyed product session (open items 5 and 18) |

## Limits (do not read these results as more than they are)

- Pure-model tests against fakes are not native acceptance (AGENTS.md). Nothing here shows the Move row, the picker or the progress rows in a rendered page, and no move was started against any control plane.
- Cloud behavior (listing destinations, transfer progress, source close, resume by id after the bar closes) cannot be accepted from `FakeMoveTabSource`.
- Closing the bar does not cancel a transfer the server accepted; the bar only remembers the transfer id in memory for the life of the window. A different choice for the same tab afterwards creates a second transfer.
- The page DOM (labels, glyphs, hiding the All Spaces control, input clearing, live-region announcements) is compile and lint checked and covered only by the `bun` model tests.
- No browser test was written for Move; the existing browser tests were not run.
- No macOS run.
