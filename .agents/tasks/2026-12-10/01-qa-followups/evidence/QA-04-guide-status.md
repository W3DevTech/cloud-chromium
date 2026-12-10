# QA-04 — Cloud browsing guide and status page

- **Date:** 2026-12-10
- **Platform:** Linux x86_64 (root container, single Xvfb display, no window
  manager; no macOS run)
- **Outer revision:** `c65b83a99a5d1e3ce75166e88d9d42f4cdcd8dd6` (`main`,
  QA-03; QA-04 changes are uncommitted working-tree changes on top)
- **Fork revision:** `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1` (gitlink
  unchanged)
- **Patch:** `scripts/chromium/macos-source.patch`, SHA-256
  `c27ed2fead752f55ad51d18428a7d37c029934f5de9293c8605d1b7a534518fe`
  (applies cleanly to `f1f1c8b` with `git apply --cached --check`)
- **Build:** `out/WP07-R1-Coherent` (Linux debug component build)

## Delivered

Steps 1, 2, 4 and 5 of the item. **Step 3 (self-test button) was not built**
— per the item, it is only delivered after the other steps are done and tested,
and the local Space/tab isolation it would re-check is already covered by the
existing `SpaceLayoutBrowserTest` and Space isolation suites. It is listed as
not built rather than claimed.

### 1. Honest guide on `chrome://settings/labs`

`labs_page.html.ts` now shows, under the toggle:

- **What turns on** (within what `status.md` records as verified): the Spaces
  layout (full-height sidebar with pinned tiles and vertical tabs), the Spaces
  overview from the toolbar, Alt (Option) + S quick switching, one visible
  window per Space, and the Space-aware command bar on Cmd+T (macOS), Ctrl+T
  (Linux), or the sidebar + button.
- **Not available yet**: signing in, cloud-hosted Spaces and cloud tabs. It says
  this build has no product sign-in or control plane, that cloud command-bar
  rows stay visible but disabled with an explanation, and that Spaces are local
  profiles on the device.
- The relaunch requirement (existing description kept).
- A docs link to `https://cloudchromium.w3dev.app/get-started/` (QA-06 site,
  built in parallel; the domain goes live later — see unverified) and a
  `chrome://cloud-chrome-status` link.

New strings: `IDS_SETTINGS_LABS_CLOUD_BROWSING_WHAT_ON`,
`..._NOT_YET`, `..._DOCS_LINK`, `..._STATUS_LINK` in
`chrome/app/settings_strings.grdp`, wired in
`settings_localized_strings_provider.cc`.

### 2. Status page `chrome://cloud-chrome-status`

One native status model, rendered by a trusted Mojo WebUI:

- `chrome/browser/cloud_chrome/status/cloud_status_model.{h,cc}` — the pure
  checklist state mapping (single model; no second status model in the page).
- `chrome/browser/cloud_chrome/status/cloud_status_provider.{h,cc}` — fills the
  inputs from existing native state only: the Labs preference, the window's
  `EmbedderBrowserWindowFeatures::command_bar_service()`, and the Spaces
  registry/binding/control-lease registries.
- `chrome/browser/ui/webui/cloud_chrome_status/*` — config + controller +
  page handler; `chrome/browser/resources/cloud_chrome_status/*` — the page.
- Registered in `chrome_web_ui_configs.cc`, the WebUI interface binders, the
  WebUI resources/BUILD, `chrome_paks.gni` and `resource_ids.spec`.

Checklist rows (label / state):

| Row | Source | State on this build |
| --- | --- | --- |
| Cloud browsing | Labs preference (or `--enable-cloud-browsing`) | pass when on |
| Relaunch | no native pending-relaunch datum | **unknown**, says why; still shows the reason if just changed |
| Sign-in | no product session datum | **unknown**, says sign-in is a disabled `SIGN_IN_UNAVAILABLE` placeholder |
| Control plane | no native client/endpoint | **unknown**, detail `Not configured`, says the hosted control plane is scaffolding |
| Active Space | registry binding + lease (name, generation, holder, epoch) | pass for a registered Space; unknown with a next action for the shell profile (no binding) |
| Command bar | `command_bar_service()` for the window (QA-03) | pass when present; fail names the feature override and next action |
| Last error | no last-error datum | **unknown**, says nothing records it and names stable codes such as `LEASE_EXPIRED` / `AGENT_OWNS_SPACE` |

Rows with no native datum show `unknown` and a plain-language reason; the page
never invents a second status model. The Space name is shown, never a raw Space
id. `RedactEndpoint()` keeps only scheme/host/port if an endpoint ever exists.

### 4. Sidebar badge

With the Space layout on, `VerticalTabStripRegionView` adds a small
"Cloud browsing: on" badge at the bottom of the sidebar. It opens
`chrome://cloud-chrome-status/` in a new foreground tab of the same window, so
the status reflects that window. It is absent when Labs is off (no Space layout).

### 5. First-time hint

A dismissible card (title + three steps + "Got it") is added to the sidebar with
the badge. It appears the first time Cloud browsing is on and stays dismissed
once dismissed, via the new **local-state** pref
`cloud_chrome.status_hint_dismissed` (one dismissal covers all profiles). With
Labs off the card never exists.

### Labs-off choice

Chose **not registered**: `CloudChromeStatusUIConfig::IsWebUIEnabled` returns
false when Labs is off, so `chrome://cloud-chrome-status` does not resolve to a
WebUI page, and the badge/hint views are never created. This is what the
browser test asserts.

## Commands and results

Build:

