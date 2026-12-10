# SP-04 Reorder Spaces in edit mode and drop a tab onto a Space tile

Spec: `../spec.md` unconfirmed defaults (drag to reorder) and §5 (moving a tab to another Space by drag onto a tile reuses the tab-transfer path).

## Work
1. **Reorder.** In the overview's edit mode, tiles can be dragged to reorder (mouse drag; also keyboard: Ctrl/Cmd+Shift+Left/Right on a focused tile). The order is the overview order and Alt+S cycle order; keep it in `SpaceWindowSwitcher` (session-lifetime is acceptable; persisting with SP-02's mechanism if easy). "+" stays last.
2. **Tab drop onto a tile.** While the overview is open (or opened by dragging a tab to the toolbar Spaces button), dropping a dragged tab onto another Space's tile moves the tab to that Space through the **existing** cloud_chrome tab-transfer path (find it: search `TabTransfer`, `MoveTabToSpace`, `cross_space`, the command bar "Move" action, `space_sidebar` drop handling). Same profile: move the tab (`TabStripModel` detach/insert). Different profile: the transfer path reopens the URL in the target (no live state/login migration — see AGENTS-reference transfer limits) and the source tab closes only after the target confirms. Keyboard alternative is the command bar.
3. If dragging a tab onto the overview is not feasible with the current tab-drag controller, implement drop on the tile from a drag started inside the overview's own tab list is NOT required; instead support: drag tab → hover toolbar Spaces button ~500 ms → overview opens → drop on tile. Document what is supported.

## Tests
- Reorder via the keyboard path and via simulated drag (view-level events) changes `GetSpaces()` order and Alt+S order; "+" last.
- Drop: invoke the tile drop handler with a tab from Space A (same profile) → tab moves to Space B; cross-profile → transfer request issued (reuse the existing transfer test fakes), source tab kept until confirmed.

## Evidence
`evidence/SP-04-reorder-and-tab-drop.md`.
