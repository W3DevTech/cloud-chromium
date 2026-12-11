# SP-04 Overview edit-mode reorder and tab drop onto a Space tile

Date: 2026-12-10 (commands ran 2026-12-11 UTC; review-fix pass re-ran the
tests the same day)
Platform: Linux x86_64 (container, root, Xvfb `1400x900x24`), Chromium debug
component build `out/WP07-R1-Coherent`.
Revision: outer `main` at
`2b6ea8b5fd55ab453e884383cf567e2d10572f81` (this item's first pass was
committed as `0f07122`); the `deps/chromium` gitlink is unchanged at
`f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`. The fork working tree holds the
uncommitted Cloud Chromium Spaces layout changes plus this item's changes, and
this item's native changes are included in the regenerated
`scripts/chromium/macos-source.patch` (applies cleanly to the pinned `f1f1c8b`,
verified with `git read-tree f1f1c8b` + `git apply --cached --check`).

## Review fixes (2026-12-11, review of `0f07122`)

1. **Error pages no longer confirm a cross-profile transfer** (important).
   `SpaceTabTransfer::DidFinishNavigation`
   (`chrome/browser/cloud_chrome/spaces/space_window_switcher.cc`) confirmed
   on `HasCommitted()` plus `GetLastCommittedURL() == url_`, but a committed
   error page (DNS failure, offline, blocked, and 4xx/5xx responses, which
   commit normally) keeps the requested URL as its last committed URL, so the
   check passed and `CloseSourceIfUnchanged()` closed the tab with the working
   page. The confirmation now additionally requires `!handle->IsErrorPage()`,
   `!handle->IsDownload()` and a 2xx response (when response headers are
   present); an error page or non-2xx commit settles the transfer as
   unconfirmed and the source tab stays open.
2. **The Spaces-button drag-hover timer cannot open the overview after the
   drag ends** (minor). `BrowserView::OpenSpacesOverviewForTabDrag`
   (`chrome/browser/ui/views/frame/browser_view.cc`) re-checks
   `TabDragController::IsActive()` before opening: the 500 ms timer is
   cancelled by `TabDraggingStatusChanged(false)`, which only reaches windows
   that took part in the drag.
3. **The drop target no longer keeps a raw destination window across drag
   updates** (minor). `SpaceOverviewView::SpaceTabDropTarget::destination_`
   (`chrome/browser/ui/views/cloud_chrome/space_overview_view.cc`) is now a
   `base::WeakPtr<BrowserWindowInterface>`, and `HandleTabDrop` re-resolves it
   and bails unless the destination is still a Space
   (`switcher_->IsSpace`) and not delete-scheduled, so a Space that closes
   between the last drag update and the release cannot be used.
4. **Tests strengthened** (minor): the non-http(s) "not a drop target" rule is
   now asserted (`about:blank` drag -> `CanDropTab()` false, drop no-op) and
   the full reordered Alt+S order (`GetSpaces()` == [b,a,c]) is asserted in
   the edit-mode drag test. Five new failure-path tests cover the
   confirmation rule and the failure paths the evidence already listed
   (destination error page, destination HTTP 5xx, destination navigates
   elsewhere, destination tab destroyed, source tab changed since the drop);
   the destination is held in flight with `ControllableHttpResponse` or failed
   with `URLLoaderInterceptor` so every path is deterministic rather than
   "true by construction". The 500 ms Spaces-button hover path still has no
   browser test (see "What remains unverified").

## What changed

