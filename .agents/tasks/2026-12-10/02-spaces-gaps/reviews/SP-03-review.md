# SP-03 review

Both work points are implemented as described, and the Labs-off gating is correct. `MaybeRequestCloseSpaceWindow` checks `IsSpaceLayoutEnabled` first. The `BrowserView` hooks are installed only inside the Space-layout block. I did not run the tests. One real race remains in the thumbnail wake/park logic.

## 1. Switching to a Space mid-capture parks the compositor of the now-visible window (important)
- Severity: important
- File: `chrome/browser/cloud_chrome/spaces/space_window_switcher.cc`, `UpdateKeepLive()` around lines 615-628. The same pattern is in `RefreshDueThumbnails()` around lines 714-720.
- What is wrong: when a Space stops being kept live, `UpdateKeepLive` calls `wake_callback_.Run(window, false)` if a capture is in flight. That call runs `Compositor::SetVisible(false)`. A Space also stops being kept live when it becomes on-screen, because `keep` requires `!IsOnScreen(window)`.
- Failure scenario:
  - A hidden kept-live Space has a refresh capture in flight, so its compositor is woken.
  - The user switches to that Space. `Adopt()` calls `Show()` and then `UpdateKeepLive()`.
  - `UpdateKeepLive` sees `keep == false` and `thumbnail_capture_in_flight == true`, so it parks the compositor of the window that is now visible. The window can stay blank or frozen.
  - Nothing re-wakes the compositor. `OnThumbnailFrame` guards on `!IsOnScreen`, but the abort path in `UpdateKeepLive` does not.
- Why it matters: the window is visible at that point, so the user sees a broken Space. The capture takes up to 5 s and the timer interval is 30 s, so the window is real.
- Expected fix:
  - In the abort path, call `wake_callback_.Run(window, false)` only when `!IsOnScreen(window)`. The visible window's compositor is already owned by the widget.
  - Alternatively, always re-assert visibility from the widget's own visibility.
  - Add a test that switches to a Space while its capture is in flight and checks the compositor is visible afterwards.
- The existing test "switching the Space back on screen stops the timer" does not cover this. It checks the timer and attempt counts, not compositor visibility or capture-in-flight.

## 2. Capturer destroyed inside its own frame callback (minor)
- Severity: minor
- File: `space_window_switcher.cc`, `OnThumbnailFrame()` around lines 789-801.
- What is wrong: it calls `thumbnail_capturer.reset()` from within `BackgroundThumbnailVideoCapturer::OnFrameCaptured`. That tears down the mojo receiver during its own dispatch. The function does not touch members after `got_frame_callback_.Run`, so it is probably safe today, but it is fragile.
- Related: the retained `SkBitmap` shares the pixel ref backed by the shared-memory mapping and `FramePinner`. The cached thumbnail therefore pins a shmem region per hidden Space. Copying the bitmap (`SkBitmap::deepCopy` or `copyTo`) before storing it would avoid that.
- Expected fix: post the reset as a task, and deep-copy the bitmap.

## 3. Dialog tab count and stale window pointer (minor)
- Severity: minor
- File: `space_window_switcher.cc` around lines 433-470.
- What is wrong: `RequestCloseSpace` counts tabs with `TabListInterface` but the dialog text uses `TabStripModel::count()`. They normally agree.
- The deferred `CloseSpace(window)` runs with a raw pointer after the dialog. It is safe only because `IsSpace` looks the pointer up in `state_`. This is fine unless the allocator reuses the address.
- Expected fix: use a `WeakPtr` for the window.
