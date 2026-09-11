# WP-10 — Primary sidebar navigation

User requirement: an Arc-like sidebar is the primary navigation, not an optional secondary panel. Parent: [M02](../modules/02-spaces.md). Extend Chromium's existing vertical tabs before inventing a parallel tab UI.

## Existing source at W3Dev pin

Paths below are relative to the future fork; existence/header relationships were checked at `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`.

| Existing file / class | Reuse / extension responsibility |
| --- | --- |
| `chrome/browser/ui/tabs/vertical_tab_strip_state_controller.*` / `tabs::VerticalTabStripStateController` | Mode, collapse/width behavior and observer state; inspect registration/defaults to enable vertical navigation in our product |
| `chrome/browser/ui/tabs/tab_strip_prefs.cc`, `features.h` | Existing enabled/collapse/width/hover preferences and vertical-tab feature parameters |
| `chrome/browser/ui/views/frame/vertical_tab_strip_region_view.*` / `VerticalTabStripRegionView` | Primary region, accessibility/focus, resize/hover lifecycle and containers |
| `chrome/browser/ui/views/tabs/vertical/vertical_tab_strip_top_container.*` | Existing collapse/unfocus/tab-search/action buttons; inspect contracts before adding a sibling Space header or extending the container |
| `chrome/browser/ui/views/tabs/vertical/vertical_tab_strip_bottom_container.*` | Existing new-tab button; preserve it and focus order when composing additional product actions |
| `chrome/browser/ui/views/tabs/common/tab_strip_view.h` | Existing tab-view interface used by the region; inspect row/model hooks before assigning badge rendering |
| `chrome/browser/ui/views/frame/browser_view.*` | Region creation/mode switching and browser content layout; this is distinct from the auxiliary SidePanel |
| `chrome/browser/ui/views/frame/layout/browser_view_layout_delegate_impl.cc`: `GetTabStripType` | Verify our window initializes with vertical layout, preserving native content/frame sizing |

Pinned source registers `prefs::kVerticalTabsEnabled` as false; also present are `kVerticalTabsExpandOnHoverEnabled`, `kVerticalTabsCollapsedState`, `kVerticalTabsUncollapsedWidth`, `kVerticalTabsEnabledFirstTime`. `features.h` exposes `tabs::kVerticalTabsExpandOnHover` and `kVerticalTabsNewBadge`. Add a product-controlled default such as proposed `navigation/kCloudChromePrimaryVerticalNavigation`, using `SetVerticalTabsEnabled`/existing state initialization; don't globally force unrelated windows or override explicit restored presentation state unintentionally.

Existing controller methods include `ShouldDisplayVerticalTabs`, `IsCollapsed`, `RequestCollapse` and callbacks. Preserve supported width/collapse behavior and test clean-profile first-run defaults and session restoration.

## New product assignments

- `chrome/browser/ui/views/cloud_chrome/space_sidebar_controller.*`: observes Space registry and active profile-bound host; supplies Space labels, runtime location and ownership to the existing vertical region. Sibling UI files below use the same browser-specific directory, not generic top-level `ui/views`.
- `space_selector_view.*`: Space switch/create/rename actions; separate local/cloud badges and loading/error states. Selection must activate the correct isolated host, not insert another profile's WebContents into the current tab strip.
- `space_control_indicator.*`: human/agent/transition/disconnected states and takeover action scoped to selected Space. UI reflects runtime acknowledgment.
- `tab_presentation_adapter.*`: attach remote/local metadata and badges using product Page IDs; keep profile/tab backend models authoritative. Do not expand generic Tab/Profile structures until an adapter cannot satisfy the verified hook.
- Product preferences: sidebar-first default, last selected Space and presentation layout; website profile storage and controller leases remain separate. Collapsing a sidebar must not change runtime/control state.

## Layout / behavior contract

Expanded sidebar: Space selector and identity/location header; active Space's tabs; create-tab/create-Space actions; control/account/download affordances. Collapsed sidebar preserves accessible Space/tab selection and clear control state. This is a functional hierarchy, not a requirement to clone Arc branding or every Arc feature.

Use existing tab selection, grouping/reordering, close, keyboard and accessibility behavior where supported. A cross-Space drag triggers an explicit reopen/move workflow rather than same-profile tab insertion. A cloud entry resolves to the remote viewer/model from WP-07.

Cloud tab selection waits for the selected surface/viewport acknowledgment before forwarding input. Show viewer reconnecting/expired separately from runtime stopped/failed; losing a viewer must not imply the Space/profile was deleted. Popup/new-tab events update the remote registry and sidebar, not just an unseen worker window. See [transport lifecycle tests](transport-evaluation.md).

Existing vertical tabs remain profile/window-bound; they do not solve D6 (single physical window with several isolated profiles). The sidebar controller must be compatible with that shell decision. A temporary separate-window proof is not silently the final Arc-like visual acceptance.

## Tests / S5

Extend/reference `vertical_tab_strip_region_view_{browser,interactive_ui}test.cc`, `vertical_tab_strip_state_controller_{unit,interactive_ui}test.cc`, and top/bottom-container tests (actual filenames verified in source directories).

New `space_sidebar_interactive_uitest.cc`: clean-profile sidebar default, multiple Spaces, local/cloud tab selection, collapsed/expanded/resize restoration, keyboard and accessibility names/focus, tab close/reorder, takeover badge acknowledgment, remote reconnect state, simultaneous A/B operation and cross-profile drag rejection. Primary navigation must remain usable without a horizontal tab strip or secondary SidePanel.