```
cd /data/code/cloud-chromium/deps/chromium
third_party/siso/cipd/siso ninja -C out/WP07-R1-Coherent \
    chrome browser_tests cloud_chrome_status_unittests
```

Expected: build succeeds. Actual: `Build Succeeded` (exit 0).

Unit test (pure checklist mapping):

```
out/WP07-R1-Coherent/cloud_chrome_status_unittests
```

Expected: all pass. Actual: `SUCCESS: all tests passed` (16/16, exit 0).
The dedicated `cloud_chrome_status_unittests` target exists because the larger
`cloud_chrome_unit_tests` target links the browser-backed Spaces library and
does not link in this build configuration; the model is kept browser-free so it
has a working unit-test target.

Browser tests:

```
xvfb-run -a -s "-screen 0 1400x900x24" \
  out/WP07-R1-Coherent/browser_tests --no-sandbox \
  --gtest_filter="CloudStatus*:SpaceLayoutBrowserTest.*" \
  --test-launcher-jobs=1 --test-launcher-retry-limit=0
```

Expected: all pass. Actual: `SUCCESS: all tests passed` (15/15, exit 0):

- `CloudStatusBrowserTest.PageLoadsAndShowsChecklist` — page loads; 7 rows in
  order; Cloud browsing and Command bar pass; Relaunch/Sign-in/Control
  plane/Last error are unknown with reasons; shell-profile Active Space is
  unknown (not a fake pass).
- `CloudStatusBrowserTest.RegisteredSpaceRowReportsItsState` — a created local
  Space reports `pass` with "no cloud runtime yet" / "no active lease" (no fake
  generation).
- `CloudStatusBrowserTest.BadgeOpensStatusPage` — badge opens the page in a new
  tab of the same window.
- `CloudStatusBrowserTest.FirstTimeHintShowsAndDismissalPersists` — 3 steps +
  dismiss; dismissal hides it and persists (local state), and a newly created
  Space window does not show it.
- `CloudStatusCommandBarDisabledBrowserTest.ForcedFailureIsShownOnThePage` —
  forced failure (`ScopedFeatureList` disables `CloudChromeCommandBar`): the
  Command bar row is `fail`, detail `Unavailable`, and the reason names
  `CloudChromeCommandBar`.
- `CloudStatusLabsOffBrowserTest.PageIsNotRegisteredAndNoBadgeOrHint` — Labs
  off: `WebUIConfigMap::GetConfig` is null, no badge, no hint.
- The 9 `SpaceLayoutBrowserTest.*` tests still pass unchanged.

Patch:

```
cd /data/code/cloud-chromium && bash scripts/chromium/macos-source-patch.sh \
  > /data/code/cloud-chromium/.qa-tmp/qa.patch \
  && mv /data/code/cloud-chromium/.qa-tmp/qa.patch scripts/chromium/macos-source.patch
cd /data/code/cloud-chromium/deps/chromium
rm -f /data/code/cloud-chromium/.qa-tmp/qa.index
GIT_INDEX_FILE=/data/code/cloud-chromium/.qa-tmp/qa.index git read-tree f1f1c8b
GIT_INDEX_FILE=/data/code/cloud-chromium/.qa-tmp/qa.index git apply --cached --check \
  /data/code/cloud-chromium/scripts/chromium/macos-source.patch
```

Expected/actual: applies cleanly (exit 0). The patch script was extended to
include untracked new files under `chrome/browser/resources/cloud_chrome_status`
and `chrome/browser/ui/webui/cloud_chrome_status`.

## Changed paths

- Fork (in the patch): `chrome/browser/cloud_chrome/status/*`,
  `chrome/browser/cloud_chrome/BUILD.gn`,
  `chrome/browser/ui/webui/cloud_chrome_status/*`,
  `chrome/browser/resources/cloud_chrome_status/*`,
  `chrome/browser/ui/views/frame/vertical_tab_strip_region_view.{h,cc}`,
  `chrome/browser/resources/settings/labs_page/labs_page.html.ts`,
  `chrome/app/settings_strings.grdp`,
  `chrome/browser/ui/webui/settings/settings_localized_strings_provider.cc`,
  `chrome/common/pref_names.h`, `chrome/browser/prefs/browser_prefs.cc`,
  `chrome/browser/ui/webui/BUILD.gn`, `chrome/browser/resources/BUILD.gn`,
  `chrome/browser/ui/webui/chrome_web_ui_configs.cc`,
  `chrome/browser/chrome_browser_interface_binders_webui.cc`,
  `chrome/chrome_paks.gni`, `tools/gritsettings/resource_ids.spec`,
  `chrome/test/BUILD.gn` (browser test source list).
- Outer repo: `scripts/chromium/macos-source.patch`,
  `scripts/chromium/macos-source-patch.sh`.

## Unverified / open

- **macOS behaviour is UNVERIFIED.** The badge, hint, guide and status page are
  cross-platform Views/WebUI code, but the Cmd+T path, native menus, and the
  macOS app have not been run here.
- **Docs link target is unverified live.** The link points at
  `https://cloudchromium.w3dev.app/get-started/` as required; the QA-06 site is
  built in parallel and its domain goes live later.
- The control-plane, sign-in, relaunch-pending and last-error rows remain
  `unknown` by design because this build has no native datum for them; they will
  turn into real rows when those subsystems land (no second status model was
  added).
- Step 3 self-test not built, as described above.

## status.md

Updated only to add a QA-04 row matching this evidence (Linux source/build/test
verified; macOS and the live docs URL unverified).
