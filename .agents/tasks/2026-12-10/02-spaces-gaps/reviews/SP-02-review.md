# SP-02 review: no important findings

All 7 SpaceRestoreBrowserTest tests re-run and pass. Labs-off: the clamp is only reached via ForceVerticalTabsForSpaceLayout (space-layout gated in browser_window_features.cc:655) and OnResize uses space_layout_; stock bounds unchanged.

## Minor 1: evidence claim about session write-back is inaccurate
vertical_tab_strip_state_controller.cc:195-198, :398. ForceVerticalTabsForSpaceLayout runs while browser_collection_observation_ is still observing, so UpdateSessionService() skips the write. The clamped value reaches the session only on the next change (the profile pref is written). Harmless because it is re-clamped on every restore. Fix: soften the evidence wording.

## Minor 2: tests do not cover in-range persistence, and the clamp test overstates
space_restore_browsertest.cc: the PRE test sets 500/150 (out of range) directly through the controller. Only restore-time clamping is proven; an in-range per-Space value (e.g. 250 vs 320) is never checked. The comment "the clamp is persisted" on SidebarWidthClampsToSpaceBounds is not asserted against the session. Fix: add an in-range pair.

## Minor 3: new Spaces inherit the last-changed profile-wide width/collapse
Upstream UpdatePrefService writes kVerticalTabsCollapsedState/UncollapsedWidth; a freshly created Space reads them. Per-window session restore is correct, but a new Space starts with the last-edited Space's state. Not disclosed in evidence.

## Minor 4: evidence/test mismatch and order assumption
Evidence names the pins "chrome://version + one more"; the test uses version + credits. LastActiveSpaceRestoresVisible assumes GetSpaces() order equals creation order after restore.
