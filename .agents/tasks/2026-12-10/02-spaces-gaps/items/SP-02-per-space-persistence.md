# SP-02 Per-Space sidebar state and restart restore

Spec: `../spec.md` §1, §2, §5 and the acceptance checks marked bold. Space layout only.

## Work
1. **Sidebar width saved per Space.** Today the width uses the upstream per-window value. Persist it per Space window so it survives restart (session restore window extra data or a per-window pref keyed by the session window id; prefer Chromium session restore — look for how `VerticalTabStripStateController` already stores per-window state, e.g. `SessionService` / `tabs::VerticalTabStripState` / window "extra data"). Clamp 200–360 px.
2. **Collapsed state saved per Space** the same way, and restored on restart.
3. **Restart restore:** with session restore ("Continue where you left off") every Space window restores, the last active one is the only visible window and the others are restored hidden and adopted by `SpaceWindowSwitcher`. Verify current behaviour first with a `PRE_` test; fix what fails.
4. **Pinned tabs per Space survive restart** (should come from session restore; verify with a `PRE_` test across two Spaces with different pins).

## Tests
`PRE_`/main browser test pairs in `space_layout_browsertest.cc` (or a new `space_restore_browsertest.cc` in the same target): width + collapsed per Space across restart; two Spaces (one per profile is fine, or two in one profile) restore with only the last active visible; pinned tabs per Space restored. Labs off unaffected.

## Evidence
`evidence/SP-02-per-space-persistence.md`.
