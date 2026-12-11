# SP-03 Background thumbnail refresh and ⌘⇧W close confirmation

Date: 2026-12-10 (commands ran 2026-12-11 UTC, review fixes re-ran 2026-12-11 UTC)
Platform: Linux x86_64 (container, root, Xvfb `1400x900x24`), Chromium debug
component build `out/WP07-R1-Coherent`.
Revision: outer `main` at
`271997b3310745e7a1ed5f482d99c66f5db68791` (item first landed at
`606ac2247c36cc2a9d40e590f177e83bb1074c40`; the review fixes below are
uncommitted on top); the `deps/chromium` gitlink is
unchanged at `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`. The fork working tree
holds the uncommitted Cloud Chromium Spaces layout changes plus this item's
changes, and this item's native changes are included in the regenerated
`scripts/chromium/macos-source.patch`.

## What changed

All changes are gated on the Space layout (Labs -> Cloud browsing); Labs off is
untouched stock Chromium.

1. **Background thumbnail refresh (spec §3)** — `chrome/browser/cloud_chrome/spaces/space_window_switcher.{h,cc}`
   - `SpaceWindowSwitcher` now owns the refresh: a `base::RepeatingTimer`
     (`thumbnail_refresh_timer_`) that fires every
     `kSpaceThumbnailRefreshInterval` (30 s). Each `SpaceState` gains
     `last_thumbnail_refresh`, a one-shot `thumbnail_capturer`, and
     `thumbnail_refresh_updates` bookkeeping.
   - Eligibility = hidden (`!IsOnScreen`) **and** kept live (`IsKeptLive`, i.e.
     the agent/cloud capture holds from `UpdateKeepLive`). Ordinary hidden
     Spaces are never woken: no capture attempt, no timer started for them.
     `UpdateKeepLive` starts/stops the timer via `SyncThumbnailRefreshTimer()`:
     it stops when no Space is eligible (also re-checked on every tick), and
     when a Space stops being kept live its capture is aborted and its
     compositor parked again.
   - One capture per eligible Space per interval: `RefreshThumbnail()` skips
     Spaces captured within `thumbnail_refresh_interval_` (the swap-away
     capture is timestamped in `Adopt()`, so a freshly hidden Space is not
     re-captured), and a `thumbnail_capture_in_flight` guard prevents
     overlapping captures. A 5 s watchdog abandons a renderer that never hands
     over a frame and parks the Space again.
   - Capture target: the hidden window's *window-level* frame is gone while
     hidden (the ui::Compositor is parked by `WindowTreeHost::
     UpdateCompositorVisibility(false)` and `DelegatedFrameHost` evicts the
     frame), so window-layer `CaptureWidgetFrame` and
     `RenderWidgetHostView::CopyFromSurface` both stall for a hidden Space
     (verified experimentally, see "Dead ends" below). The refresh therefore
     captures the Space's still-live **renderer surface** with the upstream
     `BackgroundThumbnailVideoCapturer` (`chrome/browser/ui/thumbnails/`),
     the same viz frame-sink video-capture path Chrome uses for background-tab
     previews: `SetThumbnailRefreshIntervalForTesting`-independent, one frame
     via `Start()` + `RequestRefreshFrame()` (new public method on that
     class), then `Stop()`. The bitmap lands in the existing switcher
     thumbnail cache (`SetThumbnail` slot read by `SpaceOverviewView::TileView`
     via `GetThumbnail`), and `NotifyChanged()` rebuilds an open overview so
     the tile shows the fresh frame.
   - Waking: hiding a native window parks its compositor, which also pauses
     BeginFrames for the renderer, so a capture needs the compositor visible.
     `SpaceWindowSwitcher::SetWakeHiddenSpaceCallback` lets the UI layer do it
     platform-neutrally (`views::Widget::GetLayer()->GetCompositor()->
     SetVisible(true)`); `BrowserView` installs it. The compositor is woken
     only around a capture (before `Start()`, parked again in the frame
     callback once the capture finishes, and in `UpdateKeepLive`/watchdog
     abort paths). The native window stays hidden: `Widget::IsVisible()` still
     reports false and no window appears on screen.
   - `SetThumbnailRefreshIntervalForTesting(base::TimeDelta)` restarts a
     running timer with the test interval; test counters
     (`thumbnail_refresh_attempts_for_testing`,
     `thumbnail_refresh_updates_for_testing`,
     `is_thumbnail_refresh_running_for_testing`) expose attempts, completed
     captures and timer state.
   - `chrome/browser/cloud_chrome/BUILD.gn`: `spaces` gains
     `//chrome/browser/ui/thumbnails`.

