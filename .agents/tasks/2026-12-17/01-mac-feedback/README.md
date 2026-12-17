# macOS feedback on v2026-12-16 (2026-12-17)

The user tested v2026-12-16 on a Mac (macOS 27.2.1, Apple Silicon) and reported six issues.

| Report | Cause | Change | Evidence |
|---|---|---|---|
| Crash while renaming a Space in the overview (`SpaceOverviewView::TileView::CommitName`, `0xcdcd…` address) | Committing a name calls `SpaceWindowSwitcher::SetName`, which notifies the overview, which runs `Rebuild()` and deletes every tile. The tile then kept using itself, and Esc kept iterating the tile list that `Rebuild()` had just cleared. | `committing_name_` guard: the overview skips the rebuild while a tile commits its name (the tile already shows the new name). | New `SpaceLayoutBrowserTest.RenamingASpaceDoesNotCrash` (Enter and Esc paths). |
| Cmd+T opens a new tab, not the command bar | `SpaceRegistry` only registered windows of profiles that already had a Space, and only started watching windows once some profile was bound. On a fresh install the startup window had no Space, so `CommandBarService::Show()` returned false and the stock tab was created. The command bar tests created a Space first, which hid this. | `SpaceRegistry::ObserveBrowserWindows()` runs at startup (after saved Spaces load). A Space-layout window of a profile with no Space now becomes a Space of its own through the normal path (restored id or a new `window-` id). | New `CommandBarLabsBrowserTest.StartupWindowOpensBarOnCmdT` failed before the fix (tab count 1 → 2) and passes after. Three tests that asserted the old rule were updated; `CommandBarBrowserTest.UnregisteredWindowKeepsStockNewTab` was removed because a Space-layout window can no longer be unregistered. |
| "Who's using CloudChromium" at every launch | Each Space has its own profile, so there are always several profiles and Chromium's picker shows (`browser.show_profile_picker_on_startup` defaults to true). | Default changed to false in `profiles_state.cc`; the browser opens the last-used profile. The picker's checkbox can still turn it back on. | New `SpaceLayoutDefaultBrowserTest.ProfilePickerIsNotShownAtStartupByDefault`. |
| Sidebar collapse icon is still Chromium's | `VerticalTabStripStateController::UpdateCollapseActionItem` always used the menu icons. | In the Space layout it uses `kDockToLeftIcon`, the same icon as the toolbar's "Show sidebar" button, for both states. | New `SpaceLayoutDefaultBrowserTest.CollapseButtonUsesSidebarIcon`. |
| No way to move a tab to the cloud with Cloud browsing on | Not a bug in the toggle. The only working move path is the "Move a local tab" panel in `chrome://cloud-chrome-remote`, which is behind the disabled `CloudChromeRemoteViewer` feature and needs a worker origin (`--cloud-chrome-remote-worker-origin`) plus sign-in. The command bar's Move rows are deliberate disabled placeholders. | Not changed. Needs a decision on which hosted gateway/worker the release should use. | — |
| Flicker when switching Spaces | Not determined. The switch already shows the new window before hiding the old one; the likely causes (macOS window ordering animation, first frame of a hidden window) do not reproduce on Linux. | Not changed (the user allowed skipping it). | — |

## Tests (Linux, `out/WP07-R1-Coherent`, xvfb-run 1400x900, jobs=1, no retries)

- `cloud_chrome_status_unittests` and `cloud_chrome_command_bar_unittests`: all pass.
- Browser suite `CloudChromeSettingsToggles*:CommandBar*:SpaceLayout*:CloudStatus*:SpaceSidebar*:SpaceRestore*:SpaceProfileManager*:DevToolsActionExecutor*:SnapshotRefs*:NativePageRuntime*:ProductName*:CloudChromiumProductName*:SpaceInputEventHandler*:VerticalTabStripRegionView*`: 141 passed and 3 failed on the first run; the 3 asserted the old registration rule, were updated, and pass.

## Not verified

- Nothing was run on a Mac. Cmd+T on macOS goes through the same `IDC_NEW_TAB` handler (key equivalent, main menu and `AppController` paths were all traced to `BrowserCommandController::HandleCommandWithDisposition`), so the Linux fix should apply, but it is not tested there.
- Upstream profile-picker tests that expect the picker by default were not run.