All changes are gated on the Space layout (Labs -> Cloud browsing); Labs off is
untouched stock Chromium (the drop hook and the drag-hover timer only run when
`spaces_overview_` exists / the layout is on, and the reorder keys only fire in
the overview's edit mode).

1. **Reorder in edit mode (spec unconfirmed defaults "drag to reorder")**
   - `chrome/browser/cloud_chrome/spaces/space_window_switcher.{h,cc}`:
     `ReorderSpace(window, new_index)` moves a window inside the switcher's
     `order_` (clamped, unknown windows ignored). That vector IS the overview
     order and the Alt+S cycle order, so one call updates both. Session
     lifetime only (persisting through SP-02's restart path was not added).
   - `chrome/browser/ui/views/cloud_chrome/space_overview_view.{h,cc}`:
     - Keyboard: tiles are focusable now (`FocusBehavior::ALWAYS`); in edit
       mode a focused tile handles Ctrl/Cmd+Shift+Left/Right (RTL-mirrored)
       and calls `ReorderTileByWindow(window, ±1)`.
     - Mouse: in edit mode a press on a tile begins a reorder drag
       (`TileView::OnMousePressed/Dragged/Released/CaptureLost` ->
       `ContinueTileDrag`/`EndTileDrag`); the drop target tile is chosen by
       nearest tile centre (`GetTileIndexAtPointInGrid`). Outside edit mode
       the same drag does nothing (the plain click still picks the Space).
     - `ReorderTile(from, to)` calls `ReorderSpace` and mirrors the order into
       the grid with `ReorderChildView` without destroying the dragged tile.
       A `reordering_` flag keeps the switcher's change subscription from
       Rebuilding (and destroying) the tile mid-drag; focus is preserved so
       key-repeat keeps reordering. "+" stays the last grid child.
2. **Tab drop onto a Space tile (spec §5: reuse the tab-transfer path)**
   - `space_overview_view.{h,cc}`: a new `SpaceTabDropTarget`
     (`TabDragTarget` impl) owned by the overview. `OnTabDragUpdated` accepts
     only a single ungrouped tab whose URL is http(s) without embedded
     credentials (the same URL limits as the sidebar's cross-Space drop and
     the command bar Move row); eligibility requires a destination tile that
     is another Space (`GetTileWindowAtPointInScreen` skips the "+" tile).
     Anywhere over the open overview the dragged tab stays attached
     (`GetAttachedContext`) so a release inside the overlay can never tear a
     floating window out from under it; `ShouldMoveAttachedTabs` is false
     while eligible.
   - Same profile: the tab itself moves —
     `controller.DetachTabAtForInsertion(session.source_view_index_)` then
     `target->GetTabStripModel()->InsertDetachedTabAt(count, tab,
     AddTabTypes::ADD_ACTIVE)` (the same detach/insert shape as upstream's
     "Move to another window"; the real drag bookkeeping is respected because
     the detach goes through the drag controller, and the tab model — with
     its TabFeatures — is moved, not destroyed/recreated; a
     destroy/recreate variant was tried first and trips the WebUI embedding
     dangling-raw_ptr guard). Neither window is shown or hidden, so the
     one-visible-Space invariant holds; moving a Space's last tab closes that
     Space through the normal tab-strip path.
   - Different profile: `SpaceWindowSwitcher::TransferTabToSpace(source,
     target, contents)` issues the existing URL-only transfer: the target
     Space's tab list opens the URL (`OpenTab`, foreground), and a new
     `SpaceTabTransfer` (`content::WebContentsObserver` on the destination
     tab) closes the source tab only after the destination commits the
     transferred URL. Failure paths leave the source tab open: a destination
     navigation to a different URL, a destroyed destination, a destroyed or
     deleted source window, or a source tab whose URL changed since the drop
     (the same source-changed rule as the command bar's `MoveTabSource`).
     Settled transfers are erased from the switcher via a posted task so the
     observer is never destroyed inside its own callback. No page state,
     JavaScript state or login migrates (AGENTS-reference transfer limits).
   - The cross-profile request is injectable for tests:
     `SpaceOverviewView::SetTabDropCallbackForTesting` (mirroring the
     sidebar's `SetCrossSpaceDropCallbackForTesting`); the production default
     calls `TransferTabToSpace`.
3. **Drag a tab to the toolbar Spaces button opens the overview (work item 3)**
   - `browser_view.{h,cc}`: `GetTabDragTarget` (called on every drag-update
     iteration for the window under the cursor) now (a) consults the open
     overview's drop target first — the overview overlays the whole window —
     and (b) runs `UpdateSpacesButtonDragHover`: while the Space layout is on,
     an active tab drag (`TabDragController::IsActive`) hovers the visible
     Spaces button, a one-shot timer (`kSpacesOverviewDragOpenDelay`, 500 ms)
     opens the overview without the zoom animation
     (`OpenSpacesOverviewForTabDrag` -> `EnsureSpacesOverview` + `Open(false)`).
     Moving off the button cancels the timer; `TabDraggingStatusChanged(false)`
     also cancels it so a hover that outlives the drag cannot open the
     overview. No overview tab-drop path was implemented from a drag started
     inside the overview itself (the item marks that not required).

## Tests (chrome/browser/cloud_chrome/spaces/space_layout_browsertest.cc)

New `SpaceLayoutBrowserTest` cases (test-only fakes/handlers live in the
file's anonymous namespace, following the existing sidebar-test pattern):

- `EditModeKeyboardReorder` — Ctrl+Shift+Right on a focused tile turns
  [a,b,c] into [b,a,c] in the overview tiles and `switcher()->GetSpaces()`
  (Alt+S order), "+" stays the last grid child, key repeat keeps working on
  the moved tile; Alt+S highlights the Space that is next in the NEW order;
  Ctrl+Shift+Left moves the tile back to first.
- `EditModeDragReorder` — view-level mouse press/drag/release on a tile in
  edit mode reorders the same way in the overview and the full Alt+S order
  (`GetSpaces()` == [b,a,c]); the identical drag outside edit mode leaves the
  order untouched.
- `OverviewTileDropMovesTabBetweenSpaces` — the tile drop target invoked with
  a real drag session (single tab, http(s) URL): the current Space's own tile
  is not droppable (`CanDropTab` false, drop is a no-op), the "+" tile is not
  a drop target at all, a non-http(s) tab (`about:blank`) keeps the tab
  attached but is refused (`CanDropTab` false, drop no-op, tab count
  unchanged), and dropping on the other Space's tile moves the tab (target
  gains it and it becomes active; the source loses it; the Space order and
  the one-visible-window invariant are intact).
- `OverviewTileDropTransfersTabAcrossProfiles` — a Space from a second
  profile accepts the drop: the target immediately gains a reopened tab while
  the source tab is still open; after the target commits the transferred URL
  the source tab is closed; still exactly one visible Space.

Review-fix tests (all deterministic; the destination's transferred navigation
is held in flight with `net::test_server::ControllableHttpResponse` or failed
with `content::URLLoaderInterceptor`, and queued tasks are pumped before each
"stays open" assertion so a wrong close would have had every chance to run):

- `OverviewTileDropTransferDestinationErrorPageKeepsSourceOpen` — the
  destination's request for the transferred URL fails with
  `net::ERR_CONNECTION_REFUSED`; the error page commits the requested URL
  (`HasCommitted` + matching last committed URL, exactly the case the first
  pass got wrong), the transfer settles unconfirmed and the source tab with
  the working page stays open.
- `OverviewTileDropTransferDestinationHttpErrorKeepsSourceOpen` — the
  destination gets a `HTTP/1.1 500` response (commits normally at the same
  URL, not an error page); the 2xx rule keeps the source tab open.
- `OverviewTileDropTransferDestinationNavigatesAwayKeepsSourceOpen` — the
  destination's transferred navigation is held, then cancelled and the tab
  navigates to `/title2.html`; the different committed URL is not a
  confirmation and the source tab stays open.
- `OverviewTileDropTransferDestinationDestroyedKeepsSourceOpen` — the
  destination tab is closed while its transferred navigation is still in
  flight (`WebContentsDestroyed`); the source tab stays open.
- `OverviewTileDropTransferSourceChangedKeepsSourceOpen` — the source tab
  moves to `/title2.html` while the destination's navigation is held, then
  the destination commits the transferred URL successfully; the
  source-changed rule keeps the source tab open even though the transfer
  confirmed.

## Commands and results

```
cd /data/code/cloud-chromium/deps/chromium
third_party/siso/cipd/siso ninja -C out/WP07-R1-Coherent chrome browser_tests
  -> Build Succeeded (review-fix pass: incremental, 1m44s link of
     browser_tests after the production + test edits)

xvfb-run -a -s "-screen 0 1400x900x24" out/WP07-R1-Coherent/browser_tests \
  --no-sandbox \
  --gtest_filter='SpaceLayoutBrowserTest.EditModeKeyboardReorder:SpaceLayoutBrowserTest.EditModeDragReorder:SpaceLayoutBrowserTest.OverviewTileDropMovesTabBetweenSpaces:SpaceLayoutBrowserTest.OverviewTileDropTransfersTabAcrossProfiles:SpaceLayoutBrowserTest.OverviewTileDropTransferDestinationErrorPageKeepsSourceOpen:SpaceLayoutBrowserTest.OverviewTileDropTransferDestinationHttpErrorKeepsSourceOpen:SpaceLayoutBrowserTest.OverviewTileDropTransferDestinationNavigatesAwayKeepsSourceOpen:SpaceLayoutBrowserTest.OverviewTileDropTransferDestinationDestroyedKeepsSourceOpen:SpaceLayoutBrowserTest.OverviewTileDropTransferSourceChangedKeepsSourceOpen' \
  --test-launcher-jobs=1 --test-launcher-retry-limit=0
  -> 9/9 OK ("SUCCESS: all tests passed"), exit 0

xvfb-run -a -s "-screen 0 1400x900x24" out/WP07-R1-Coherent/browser_tests \
  --no-sandbox \
  --gtest_filter='SpaceLayout*:CommandBar*:CloudStatus*:CloudChromiumProductName*:SpaceProfile*:SpaceInput*' \
  --test-launcher-jobs=1 --test-launcher-retry-limit=0
  -> exit 0, "SUCCESS: all tests passed": 82 passed, 0 failed, 1 pre-existing
     skip (SpaceInputEventHandlerBrowserTest.OSDispatchedInputIsGatedPerSpace
     skips itself on Linux: "Requires the isolated-X11 XTest helper");
     68 pre-existing + 4 first-pass + 5 review-fix = 77 runnable SP-04-layout
     cases among them (full log: .qa-tmp/guard-run.log, since cleaned)

cd /data/code/cloud-chromium && bash scripts/chromium/macos-source-patch.sh \
  > .qa-tmp/qa.patch && mv .qa-tmp/qa.patch scripts/chromium/macos-source.patch
  -> regenerated; a split-by-file comparison against the committed patch shows
     exactly four files changed: space_window_switcher.cc,
     space_overview_view.cc, browser_view.cc, space_layout_browsertest.cc
cd deps/chromium && rm -f /data/code/cloud-chromium/.qa-tmp/qa.index && \
  GIT_INDEX_FILE=/data/code/cloud-chromium/.qa-tmp/qa.index git read-tree f1f1c8b && \
  GIT_INDEX_FILE=/data/code/cloud-chromium/.qa-tmp/qa.index git apply --cached --check \
  /data/code/cloud-chromium/scripts/chromium/macos-source.patch
  -> exit 0 ("PATCH_APPLIES_OK")
```

Expected: the reorder updates `GetSpaces()`/overview/Alt+S order with "+"
last, the same-profile drop moves the tab, the cross-profile drop issues the
URL transfer and closes the source tab only after the target *successfully*
confirms (2xx, no error page), every destination-failure and source-changed
path keeps the source tab open, and the guard suites stay green. Actual: as
expected (commands above). The error-page test was also run red/green against
this exact fix: with `DidFinishNavigation` temporarily reverted to the
pre-review check (`HasCommitted` + matching last committed URL only) it fails
with `a->GetTabStripModel()->count()` == 1 (the source tab was closed), and
with the fix restored it passes with the source tab still open (2), so the new
test demonstrably covers the review's important finding.

## Iteration notes (dead ends, recorded for the next person)

- A same-profile move implemented as
  `TabModel::DestroyAndTakeWebContents` + `InsertWebContentsAt` tripped the
  WebUI-embedding dangling-`raw_ptr` guard (`webui_embedding_context.cc`
  tracks the old `TabInterface`); the accepted path moves the existing
  `TabModel` via `InsertDetachedTabAt`.
- The cross-profile transfer's confirm-close is asynchronous; asserting "the
  source tab is still open" only makes sense synchronously right after the
  drop (the target's navigation can commit and close the source before a
  later `RunUntil` observes it).
- `ControllableHttpResponse::Send` writes an EOF-delimited response: without
  `Done()` the navigation never finishes, so every helper that answers a
  controlled request must `Send(...)` then `Done()` (the first version hung
  in `TestNavigationObserver::Wait()`).
- Navigating a tab away while its request is held by a `ControllableHttpResponse`
  hangs (`content::NavigateToURL` never returns, tried with `about:blank` and
  a real URL); calling `WebContents::Stop()` first to cancel the held
  navigation unblocks it. The "destination destroyed" and "source changed"
  tests avoid the issue by closing the tab / navigating the *source* tab
  instead.

## What remains unverified

- macOS: Cmd+Shift+Left/Right reorder from a focused tile, and any
  drag-related behaviour (the drag controller, the Spaces-button hover open
  and the tile drop target are cross-platform code paths exercised on Linux;
  the macOS-specific activation/orderOut side effects are not).
- A real end-to-end OS-level tab drag into the overview under a compositor
  (the tests drive the drop target and the drag session directly, the way the
  upstream split-view and sidebar drop tests do; the full interactive drag
  including the 500 ms Spaces-button hover was not exercised by
  `ui_controls`-driven input). Consequently the drag-hover-open timer has no
  browser test; the review-fix re-check (`TabDragController::IsActive()` in
  `OpenSpacesOverviewForTabDrag`) is exercised only by inspection — the
  static `IsActive()` cannot be forced from a test without a real OS drag.
- Session-lifetime reorder persistence across restart was deliberately not
  implemented (SP-02's mechanism), so nothing to verify there.
- The visual edit-mode/drag affordances (no drag image or drop indicator was
  added) and the RTL mirroring under a real RTL locale are UNVERIFIED.
