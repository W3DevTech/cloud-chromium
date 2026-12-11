# SP-01 review

Verdict: ok. All three work points are implemented. The 6 new tests pass when I run them (6/6). Labs off is unchanged: the card code, the new-tab button and the peek strip are all gated on `vertical_tab_strip_region_view()->space_layout()`. In the Labs-off layout path, `space_content_card_applied_` stays false, so the stock glass branch runs as before.

## 1. minor: `chrome::NewTab` insert index is computed from the wrong browser
`browser_commands.cc`, in `NewTab`. `insert_index` comes from `browser`'s model. In the `kFeatureTabStrip`-unsupported path the tab is added to `displayer_browser`, which may be a different window. The index is then wrong for that window. It is probably clamped by the model, but it is not meaningful. Fix: compute the index from `displayer_browser`, or keep -1 on that path.

## 2. minor: peek tests do not cover "click the toggle in the peek"
`space_layout_browsertest.cc:530`. The item says clicking the toggle in the peek expands normally. That path (`UpdateSpaceSidebarPeek` calling `HideSpacePeek` once the controller is no longer collapsed) has no test. The test also drives `OnMouseEntered`/`OnMouseExited` directly, so it never checks the 6 px strip bounds (`browser_view.cc:6083`) or that the overlay is above the contents in z-order. It only checks `sidebar->width() > 0`. This is partly disclosed in the evidence, which says real hover is unverified. Fix: add a test that clicks the toggle while peeking and asserts the expanded state. Add a hit-test at x=3 and a z-order check.

## 3. minor: `TabStripView::SetSpaceLayout(true)` returns silently if the browser is null
`tab_strip_view.cc:~490-505`. The stock bottom new-tab button is already hidden at that point, so the strip would have no new-tab button. Practically unreachable, because the region attaches the strip after the controller exists. A `CHECK` or a fallback to showing the stock container would be safer.

## 4. minor (nit): the card test does not check the backdrop colour
`space_layout_browsertest.cc:423`. The evidence says the inset paints `kColorToolbar`, but the test does not assert it. That claim is not tested.

## Evidence vs. code
The evidence claims match the code. The unverified items (macOS hover, Reduce Motion, RTL, fractional scale) are disclosed honestly. I did not re-run the 63-test guard suite. The workflow told me to run only the targeted tests.
