# SP-01 Rounded content card, new tab at the top, hover peek

Date: 2026-12-10
Platform: Linux x86_64 (container, root, Xvfb `1400x900x24`), Chromium debug
component build `out/WP07-R1-Coherent`.
Revision: outer `main` at `773383b2d94aa9c4074a2558f9e026c207937ed2` (the
checkout also carried concurrent site/launcher work by another agent); the
`deps/chromium` gitlink is unchanged at `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`
and the fork working tree holds the uncommitted Cloud Chromium changes plus
this item's changes. Native changes ship through the regenerated
`scripts/chromium/macos-source.patch`.

## What changed

All changes are gated on the Space layout (Labs -> Cloud browsing). Labs off
stays stock Chromium.

1. **Rounded content card** (`chrome/browser/ui/views/frame/layout/browser_view_tabbed_layout_impl.{h,cc}`)
   - The `MultiContentsView` (which contains the contents container, docked
     devtools and side-panel docking) is inset 8 px from the trailing and
     bottom window edges, flush (0) with the expanded sidebar, and inset 8 px
     on the leading edge when the sidebar is collapsed.
   - All four corners use radius 10 through the existing rounded-contents
     machinery: `MultiContentsView::SetBackgroundRadii` ->
     `ContentsContainerView::SetRoundedCorners` (devtools/contents scrims,
     contents native view radii, outline). The exposed inset paints the
     widget background (`kColorToolbar`).
   - Fullscreen (`kFullscreen` / `kFullscreenWithToolbar`) removes both the
     inset and the radii; leaving fullscreen restores the card. RTL flips the
     single-sided inset.

2. **New tab at the top of the tab list**
   - `TabStripView` (`tab_strip_view.{h,cc}`, `tab_strip_view_layout.cc`) gains
     a Space-layout-only `shared::NewTabButton` laid out between the pinned grid
     (and collapsed separator) and the unpinned scroll view. Its callback calls
     `chrome::NewTab` directly instead of the stock action, so it does not open
     the command bar.
   - `VerticalTabStripRegionView::SetSpaceLayout(true)` hides the stock
     bottom-of-strip new-tab container and applies the button to the tab strip
     (also when the strip is attached after `SetSpaceLayout`).
   - `chrome::NewTab` (`browser_commands.cc`) inserts at
     `TabStripModel::IndexOfFirstNonPinnedTab()` in the Space layout (right
     after the pinned tabs); stock keeps `-1`.

3. **Hover peek (nice to have)** (`browser_view.{h,cc}`,
   `vertical_tab_strip_region_view.{h,cc}`)
   - A 6 px leading-edge hover view exists only in the Space layout, visible
     only while the sidebar is collapsed and the window is not fullscreen. It
     is a hover target only; it does not change the window layout.
   - Resting on it for 250 ms widens the sidebar region over the contents
     (after `LayoutSuperclass`, so the contents do not re-layout), re-enables
     its events and shows the expanded presentation. Leaving the sidebar hides
     it again and restores the collapsed state. The peek has no animation, so
     Reduce Motion has nothing to skip while the function remains.

## Commands and results

Build (incremental, after the source changes):

```
cd /data/code/cloud-chromium/deps/chromium
third_party/siso/cipd/siso ninja -C out/WP07-R1-Coherent chrome browser_tests
```

Expected: build succeeds. Actual: `Build Succeeded`, exit 0.

New/changed browser tests:

```
xvfb-run -a -s "-screen 0 1400x900x24" \
  out/WP07-R1-Coherent/browser_tests --no-sandbox \
  --gtest_filter='SpaceLayoutBrowserTest.ContentsAreARoundedCard:SpaceLayoutBrowserTest.ContentsCardRemovedInFullscreen:SpaceLayoutBrowserTest.NewTabButtonSitsAboveTheTabListAndInsertsAfterPinned:SpaceLayoutBrowserTest.CollapsedSidebarPeeksOnEdgeHover:SpaceLayoutLabsOffBrowserTest.ContentsAreStock:SpaceLayoutLabsOffBrowserTest.NewTabKeepsStockPlacement' \
  --test-launcher-jobs=1 --test-launcher-retry-limit=0
```

Expected: 6/6 pass. Actual: 6/6 pass, exit 0. The new tests assert:
- expanded card: corner radii 10, right/bottom inset 8, leading edge flush
  with the sidebar; collapsed: leading inset 8;
- fullscreen: radii empty and bounds flush with the window; leaving restores;
- Labs off: radii empty, bounds flush, no peek strip;
- new tab button sits below the pinned scroll view and above the unpinned
  scroll view; `chrome::NewTab` and the button both activate index 2 with two
  pinned tabs (first unpinned index), while Labs off appends at the end;
- hover peek: the strip is visible while collapsed, hovering it (after the
  delay) shows the sidebar overlay (width > 0) while the controller still says
  collapsed and the contents bounds are byte-identical; leaving hides it and
  restores width 0 with unchanged contents bounds.

Guard suites (the orchestrator also runs these):

```
xvfb-run -a -s "-screen 0 1400x900x24" \
  out/WP07-R1-Coherent/browser_tests --no-sandbox \
  --gtest_filter='SpaceLayout*:CommandBar*:CloudStatus*:CloudChromiumProductName*:SpaceProfile*:SpaceInput*' \
  --test-launcher-jobs=1 --test-launcher-retry-limit=0
```

Expected: all pass. Actual: 63/63 pass (`SUCCESS: all tests passed.`), exit 0,
1323 s. `SpaceLayoutLabsOffBrowserTest.WindowIsStock` and
`CommandBarBrowserTest.NewTabCommandOpensBarInsteadOfBlankTab` still pass, so
Labs off stays stock and Ctrl+T still opens the command bar.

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
succeed (`PATCH-APPLIES-OK`), exit 0. No new files were added outside the
`cloud_chrome` directories, so the script needed no extension.

## Unverified

- macOS: real mouse hover over the leading edge (the test drives
  `OnMouseEntered`/`OnMouseExited` directly), the native traffic-light/toolbar
  interaction, macOS fullscreen (`kFullscreenWithToolbar`), Reduce Motion, and
  the visual result of the card/peek. Linux only covers the view/layer/bounds
  logic.
- The peek shows the expanded presentation by widening the region after layout
  (no animation); its exact visual polish against the target artifact was not
  recorded here.
- The card's scrollbar/status-bubble placements at fractional display scaling
  and RTL were not exercised (Linux run is 1.0x LTR).