2. **⌘⇧W / Ctrl+Shift+W confirmation (spec §5)**
   - `SpaceWindowSwitcher::RequestCloseSpace(window)` returns whether it
     handled the request: non-Space windows return false (caller keeps the
     stock path); a Space with ≤1 tab closes directly via the existing
     `CloseSpace()`; a Space with more than one tab asks first. One
     confirmation is pending per window (`closing_confirmations_` guards a
     double ⌘⇧W); `OnBrowserClosed` clears it.
   - The dialog is the standard window-modal `MessageBoxDialog::Show` (views;
     native message box on platforms where views is unavailable) with
     title "Close Space", message "Close this Space and its N tabs?"
     (N = live tab count), buttons **Cancel** / **Close Space**
     (`MESSAGE_BOX_TYPE_QUESTION`). It is shown by a
     `SetCloseConfirmationCallback` installed by `BrowserView` next to the
     existing will-hide thumbnail wiring, so the `spaces` target keeps no
     views dependency. Accepting runs the closure that closes the window via
     `CloseSpace()`, and the switcher's `OnBrowserClosed` reveal puts the most
     recently used Space in its place; declining closes nothing.
   - Test hooks: `SetCloseConfirmationResponseForTesting(optional<bool>)`
     auto-accepts/declines without showing a dialog (nullopt restores the real
     dialog) and `close_confirmation_count_for_testing()` counts confirmations
     requested.
   - Wiring (both dispatch paths of the Close Window command):
     `BrowserCommandController`'s `IDC_CLOSE_WINDOW` case and the
     `kActionCloseWindow` action (`browser_actions.cc`) now call the new
     `chrome::MaybeRequestCloseSpaceWindow(browser)` (`browser_commands.{h,cc}`)
     and fall back to `chrome::CloseWindow` when it returns false. The helper
     gates on `cloud_chrome::IsSpaceLayoutEnabled(profile)` first, so Labs-off
     sessions never touch the switcher at all.

## Review fixes (2026-12-11)

Addressed all three findings from `.qa-tmp/prompts/SP-03-review-findings.md`:

1. **Important — switching to a Space mid-capture parked the now-visible
   window.** The abort path in `UpdateKeepLive()` invoked
   `wake_callback_.Run(window, false)` (`Compositor::SetVisible(false)`)
   whenever a capture was in flight, including when the window stopped being
   kept live *because it became on-screen*. `Adopt()` shows the target and then
   calls `UpdateKeepLive()`, so switching to a Space while its background
   capture was in flight parked the compositor of the freshly shown window,
   which stayed blank with nothing left to re-wake it. Fixed by parking only a
   window that is still hidden (`!IsOnScreen(window)`): a visible window's
   compositor belongs to the widget. Applied the same guard to the watchdog
   abort in `RefreshDueThumbnails()`. New regression test
   `SpaceLayoutBrowserTest.SwitchToSpaceMidCaptureKeepsCompositorVisible`
   simulates an in-flight capture for a hidden Space
   (`SetThumbnailCaptureInFlightForTesting`), switches to it, and asserts the
   window's `ui::Compositor::IsVisible()` is true afterwards (it was false with
   the old abort path).
2. **Minor — capturer destroyed inside its own frame callback + shmem pin.**
   `OnThumbnailFrame()` now moves the finished `BackgroundThumbnailVideoCapturer`
   out of the Space state and destroys it via
   `SequencedTaskRunner::DeleteSoon` on the next task instead of resetting it in
   place during `OnFrameCaptured`. The frame is now deep-copied
   (`tryAllocPixels` + `readPixels`) before it is stored, so the cached
   thumbnail owns its pixels instead of retaining the capture's
   shared-memory mapping and `FramePinner`.
