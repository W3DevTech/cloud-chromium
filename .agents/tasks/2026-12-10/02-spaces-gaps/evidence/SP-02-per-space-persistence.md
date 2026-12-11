# SP-02 Per-Space sidebar state and restart restore

Date: 2026-12-10 (commands ran 2026-12-11 UTC)
Platform: Linux x86_64 (container, root, Xvfb `1400x900x24`), Chromium debug
component build `out/WP07-R1-Coherent`.
Revision: outer `main` at `3a1b275ce12fb7ad7d7d8781d85151e2408301b0`; the
`deps/chromium` gitlink is unchanged at
`f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`. The fork working tree holds the
uncommitted Cloud Chromium Spaces layout changes plus this item's changes, and
this item's native changes are included in the regenerated
`scripts/chromium/macos-source.patch`.

## What changed

All changes are gated on the Space layout (Labs -> Cloud browsing); Labs off is
untouched stock Chromium.

1. **Sidebar width is clamped to 200-360 px per Space** (spaces layout spec §1)
   - `chrome/browser/ui/tabs/vertical_tab_strip_state.h`: new
     `kSpaceSidebarMinWidth = 200` and `kSpaceSidebarMaxWidth = 360`.
   - `VerticalTabStripStateController::ForceVerticalTabsForSpaceLayout()`
     (`chrome/browser/ui/tabs/vertical_tab_strip_state_controller.cc`) now
     clamps `state_.uncollapsed_width` into that range. The controller applies
     the width restored for this window from the session in its constructor and
     this runs after that, so a per-Space value persisted outside the range is
     clamped, and `SetUncollapsedWidth()` writes the clamped value back to the
     session. The stock path is unchanged.
   - `VerticalTabStripRegionView::OnResize`
     (`chrome/browser/ui/views/frame/vertical_tab_strip_region_view.cc`) uses
     the Space bounds (min 200, max 360, collapse-snap 100 = half the Space
     minimum, because a collapsed Space sidebar has zero width) while
     `space_layout_` is on; stock keeps 126/400 and snap 91.
     `GetMinimumSize()` uses 200 for an expanded Space sidebar.
   - No new file outside the `cloud_chrome` directories is added, so
     `macos-source-patch.sh` needed no extension.

2. **Width and collapsed state already persist per Space window** through the
   existing upstream per-window session-restore mechanism, now pinned by tests:
   `VerticalTabStripStateController` writes
   `kCollapsedKey`/`kUncollapsedWidthKey` with
   `SessionService::AddWindowExtraData` for its window id; `session_restore.cc`
   reads them back into `BrowserWindowCreateParams`
   (`vertical_tab_strip_collapsed` / `vertical_tab_strip_uncollapsed_width`) and
   the controller constructor applies them. Because a Space is one window, this
   is per Space. No controller/session code was added.

3. **Restart restore verified first, no fix needed.** A `PRE_` test restores two
   Spaces and checks that both windows come back, that the session's last active
   Space is the only visible one, and that the hidden Space is still adopted by
   `SpaceWindowSwitcher` (it can be switched to). Current code already does this:
   session restore shows each restored window and activates the session's last
   active one last, `SpaceWindowSwitcher::OnBrowserActivated` adopts it, and the
   posted `EnforceSingleVisibleSpace` keeps it and hides the rest. A candidate
   change preferring the active window inside `EnforceSingleVisibleSpace` was
   built and run, produced the same result, and was reverted; the shipped code
   does not modify `space_window_switcher.cc`.

4. **Pinned tabs per Space verified, no code change.** A `PRE_`/pair test pins
   two `chrome://` tabs in one Space and a different single `chrome://` tab in
   another; after the restart each window has only its own pins, in order.

## Tests added

