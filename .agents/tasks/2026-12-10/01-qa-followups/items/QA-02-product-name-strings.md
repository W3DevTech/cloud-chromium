# QA-02 Window titles and menus still say "Chromium"

## Report

The app is named CloudChromium, but the window that opens on launch still says "Chromium".

## Cause (verified by reading)

- `macos-source.patch` sets `PRODUCT_FULLNAME=CloudChromium` and `PRODUCT_SHORTNAME=CloudChromium` in `chrome/app/theme/chromium/BRANDING`. That drives the bundle and executable names (`CloudChromium.app`) but not the UI strings.
- In `deps/chromium/chrome/app/chromium_strings.grd`, `IDS_PRODUCT_NAME` and `IDS_SHORT_PRODUCT_NAME` are literal "Chromium" (non-Chrome-for-Testing branch). `IDS_BROWSER_WINDOW_TITLE_FORMAT` is also literal: `Chromium - $1` for tabbed windows and `$1 - Chromium` for popups. Neither patch touches this file.
- Not yet pinned down: which exact surface the user saw. Candidates are the window title, app menu (About, Hide, Quit), About page, first-run dialog, and Gatekeeper wording. Ask for a screenshot if reproduction on macOS does not settle it.

## Work

- Change the product-name strings in `chromium_strings.grd` (and any other grd/grdp that hard-codes "Chromium" for user-visible text) to CloudChromium. Prefer the smallest set that covers user-visible surfaces: `IDS_PRODUCT_NAME`, `IDS_SHORT_PRODUCT_NAME`, window-title formats, `IDS_HELPER_NAME` (helper process names), About/relaunch/update text, and macOS menu strings in `chrome/app/*.xib`/mac menu code.
- Decide per string whether to keep the word "Chromium" where it means the open-source project (licence/credits page). Do not blanket-replace.
- Installer strings (`PRODUCT_INSTALLER_*` in `BRANDING`) are not used on macOS bundles but are listed so the decision is explicit.
- Grit translations: only the default (en-US) file needs edits; check that other locales fall back cleanly.

## Acceptance

- On a macOS build: window title, app menu, About dialog and `chrome://version` product name read CloudChromium. Activity Monitor shows `CloudChromium Helper*`.
- A grep of the built resource strings for the old title format returns no user-visible hit outside the licence/credits text; list the remaining hits in the evidence file with a reason.
- Evidence file with screenshots and commands.

## Risk

Changing grit strings forces a large rebuild. Land it with QA-01 so the next release rebuilds once.
