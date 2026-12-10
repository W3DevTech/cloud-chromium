# Spaces layout behind Labs → Cloud browsing (Linux)

- Date: 2026-12-10
- Platform: Linux x86_64 (local development container), Xvfb 1400×900 with
  openbox, debug component build `out/WP07-R1-Coherent`
- Base: outer `d6fb970`, fork `f1f1c8b` + regenerated
  `scripts/chromium/macos-source.patch`
- Spec: the user's Spaces layout artifact (decisions, specs 1–6, acceptance
  checks, defaults not yet confirmed)

## What changed

All of it applies only to normal, non-incognito windows while Cloud browsing
is on (`chrome://settings/labs`, or `--enable-cloud-browsing`). Labs off is
stock Chromium.

- **Labs off is stock again.** The patch had flipped the upstream
  `kVerticalTabsEnabled` default to true, so Labs-off windows showed vertical
  tabs ([before](before-labs-off-vertical-tabs-regression.png)). The default is
  back to false; the Space layout forces vertical tabs per window instead
  (`VerticalTabStripStateController::ForceVerticalTabsForSpaceLayout`).
- **Full-height sidebar.** The vertical tab strip is the Space sidebar: top row
  with the collapse toggle and tab search, pinned tabs as a 4-column tile grid,
  then the vertical tab list. The toolbar sits to its right.
- **Collapsed = hidden.** Collapsing takes the sidebar to zero width, clips it
  and blocks input to it; there is no icon rail. A sidebar toggle appears at
  the leading edge of the toolbar while collapsed. Ctrl+Alt+B toggles on
  Linux/Windows; the upstream Cmd/Ctrl+Shift+L also works.
- **Spaces rail removed.** `SpaceSidebarHostView` is no longer installed
  ([before](before-labs-on-rail.png)).
- **Spaces button and overview.** A round Spaces button follows ⋮ in the
  toolbar. It opens an in-window overview of every Space window across all
  loaded profiles (`SpaceOverviewView`): "N Spaces" header with edit, live or
  last-captured thumbnails, name left / profile right, current-tile ring,
  "+" tile with a profile pill and "Create Space with …" menu, footer hint.
  Opening zooms the live window into its tile (400 ms, fast-out-slow-in);
  picking zooms the tile back out; no animation under Reduce Motion. Esc, the
  button or the current tile close it.
- **Alt+S quick switch.** Alt+S / Alt+Shift+S move the highlight, releasing Alt
  switches, Esc cancels. Registered only while Cloud browsing is on. On macOS,
  ⌥S is left to a focused text field so ß still types.
- **One window per Space, seamless swap.** `SpaceWindowSwitcher` (owned by the
  Space browser service) tracks eligible windows. Switching gives the target the
  previous window's frame (or maximized state), shows and activates it, and
  hides the other Space windows. Closing the visible Space reveals the most
  recently used one. A tab drag that creates a window is not adopted as a switch.
- **Agent and cloud Spaces stay live while hidden** (user decision, December
  10). A hidden window normally stops rendering. When a hidden Space is
  cloud-paired (it has a native Space binding) or held by an unexpired agent
  lease, the switcher takes a visible capture hold on every tab
  (`WebContents::IncrementCapturerCount`), so its pages keep painting and
  report `document.visibilityState == "visible"`. The holds are released when
  the Space comes back on screen, when the lease ends (lease changes and a 2 s
  refresh re-check) or when the window closes. Such Spaces still appear in the
  overview like any other.
- **Labs description** now mentions the sidebar, the overview and Alt/Option+S.

## Commands and results

```
autoninja -C out/WP07-R1-Coherent chrome browser_tests          # exit 0
xvfb-run browser_tests --no-sandbox --gtest_filter='SpaceLayout*' \
  --test-launcher-jobs=1 --test-launcher-retry-limit=0          # 10/10 passed
xvfb-run browser_tests --no-sandbox --gtest_filter='SpaceLayout*:CommandBar*:\
SpaceProfile*:SpaceInput*:SpaceSidebar*:DevToolsActionExecutor*:\
NativePageRuntime*:SnapshotRefs*' --test-launcher-jobs=1        # 46 run: 28 pass, 1 skipped (needs the isolated-X11 XTest helper), 17 fail (all CommandBarBrowserTest, pre-existing)
```

`--no-sandbox` is required because the container runs as root (as in earlier
evidence). Without it every test aborts in `ZygoteHostImpl::Init`.

New tests (`chrome/browser/cloud_chrome/spaces/space_layout_browsertest.cc`):

