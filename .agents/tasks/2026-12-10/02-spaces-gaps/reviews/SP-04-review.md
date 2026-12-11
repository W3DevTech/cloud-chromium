# SP-04 review (commit 0f07122)

Verdict: needs-fixes (one important). The 4 new browser tests pass when re-run. Labs-off behaviour looks unchanged.

## 1. Cross-profile transfer closes the source tab even when the destination only shows an error page
Severity: important
File: chrome/browser/cloud_chrome/spaces/space_window_switcher.cc:82-90 (`SpaceTabTransfer::DidFinishNavigation`)
What is wrong: it confirms on `handle->HasCommitted()` plus `GetLastCommittedURL() == url_`. A committed error page (DNS failure, offline, blocked, 4xx/5xx interstitial) keeps the requested URL as its last committed URL. The check passes, and `CloseSourceIfUnchanged()` closes the source tab (the tab that holds the working page).
Why: the item and the evidence say the source closes "only after the target confirms" and that failure paths keep it open. A failed load in the target is not a confirmation. The evidence's list of failure paths does not include this one, and no test covers it.
Fix: in `DidFinishNavigation`, ignore the navigation unless `!handle->IsErrorPage()` (and preferably `!handle->IsDownload()` and a 2xx response); treat an error page as `Settle(false)`. Add a browser test that navigates the destination to an error page (for example a closed port or `net::ERR_*` via a test interceptor) and asserts the source tab stays open.

## 2. Hover timer can open the overview after the drag has ended (nit)
Severity: minor
File: chrome/browser/ui/views/frame/browser_view.cc:6032 (`OpenSpacesOverviewForTabDrag`)
What is wrong: the timer callback checks `IsSpaceLayout()` and `spaces_overview_` but not `TabDragController::IsActive()`. The timer is cancelled by `TabDraggingStatusChanged(false)`, which only reaches windows that took part in the drag. If the drag ends within the 500 ms in a window whose status was never notified, the overview can open with no drag running.
Fix: re-check `TabDragController::IsActive()` at the top of `OpenSpacesOverviewForTabDrag`.

## 3. Drop target keeps a raw destination window pointer across drag updates (nit)
Severity: minor
File: chrome/browser/ui/views/cloud_chrome/space_overview_view.cc:~604 (`HandleTabDrop`) and `destination_`
What is wrong: `destination_` is a `raw_ptr` captured in `OnTabDragUpdated`. If that Space closes between the last update and the release, `HandleTabDrop` uses a dangling pointer. The `source == destination` check does not guard this.
Fix: store a `base::WeakPtr<BrowserWindowInterface>`, or re-resolve through `switcher_->IsSpace(destination)` and `IsDeleteScheduled()` before use.

## 4. Test comment overclaims, and tests cover less than the item's wording (nit)
Severity: minor
File: chrome/browser/cloud_chrome/spaces/space_layout_browsertest.cc (comment above `OverviewTileDropMovesTabBetweenSpaces`)
What is wrong:
- The comment says a non-http(s) tab is not a drop target. No assertion covers that.
- In `OverviewTileDropTransfersTabAcrossProfiles`, the "source kept until confirmed" check (`a_tabs->count()==2` right after the drop) is true by construction. It cannot distinguish "waiting for confirmation" from "never closes".
- There is no test for the failure paths the evidence lists (destination navigates elsewhere, destination destroyed, source URL changed).
- `EditModeDragReorder` does not check the Alt+S order, although the item asks for it.
- The 500 ms Spaces-button hover path has no test. The evidence discloses this.
Fix: add the non-http(s) and failure-path cases, and either assert the Alt+S order in the drag test or soften the comments.

## Checked and fine
- Reorder: `ReorderSpace` edits `order_`, which is the overview and Alt+S order. "+" stays last, and `reordering_` stops a Rebuild from destroying the tile being dragged.
- The same-profile drop goes through `DetachTabAtForInsertion` and `InsertDetachedTabAt`. This matches the pattern the split-view drop target uses.
- Observers: `SpaceTabTransfer` is owned by the switcher, and its erase is posted through a `WeakPtr`. This is safe.
- Labs off: the new `BrowserView` code only calls `spaces_button_drag_hover_timer_.Stop()` and `IsSpaceLayout()`-gated paths, and the overview exists only with the Space layout. No stock behaviour change was found.
- Persistence of the order was explicitly marked not done, which the item allows.
