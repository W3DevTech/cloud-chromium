# SP-03 Background thumbnail refresh and ⌘⇧W confirmation

Spec: `../spec.md` §3 and §5.

## Work
1. **Thumbnail refresh.** Hidden-Space thumbnails in `SpaceOverviewView` are captured when the overview opens and when a Space is swapped away. Add a background refresh: each hidden Space's thumbnail is refreshed no more than once every 30 s, only while that Space has visible-for-capture content (agent/cloud Spaces kept live by `SpaceWindowSwitcher` keep painting; for ordinary hidden Spaces the last frame is fine — do not wake them). Cheap: one capture per eligible Space per 30 s, stop the timer when no Space is eligible. Store the image where the overview reads it (look at the existing thumbnail cache in the switcher/overview).
2. **⌘⇧W confirmation.** Closing a Space window via Close Window (⌘⇧W / Ctrl+Shift+W / IDC_CLOSE_WINDOW) when that Space has more than one tab asks first ("Close this Space and its N tabs?", Cancel / Close Space). One tab: closes without asking. Labs off: stock behaviour (no dialog). Use a standard views dialog / `chrome::ShowWarningMessageBoxAsync`-style tab-modal or window-modal dialog; must be testable (expose a test hook to auto-accept/decline).

## Tests
- Thumbnail: with a test-short interval hook (e.g. `SetThumbnailRefreshIntervalForTesting`), a kept-live hidden Space's thumbnail updates; an ordinary hidden Space's does not trigger a capture.
- Close: multi-tab Space shows the confirmation (decline keeps it, accept closes and reveals the most recently used Space); single-tab closes directly; Labs off no dialog.

## Evidence
`evidence/SP-03-thumbnails-close-confirm.md`.