3. **Minor — dialog tab count and stale window pointer.** The deferred close
   after the dialog now carries a
   `base::WeakPtr<BrowserWindowInterface>` and re-checks
   `IsSpace(window.get())` before closing, so a freed window whose address the
   allocator reused can never be closed. The dialog text now counts with
   `TabListInterface::From(window)->GetTabCount()` in `browser_view.cc`, the
   same source `RequestCloseSpace` uses, so the number shown always matches the
   number that decided to ask.

## Tests added (`chrome/browser/cloud_chrome/spaces/space_layout_browsertest.cc`)

- `SpaceLayoutBrowserTest.HiddenKeptLiveSpaceThumbnailRefreshesInBackground`:
  with a test-short interval (`SetThumbnailRefreshIntervalForTesting(100 ms)`)
  a hidden, kept-live Space gets a refresh attempt, the timer runs, and after
  the hidden page paints (`ExecJs` body background change) the capture lands in
  the cache (`thumbnail_refresh_updates_for_testing >= 1`,
  `GetThumbnail` non-null); switching the Space back on screen stops the timer
  and no further attempts happen.
- `SpaceLayoutBrowserTest.SwitchToSpaceMidCaptureKeepsCompositorVisible`
  (review fix 1): a hidden kept-live Space with a simulated in-flight capture is
  switched to; its window becomes visible and its widget compositor stays
  visible, and the aborted capture's in-flight marker is cleared.
- `SpaceLayoutBrowserTest.OrdinaryHiddenSpaceIsNotCapturedInBackground`: an
  ordinary hidden Space gets no attempts and no running timer even after
  several interval chances with a 50 ms hook.
- `SpaceLayoutBrowserTest.CloseWindowCommandConfirmsMultiTabSpace`: a two-tab
  Space shows the confirmation (count 1) and declines keep it open and visible;
  accepting closes it and reveals the most recently used remaining Space with
  exactly one visible window.
- `SpaceLayoutBrowserTest.CloseWindowCommandClosesSingleTabSpaceDirectly`: a
  one-tab Space closes directly even with the auto-response set to decline
  (count stays 0).
- `SpaceLayoutLabsOffBrowserTest.CloseWindowIsStockWithoutConfirmation`: with
  Labs off, Ctrl+Shift+W (`chrome::ExecuteCommand(IDC_CLOSE_WINDOW)`) closes
  the two-tab stock window directly.

## Commands and results

Build (exit 0, "Build Succeeded"):

```
cd /data/code/cloud-chromium/deps/chromium &&
third_party/siso/cipd/siso ninja -C out/WP07-R1-Coherent chrome browser_tests
```

New tests (review-fix run: exit 0, "SUCCESS: all tests passed.", 6/6, 97 s):

```
cd /data/code/cloud-chromium/deps/chromium && xvfb-run -a -s "-screen 0 1400x900x24" \
out/WP07-R1-Coherent/browser_tests --no-sandbox \
--gtest_filter="SpaceLayoutBrowserTest.HiddenKeptLiveSpaceThumbnailRefreshesInBackground:SpaceLayoutBrowserTest.SwitchToSpaceMidCaptureKeepsCompositorVisible:SpaceLayoutBrowserTest.OrdinaryHiddenSpaceIsNotCapturedInBackground:SpaceLayoutBrowserTest.CloseWindowCommandConfirmsMultiTabSpace:SpaceLayoutBrowserTest.CloseWindowCommandClosesSingleTabSpaceDirectly:SpaceLayoutLabsOffBrowserTest.CloseWindowIsStockWithoutConfirmation" \
--test-launcher-jobs=1 --test-launcher-retry-limit=0
```

Guard suites (review-fix run: exit 0, "SUCCESS: all tests passed.", 78/78,
1629 s — the suite grew with the SP-04/SP-05 tests committed since the first
run; includes all six SP-03 tests):

