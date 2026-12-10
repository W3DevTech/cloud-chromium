# Spaces layout spec (copy of artifact J7N1kTsGfRHoMy8hQELSZe, 10 Dec 2026)

Gate: chrome://settings/labs → Cloud browsing. macOS first, Linux parity. With Cloud browsing off the browser must look exactly like stock Chromium.

## Decisions
- A Space is one browser window owned by one profile; a profile can own many Spaces. `space_registry` and `space_profile_manager` must key Spaces by window, not by profile. Cloud, agent, command bar and tab transfer features keep working per Space.
- Switching to another profile's Space is a seamless window swap: the target takes the current window's exact bounds and is shown and activated; the previous window is hidden, not minimised.
- The icon grid at the top of the sidebar is that Space's pinned tabs: favicon tiles in rows of four, per Space, restored with the session.
- Keep ⋮ and extensions, remove the rail.

## 1. Window chrome and sidebar
- Full-height sidebar; the toolbar starts right of it and sits above the web contents only.
- Top row: macOS traffic lights, sidebar toggle, tab-search icon at the far right. The sidebar is the window drag area.
- Pinned tiles: 4-column grid of rounded tiles (~56×42) with centred favicons; drag between pinned and unpinned as Chromium pinning does.
- Tab list: favicon + one-line title with ellipsis, full-width rounded active highlight, close on hover, scrolls on its own. **New tab sits at the top of the list.**
- Toolbar: back/forward/reload, full-width pill omnibox, pinned extensions + puzzle, ⋮, avatar, round Spaces button last.
- **Web contents sit in a rounded card with a small inset from the window edge.**
- **Sidebar width can be dragged (~200–360 px) and is saved per Space.**

## 2. Collapsed sidebar
- Collapsing hides the sidebar completely; traffic lights and toggle move into the left end of the toolbar; contents take the full width; no icon rail.
- Toggle shortcut ⌘⌥B proposed (taken by Bookmark Manager on macOS; the build uses Ctrl+Alt+B on Linux/Windows and Cmd/Ctrl+Shift+L everywhere — keep that). **The collapsed state is saved per Space.**
- Width animates ~200 ms. **Hovering the left edge while collapsed may peek the sidebar as an overlay (nice to have).**

## 3. Spaces overview
- Full-window overlay in the current window; "N Spaces" header with edit icon; grid of every open Space in every loaded profile, creation order; label = Space name left, profile right; current = grey ring, keyboard/⌥S highlight = accent ring.
- **Thumbnails: visible Space live; hidden Spaces use the last captured frame, taken when swapped away and refreshed in the background no more than once every 30 s.**
- Safari-style zoom animation ~400 ms, none under Reduce Motion. Close with Esc, the Spaces button or the current tile. Footer hint.

## 4. New Space and quick switch
- "+" tile with profile pill and "Create Space with" menu; ⌘N new Space in current profile; hold ⌥/Alt + S quick switch, ⇧S back, release switches, Esc cancels; must not break typing ß.

## 5. Window swap mechanics
- `SpaceWindowSwitcher` owned by the Space browser service; switch matches bounds, fullscreen state and display; hide previous (orderOut on macOS).
- Hidden Space windows stay alive with tabs loaded.
- Dock, ⌘`, Mission Control and the Window menu show one window.
- Closing the last tab of a Space closes that Space and swaps to the most recently used one. **Closing the window (⌘⇧W) asks before closing a Space with more than one tab.**
- **On restart, every Space restores. The last active one is visible and the others stay hidden.**
- **Moving a tab to another Space, by command bar or drag onto a tile, reuses the existing tab-transfer path.**

## Acceptance checks
- Expanded layout matches the target; collapsed shows no rail and **the state survives a restart**; overview with zoom listing Spaces from ≥2 profiles; cross-profile switch at the same frame; + and profile menu; ⌥S cycle/⇧S/release/Esc; **pinned tabs are per Space and survive a restart**; Labs off = stock; existing command bar, cloud Space and tab-transfer tests pass; browser tests cover toggle, overview, cross-profile switch and new Space.

## Unconfirmed defaults
- Edit icon → edit mode: rename (double-click too), **drag to reorder**, × to close. Names default "Space". Grid 4/3/2 columns at ≥1000/≥760/less px. UI follows the browser theme.
