# SP-04 Overview edit-mode reorder and tab drop onto a Space tile

Date: 2026-12-10 (commands ran 2026-12-11 UTC)
Platform: Linux x86_64 (container, root, Xvfb `1400x900x24`), Chromium debug
component build `out/WP07-R1-Coherent`.
Revision: outer `main` at
`e60a73ec20d15a853509c3b60b1dac133c0ebbc2`; the `deps/chromium` gitlink is
unchanged at `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`. The fork working tree
holds the uncommitted Cloud Chromium Spaces layout changes plus this item's
changes, and this item's native changes are included in the regenerated
`scripts/chromium/macos-source.patch` (applies cleanly to the pinned `f1f1c8b`,
verified with `git read-tree f1f1c8b` + `git apply --cached --check`).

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
  edit mode reorders the same way; the identical drag outside edit mode
  leaves the order untouched.
- `OverviewTileDropMovesTabBetweenSpaces` — the tile drop target invoked with
  a real drag session (single tab, http(s) URL): the current Space's own tile
  is not droppable (`CanDropTab` false, drop is a no-op), the "+" tile is not
  a drop target at all, and dropping on the other Space's tile moves the tab
  (target gains it and it becomes active; the source loses it; the Space
  order and the one-visible-window invariant are intact).
- `OverviewTileDropTransfersTabAcrossProfiles` — a Space from a second
  profile accepts the drop: the target immediately gains a reopened tab while
  the source tab is still open; after the target commits the transferred URL
  the source tab is closed; still exactly one visible Space.

## Commands and results

```
cd /data/code/cloud-chromium/deps/chromium
third_party/siso/cipd/siso ninja -C out/WP07-R1-Coherent chrome browser_tests
  -> Build Succeeded (last run 1m02.36s incremental; full rebuild ~11 min during iteration)

xvfb-run -a -s "-screen 0 1400x900x24" out/WP07-R1-Coherent/browser_tests \
  --no-sandbox \
  --gtest_filter='SpaceLayoutBrowserTest.EditModeKeyboardReorder:SpaceLayoutBrowserTest.EditModeDragReorder:SpaceLayoutBrowserTest.OverviewTileDropMovesTabBetweenSpaces:SpaceLayoutBrowserTest.OverviewTileDropTransfersTabAcrossProfiles' \
  --test-launcher-jobs=1 --test-launcher-retry-limit=0
  -> 4/4 OK ("SUCCESS: all tests passed"), exit 0

xvfb-run -a -s "-screen 0 1400x900x24" out/WP07-R1-Coherent/browser_tests \
  --no-sandbox \
  --gtest_filter='SpaceLayout*:CommandBar*:CloudStatus*:CloudChromiumProductName*:SpaceProfile*:SpaceInput*' \
  --test-launcher-jobs=1 --test-launcher-retry-limit=0
  -> 72/72 OK ("SUCCESS: all tests passed", 68 pre-existing + 4 new), exit 0

cd /data/code/cloud-chromium && bash scripts/chromium/macos-source-patch.sh \
  > .qa-tmp/qa.patch && mv .qa-tmp/qa.patch scripts/chromium/macos-source.patch
cd deps/chromium && rm -f /data/code/cloud-chromium/.qa-tmp/qa.index && \
  GIT_INDEX_FILE=/data/code/cloud-chromium/.qa-tmp/qa.index git read-tree f1f1c8b && \
  GIT_INDEX_FILE=/data/code/cloud-chromium/.qa-tmp/qa.index git apply --cached --check \
  /data/code/cloud-chromium/scripts/chromium/macos-source.patch
  -> exit 0 ("PATCH_APPLIES_OK")
```

Expected: the reorder updates `GetSpaces()`/overview/Alt+S order with "+"
last, the same-profile drop moves the tab, the cross-profile drop issues the
URL transfer and closes the source tab only after the target confirms, and
the guard suites stay green. Actual: as expected (commands above).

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

## What remains unverified

- macOS: Cmd+Shift+Left/Right reorder from a focused tile, and any
  drag-related behaviour (the drag controller, the Spaces-button hover open
  and the tile drop target are cross-platform code paths exercised on Linux;
  the macOS-specific activation/orderOut side effects are not).
- A real end-to-end OS-level tab drag into the overview under a compositor
  (the tests drive the drop target and the drag session directly, the way the
  upstream split-view and sidebar drop tests do; the full interactive drag
  including the 500 ms Spaces-button hover was not exercised by
  `ui_controls`-driven input).
- Session-lifetime reorder persistence across restart was deliberately not
  implemented (SP-02's mechanism), so nothing to verify there.
- The visual edit-mode/drag affordances (no drag image or drop indicator was
  added) and the RTL mirroring under a real RTL locale are UNVERIFIED.