```
... --gtest_filter="SpaceLayout*:CommandBar*:CloudStatus*:CloudChromiumProductName*:SpaceProfile*:SpaceInput*" \
--test-launcher-jobs=1 --test-launcher-retry-limit=0
```

Adjacent suites (review-fix run: exit 0, "SUCCESS: all tests passed.", 45/45,
616 s; includes the SP-02 restart pairs and the upstream `ThumbnailTabHelper*`
suite that covers the capturer class used here):

```
... --gtest_filter="SpaceRestore*:VerticalTabStripRegionView*:ThumbnailTabHelper*" \
--test-launcher-jobs=1 --test-launcher-retry-limit=0
```

Patch regeneration and apply check (exit 0, "PATCH APPLIES"; the
`unable to normalize alternate object path` lines are a pre-existing stale
alternates warning):

```
cd /data/code/cloud-chromium &&
bash scripts/chromium/macos-source-patch.sh > .qa-tmp/qa.patch &&
mv .qa-tmp/qa.patch scripts/chromium/macos-source.patch &&
cd deps/chromium && rm -f /data/code/cloud-chromium/.qa-tmp/qa.index &&
GIT_INDEX_FILE=/data/code/cloud-chromium/.qa-tmp/qa.index git read-tree f1f1c8b &&
GIT_INDEX_FILE=/data/code/cloud-chromium/.qa-tmp/qa.index git apply --cached --check \
  /data/code/cloud-chromium/scripts/chromium/macos-source.patch
```

Expected vs actual: every run above matched its expectation; no failures and
no test-process hangs in the final runs.

## Dead ends verified on the way (documented so nobody repeats them)

- `CaptureWidgetFrame` (window-layer `CopyOutputRequest`) never completes for a
  hidden window: `aura::Window::Hide` sets the root layer invisible and the
  compositor stops drawing, so copy requests on the subtree are never gathered.
- `content::RenderWidgetHostView::CopyFromSurface` on the hidden Space's page
  returns `CopyFromSurfaceError::kTimeout` (5 s) even for a kept-live page:
  `DelegatedFrameHost` evicts the frame when the view is hidden and the parked
  compositor pauses BeginFrames, so the renderer submits no frame.
- `BackgroundThumbnailVideoCapturer` alone also times out: same compositor
  parking. Waking `ui::Compositor::SetVisible(true)` for the hidden Space's
  widget is what makes the renderer produce and the viz capture pipeline pull a
  frame (this is the shipped mechanism, scoped to kept-live Spaces and the
  capture window).

## Unverified

- macOS: ⌘⇧W accelerator and menu dispatch into the new path, the native
  (`ShowMessageBoxCocoa`) dialog presentation, and whether an orderOut'd
  window's compositor parks the same way (the wake hook is generic
  `views::Widget::GetLayer()->GetCompositor()` code, but no macOS run was
  possible). Linux/Xvfb evidence only for all of these.
- The mid-capture switch fix (review finding 1) is exercised on Linux with the
  `SetThumbnailCaptureInFlightForTesting` hook rather than a real timed viz
  capture; on macOS the same `ui::Compositor::SetVisible` path is used but the
  orderOut compositor timing was not run.
- The real 30 s cadence is exercised only via the test hook (a 30 s browser
  test would be impractical); the interval constant is
  `kSpaceThumbnailRefreshInterval = 30 s`.
- Visual quality of refreshed tiles: the background capture is of the page
  (contents) rather than the full window frame captured at swap-away, so a
  refreshed hidden-Space tile shows the page without browser chrome. The
  overview draws it stretched into the same tile bounds; no design review on
  a real screen.
- The window-modal dialog's interaction with a Space that is switched away
  while the dialog is open, and beforeunload/download warnings racing the
  confirmation, are unexercised.
- Closing a Space window through the title-bar X button (not the ⌘⇧W command
  path) intentionally does not confirm; that is per the item's scope and
  unverified on any platform's native window manager.