New `chrome/browser/cloud_chrome/spaces/space_restore_browsertest.cc` (added to
`chrome/browser/cloud_chrome/BUILD.gn` `browser_tests`, Linux/macOS), fixture
`SpaceRestoreBrowserTest`. Each feature is a `PRE_`/main pair that reuses the
test user data dir; the `PRE_` test sets `SessionStartupPref::LAST` ("Continue
where you left off") and the main test runs against the harness-driven session
restore, as the upstream session-restore suites do.

- `SidebarWidthClampsToSpaceBounds`: dragging past the max clamps to 360 and
  stays expanded; dragging below the min clamps to 200.
- `PRE_WidthAndCollapsedStateSurviveRestart` /
  `WidthAndCollapsedStateSurviveRestart`: Space A persists width 500 expanded,
  Space B width 150 collapsed; after restart A is expanded at its own clamped
  360, B is collapsed at its own clamped 200, and the last active (A) is the
  only visible Space.
- `PRE_LastActiveSpaceRestoresVisible` / `LastActiveSpaceRestoresVisible`: the
  second-created Space is active at quit; after restart both windows are
  adopted Spaces, only that last active one is visible (the first stays hidden),
  and switching to the hidden one swaps windows with one visible.
- `PRE_PinnedTabsPerSpaceSurviveRestart` / `PinnedTabsPerSpaceSurviveRestart`:
  each Space restores exactly its own pinned tabs (`chrome://version` + one
  more vs `chrome://terms`), pinned and in order.

## Commands and results

Build (incremental; the full rebuild after adding the new test file also
succeeded):

```
cd /data/code/cloud-chromium/deps/chromium
third_party/siso/cipd/siso ninja -C out/WP07-R1-Coherent chrome browser_tests
```

Expected: build succeeds. Actual: `Build Succeeded`, exit 0.

New browser tests:

```
xvfb-run -a -s "-screen 0 1400x900x24" \
  out/WP07-R1-Coherent/browser_tests --no-sandbox \
  --gtest_filter='SpaceRestoreBrowserTest.*' \
  --test-launcher-jobs=1 --test-launcher-retry-limit=0
```

Expected: 7/7 pass. Actual: 7/7 pass, `SUCCESS: all tests passed.`, exit 0,
121 s.

Pre-fix check for item 3 (after reverting the candidate `SpaceWindowSwitcher`
change and rebuilding):

```
... --gtest_filter='SpaceRestoreBrowserTest.LastActiveSpaceRestoresVisible' ...
```

Expected/actual: PRE_ and main both pass (2/2), confirming the unmodified
switcher already restores the last active Space visible.

Guard suites plus this item's tests and the upstream vertical-tab-region tests:

```
xvfb-run -a -s "-screen 0 1400x900x24" \
  out/WP07-R1-Coherent/browser_tests --no-sandbox \
  --gtest_filter='SpaceLayout*:CommandBar*:CloudStatus*:CloudChromiumProductName*:SpaceProfile*:SpaceInput*:SpaceRestore*:VerticalTabStripRegionView*' \
  --test-launcher-jobs=1 --test-launcher-retry-limit=0
```

Expected: all pass, including `SpaceLayoutLabsOffBrowserTest.WindowIsStock`.
Actual: 107 unique tests OK, 0 failures, 1 pre-existing skip
(`SpaceInputEventHandlerBrowserTest.OSDispatchedInputIsGatedPerSpace`, "Requires
the isolated-X11 XTest helper"), `SUCCESS: all tests passed.`, exit 0, 1903 s.
The full log is `.qa-tmp/sp02-guard.log`.

Patch regeneration and replay check:

```
cd /data/code/cloud-chromium
bash scripts/chromium/macos-source-patch.sh > .qa-tmp/qa.patch \
  && mv .qa-tmp/qa.patch scripts/chromium/macos-source.patch
cd deps/chromium
rm -f /data/code/cloud-chromium/.qa-tmp/qa.index
GIT_INDEX_FILE=/data/code/cloud-chromium/.qa-tmp/qa.index git read-tree f1f1c8b
GIT_INDEX_FILE=/data/code/cloud-chromium/.qa-tmp/qa.index \
  git apply --cached --check /data/code/cloud-chromium/scripts/chromium/macos-source.patch
```

Expected: the patch is regenerated and applies to `f1f1c8b`. Actual: both
succeed (`PATCH-APPLIES-OK`), exit 0. The patch contains
`spaces/space_restore_browsertest.cc`, `cloud_chrome/BUILD.gn`,
`vertical_tab_strip_state.h`, `vertical_tab_strip_state_controller.cc` and
`vertical_tab_strip_region_view.{h,cc}`.

## Unverified

- macOS: the real restart flow with native session restore and window
  activation, Dock/Mission Control behaving as one window while hidden Spaces
  restore, and the traffic-light/toolbar arrangement after restoring collapsed
  and expanded Spaces. Only the Linux Xvfb logic is covered.
- "Restart" here is the harness-driven session restore used by Chromium's own
  session-restore browser tests (fresh process startup against the same user
  data dir with `SessionStartupPref::LAST`), not a user quitting and relaunching
  the packaged app. The harness also appends one command-line `about:blank` tab
  to the restored active window, which the width/pin assertions account for.
- The one skipped guard test is pre-existing (needs an isolated-X11 XTest
  helper) and unrelated to this item.