| Test | Result |
| --- | --- |
| `SpaceLayoutLabsOffBrowserTest.WindowIsStock` | pass |
| `SpaceLayoutBrowserTest.ExpandedSidebarAndToolbar` | pass |
| `SpaceLayoutBrowserTest.CollapseHidesSidebarAndShowsToolbarToggle` | pass |
| `SpaceLayoutBrowserTest.PinnedTabsUseFourColumnGrid` | pass |
| `SpaceLayoutBrowserTest.OverviewOpensAndCloses` | pass |
| `SpaceLayoutBrowserTest.PlusTileCreatesSpaceAndSwapsWindow` | pass |
| `SpaceLayoutBrowserTest.CrossProfileSpaceSwitch` | pass |
| `SpaceLayoutBrowserTest.AltSQuickSwitch` | pass |
| `SpaceLayoutBrowserTest.AgentSpaceStaysLiveWhileHidden` | pass |
| `SpaceLayoutBrowserTest.AgentLeaseKeepsLocalSpaceLive` | pass |

The two keep-live tests check both sides: a hidden agent Space reports
`visible` and is being captured, an ordinary hidden Space reports `hidden`, and
an agent Space goes back to `hidden` once its lease expires.

### Command bar failures are pre-existing (A/B)

The same 17 `CommandBarBrowserTest` cases fail on the unmodified fork. The
Spaces delta was reverted (tracked files verified identical to
`f1f1c8b` + the committed patch), `browser_tests` rebuilt, the suites run, and
the delta restored and verified byte-identical. In both builds the new Space
window never gets a `CommandBarService`, which matches QA-03 (command bar
inactive) in `.agents/tasks/2026-12-10/01-qa-followups/`.

| Suite | Unmodified fork | With Spaces layout |
| --- | --- | --- |
| `CommandBarBrowserTest` (17) | fail/crash | fail/crash (same set) |
| `SpaceInputEventHandlerBrowserTest` (2 concurrent-Space cases) | pass | failed, then fixed (see below) |
| `SpaceSidebarBrowserTest` rail cases | pass | disabled (rail removed) |

- The two input-handler cases drive a human and an agent Space side by side and
  need both windows visible. The fixture now opts out of the window switcher;
  input fencing is unchanged and the one-visible rule is covered by the new
  layout tests.
- Five `SpaceSidebarBrowserTest` cases (one PRE_) assert the removed rail or the
  old vertical-tabs default. They are `DISABLED_` with a pointer to the new
  tests.

## Screens and recording

- [Labs off: stock window](labs-off-stock.png)
- [Labs on: expanded sidebar](labs-on-expanded.png)
- [Labs on: collapsed, no rail](labs-on-collapsed.png)
- [Overview listing Spaces from two profiles](overview-two-profiles.png)
- [New Space swapped in at the same frame](new-space-swapped-in.png)
- [Recording of the first 8 layout tests](space-layout-browsertests.mp4); the
  two keep-live tests were added after it and are checked through page state,
  not pixels
  (`CC_SPACE_TEST_PAUSE_MS=1800`, `--enable-pixel-output-in-tests`, ffmpeg
  x11grab at 15 fps)

Two defects found in the recording were fixed before these captures: the
overview's Spaces button covered the window caption buttons (now anchored on
the toolbar Spaces button), and the collapsed sidebar still painted an icon
strip past its zero width (now clipped, and asserted in the collapse test).

## Unconfirmed defaults (need the user's confirmation)

- Edit mode: rename (also by double-clicking the name), × to close a Space.
  **Drag to reorder is not built yet.**
- Space names default to "Space" and last for the session only (not persisted).
- Shortcuts: Alt/Option+S and Shift+Alt/Option+S. **Cmd+Opt+B is not used on
  macOS** because it is Bookmark Manager there; Ctrl+Alt+B on Linux/Windows,
  Cmd/Ctrl+Shift+L (upstream) everywhere. ⌘N still opens a stock new window,
  which the switcher adopts as a new Space.
- Grid: 4 columns at ≥1000 px, 3 at ≥760 px, otherwise 2.
- UI follows the browser theme.
- New tab stays below the tab list (upstream position), not at the top.
- Sidebar width uses the upstream per-window width and 200–360 px clamp.

## Not done / follow-ups

- Keep-live is verified on Linux only. The cloud-paired path (native Space
  binding) is covered by the same code as the lease path but has no dedicated
  test. Kept-live Spaces use GPU and CPU while hidden.
- `SpaceRegistry` stays profile-keyed; the window-level model sits on top in
  `SpaceWindowSwitcher`. Rekeying the registry by window is a follow-up.
- Web contents are not yet inset in a rounded card.
- Hidden-Space thumbnails are captured when the overview opens and when a Space
  is swapped away; the 30 s background refresh is not built.
- Cmd+Shift+W confirmation for multi-tab Spaces is not built.
- Restoring all Spaces with only the last active one visible relies on the
  switcher's single-visible enforcement at startup; not separately tested.
- macOS-only behaviour (orderOut, Dock, Cmd+`, Mission Control, Window menu, ⌥
  release via flagsChanged, fullscreen) needs the CI macOS build.
- Cloud browsing is still per profile. Creating a Space in a profile whose Labs
  pref is off opens a stock window there that is not part of the Space swap; a
  browser-wide Labs switch is a follow-up.
