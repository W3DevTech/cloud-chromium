# SP-01 Rounded content card, new tab at the top, hover peek

Spec: `../spec.md` §1 and §2. Space layout only (Labs on); Labs off stays stock.

## Work
1. **Rounded content card.** In the Space layout the web contents area (contents container incl. devtools/side panel docking) is drawn as a rounded card with a small inset (≈8 px right/bottom, 0 next to the sidebar when expanded, 8 px left when collapsed) and corner radius ≈10 px, on the toolbar/frame colour. Use Chromium's existing rounded-contents machinery if the pinned fork has it (search for `RoundedCorners`, `contents_container_view`, `kSideBySide` / `ContentsContainerOutline`); otherwise clip the contents' layer with rounded corners (`ui::Layer::SetRoundedCornerRadius` + `SetIsFastRoundedCorner`). Must not break fullscreen (no inset/rounding in fullscreen).
2. **New tab at the top of the tab list.** In the Space layout, the vertical tab strip's "New tab" button sits above the unpinned tab list (below the pinned grid), and the new tab opens at the top of the unpinned tabs (index right after pinned tabs). Stock (Labs off) keeps upstream placement.
3. **Hover peek (nice to have).** While collapsed, hovering the window's left edge (≈6 px strip) for ~250 ms shows the sidebar as an overlay above the contents (no relayout); leaving it hides it. Skip under Reduce Motion animation but keep the function. Clicking the toggle in the peek expands normally.

## Tests (browser_tests, extend `chrome/browser/cloud_chrome/spaces/space_layout_browsertest.cc`)
- Card: contents view layer has the expected rounded corners/inset in the Space layout, none with Labs off, none in fullscreen.
- New tab: button is above the tab list; `chrome::NewTab` / the button inserts at the first unpinned index; Labs off unchanged.
- Peek: simulated hover at the left edge while collapsed shows the overlay; moving away hides it; layout width unchanged.

## Evidence
`evidence/SP-01-card-newtab-peek.md` and screenshots are a plus (the orchestrator records screens later).
