# QA-02 — window titles, app menu and About say CloudChromium

- **Date:** 2026-12-10
- **Platform:** Linux x86_64 (root container, Xvfb for browser tests; no macOS run)
- **Outer revision:** `244ed5819f242e2556b5904d58bf10b1b9847982` (`main`)
- **Fork revision:** `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1` (gitlink unchanged; changes added on top of the existing uncommitted Cloud Chromium working tree)
- **Patch:** `scripts/chromium/macos-source.patch`, SHA-256
  `025fc177f8826e84c2898cc5f860eb38bcffd3c8b0fdc3434999959beab59fab` (includes QA-01 content plus this item)
- **Gtest filter:** `CloudChromiumProductNameBrowserTest.*:SpaceLayoutBrowserTest.*` — 11/11 passed, exit 0

## What changed (fork files)

| File | Change |
| --- | --- |
| `chrome/app/chromium_strings.grd` | Product name, window-title formats, macOS app-menu/helper names, About/relaunch/update text (36 message bodies, en-US only). |
| `chrome/app/settings_chromium_strings.grdp` | Settings About page and update/relaunch labels (10 message bodies, en-US only). |
| `chrome/browser/cloud_chrome/product_name_browsertest.cc` | New: 2 browser tests asserting the product name strings and the tabbed-window title contain "CloudChromium". |
| `chrome/browser/cloud_chrome/BUILD.gn` | `browser_tests` source set gains `product_name_browsertest.cc` and dep `//chrome/app:branded_strings` (generated `chrome/grit/branded_strings.h`). |

Only the en-US source grd/grdp were edited; no `.xtb` translations touched.
Non-CfT (`<else>`) branches carry the rename; the Chrome-for-Testing branches
are untouched. macOS app menu "About CloudChromium" / "Hide CloudChromium" /
"Quit CloudChromium" need no string edit of their own: they are
`IDS_ABOUT_MAC` / `IDS_HIDE_APP_MAC` / `IDS_QUIT_MAC` format strings
(`chrome/app/generated_resources.grd:15831-15853`) whose `PRODUCT_NAME` is
substituted from `IDS_PRODUCT_NAME` in
`chrome/browser/chrome_browser_main_mac.mm:162` via
`chrome/browser/ui/cocoa/main_menu_builder.mm`.

## Every string changed

### `chrome/app/chromium_strings.grd`

| Message (branch) | Before | After |
| --- | --- | --- |
| `IDS_PRODUCT_NAME` (else) | Chromium | CloudChromium |
| `IDS_SHORT_PRODUCT_NAME` (else) | Chromium | CloudChromium |
| `IDS_BROWSER_WINDOW_TITLE_FORMAT` (else, not ChromeOS) | `$1 - Chromium` | `$1 - CloudChromium` |
| `IDS_CAPTIVE_PORTAL_BROWSER_WINDOW_TITLE_FORMAT` (not ChromeOS/macOS) | `$1 - Network Sign-in - Chromium` | `$1 - Network Sign-in - CloudChromium` |
| `IDS_ACCESSIBLE_BROWSER_WINDOW_TITLE_FORMAT` (else) | `$1 - Chromium` | `$1 - CloudChromium` |
| `IDS_ACCESSIBLE_BETA_BROWSER_WINDOW_TITLE_FORMAT` | `$1 - Chromium Beta` | `$1 - CloudChromium Beta` |
| `IDS_ACCESSIBLE_DEV_BROWSER_WINDOW_TITLE_FORMAT` | `$1 - Chromium Dev` | `$1 - CloudChromium Dev` |
| `IDS_ACCESSIBLE_CANARY_BROWSER_WINDOW_TITLE_FORMAT` | `$1 - Chromium Canary` | `$1 - CloudChromium Canary` |
| `IDS_TASK_MANAGER_TITLE` (not macOS/ChromeOS) | Task Manager - Chromium | Task Manager - CloudChromium |
| `IDS_MACOS_OBSOLETE` (macOS) | To get future Chromium updates, … | To get future CloudChromium updates, … |
| `IDS_ABOUT` (titlecase, not ChromeOS) | About &Chromium | About &CloudChromium |
| `IDS_ABOUT` (sentence, not ChromeOS) | About &Chromium | About &CloudChromium |
| `IDS_RELAUNCH_TO_UPDATE` (titlecase, not ChromeOS) | Relaunch to Update &Chromium | Relaunch to Update &CloudChromium |
| `IDS_RELAUNCH_TO_UPDATE` (sentence, not ChromeOS) | Relaunch to update &Chromium | Relaunch to update &CloudChromium |
| `IDS_APP_MENU_PRODUCT_NAME` (macOS) | Chromium | CloudChromium |
| `IDS_HELPER_NAME` (macOS) | Chromium Helper | CloudChromium Helper |
| `IDS_SHORT_HELPER_NAME` (macOS) | Chromium Helper | CloudChromium Helper |
| `IDS_UPDATE_RECOMMENDED_DIALOG_TITLE` (not ChromeOS) | Relaunch Chromium | Relaunch CloudChromium |
| `IDS_UPDATE_RECOMMENDED` (not ChromeOS, 3 plural forms) | A new update for Chromium is available … | A new update for CloudChromium is available … |
| `IDS_REINSTALL_APP` | Reinstall Chromium | Reinstall CloudChromium |
| `IDS_UPGRADE_BUBBLE_MENU_ITEM` (titlecase) | Chromium is Out of Date | CloudChromium is Out of Date |
| `IDS_UPGRADE_BUBBLE_MENU_ITEM` (sentence) | Chromium is out of date | CloudChromium is out of date |
| `IDS_UPGRADE_BUBBLE_TITLE` | Can't update Chromium | Can't update CloudChromium |
| `IDS_UPGRADE_BUBBLE_TEXT` | Chromium couldn't update … | CloudChromium couldn't update … |
| `IDS_RECOVERY_BUBBLE_TITLE` | Chromium is out of date | CloudChromium is out of date |
| `IDS_RUN_RECOVERY` (titlecase + sentence) | Update Chromium | Update CloudChromium |
| `IDS_CRITICAL_NOTIFICATION_TITLE` | Chromium will restart in … | CloudChromium will restart in … |
| `IDS_CRITICAL_NOTIFICATION_TITLE_ALTERNATE` | Please restart Chromium now | Please restart CloudChromium now |
| `IDS_CRITICAL_NOTIFICATION_TEXT` | A special security update for Chromium … | A special security update for CloudChromium … |

### `chrome/app/settings_chromium_strings.grdp`

| Message (branch) | Before | After |
| --- | --- | --- |
| `IDS_RELAUNCH_CONFIRMATION_DIALOG_TITLE` (not ChromeOS) | Relaunch Chromium? | Relaunch CloudChromium? |
| `IDS_SETTINGS_ABOUT_PROGRAM` (else) | About Chromium | About CloudChromium |
| `IDS_SETTINGS_GET_HELP_USING_CHROME` (else) | Get help with Chromium | Get help with CloudChromium |
| `IDS_SETTINGS_UPGRADE_UPDATING` (not ChromeOS) | Updating Chromium | Updating CloudChromium |
| `IDS_SETTINGS_UPGRADE_UPDATING_PERCENT` (not ChromeOS) | Updating Chromium (90%) | Updating CloudChromium (90%) |
| `IDS_SETTINGS_UPGRADE_SUCCESSFUL_RELAUNCH` (not ChromeOS) | Nearly up to date! Relaunch Chromium … | Nearly up to date! Relaunch CloudChromium … |
| `IDS_SETTINGS_UPGRADE_UP_TO_DATE` (not ChromeOS) | Chromium is up to date | CloudChromium is up to date |
| `IDS_SETTINGS_SAFETY_HUB_VERSION_CARD_HEADER_RESTART` (not ChromeOS) | Chromium is out of date | CloudChromium is out of date |
| `IDS_SETTINGS_SAFETY_HUB_VERSION_CARD_HEADER_UPDATED` (not ChromeOS) | Chromium is up to date | CloudChromium is up to date |
| `IDS_SETTINGS_SAFETY_HUB_VERSION_NAVIGATION_ARIA_LABEL` | Go to About Chromium page | Go to About CloudChromium page |
| `IDS_SETTINGS_SAFETY_HUB_VERSION_RELAUNCH_ARIA_LABEL` | Relaunch Chromium | Relaunch CloudChromium |

Derived macOS surfaces that now read CloudChromium without a direct edit:
macOS app-menu About/Hide/Quit (`IDS_PRODUCT_NAME` substitution), the bold app
menu title (`IDS_APP_MENU_PRODUCT_NAME`; `CFBundleName` itself comes from
`BRANDING` `PRODUCT_SHORTNAME=CloudChromium` via `${CHROMIUM_SHORT_NAME}`, set
in QA-01), Activity Monitor helper names (`IDS_HELPER_NAME` /
`IDS_SHORT_HELPER_NAME`, plus QA-01's helper plists) and the `chrome://version`
application label (`chrome/browser/ui/webui/version/version_ui.cc:83` uses
`IDS_PRODUCT_NAME`).

## Remaining "Chromium" hits deliberately kept (and why)

A grep of the built en-US pak (`out/WP07-R1-Coherent/gen/chrome/branded_strings_en-US.pak`)
shows **0** occurrences of the old title format (`- Chromium`) after this item;
the browser window title format, captive-portal title and Task Manager title
are all CloudChromium. The pak still contains 536 ASCII "Chromium" hits, all
deliberately kept:

- **Open-source project attribution / licence:** `IDS_ABOUT_VERSION_COMPANY_NAME`
  and `IDS_ABOUT_VERSION_COPYRIGHT` stay "The Chromium Authors" — they credit
  the Chromium project authors and match `BRANDING`
  `COMPANY_FULLNAME=The Chromium Authors` (QA-01). The credits/licence pages
  themselves (`about_credits.html`, `IDS_ABOUT_VERSION_LICENSE` in
  `generated_resources.grd`) were not touched. Per the item, "Chromium" as the
  project name stays everywhere.
- **Developer placeholders, not user-visible:** "Not used in Chromium.
  Placeholder to keep resource maps in sync." (`IDS_UPDATE_RECOMMENDED_DIALOG_TITLE_ALT`,
  `IDS_UPDATE_RECOMMENDED_ALT`, `IDS_ABOUT_SAFETY_INFORMATION`,
  `IDS_ABOUT_TERMS_OF_SERVICE` else branch, `IDS_SXS_SHORTCUT_NAME` family).
- **ChromeOS-only surfaces** (not a target platform; no rename requested):
  `IDS_PRODUCT_OS_NAME`/`IDS_SHORT_PRODUCT_OS_NAME`/`IDS_INSTALLED_PRODUCT_OS_NAME`
  ("ChromiumOS"), the ChromeOS branches of `IDS_ABOUT` ("About &Chromium"),
  `IDS_RELAUNCH_TO_UPDATE` ("Relaunch to update &ChromiumOS"),
  `IDS_BROWSER_WINDOW_TITLE_FORMAT` ("Chromium - $1") and
  `IDS_CAPTIVE_PORTAL_BROWSER_WINDOW_TITLE_FORMAT`, `IDS_UPDATE_RECOMMENDED_DIALOG_TITLE`
  ("Restart ChromiumOS"), `IDS_INSTALLING_UPDATE`, `IDS_EULA_SCREEN_ACCESSIBLE_TITLE`,
  `IDS_SIGNIN_ERROR_SECONDARY_ACCOUNT_DISPLAY_SOURCE` ("ChromiumOS System") and
  the ChromiumOS sync error strings, `IDS_SETTINGS_ABOUT_OS`, `IDS_OS_SETTINGS_TAG_OS_VERSION`.
- **Windows-only surfaces** (product does not ship Windows today):
  `IDS_PRODUCT_DESCRIPTION`, `IDS_WELCOME_TO_CHROME`, `IDS_APP_SHORTCUTS_SUBDIR_NAME`
  ("Chromium Apps" Start-menu folder), `IDS_INBOUND_MDNS_RULE_NAME`/`_DESCRIPTION`
  (firewall rule), and the ChromiumUpdater/installer strings
  (`IDS_FRIENDLY_COMPANY_NAME`, `IDS_INSTALLER_DISPLAY_NAME`, `IDS_TEXT_RESTART_*`,
  `IDS_NO_NETWORK_PRESENT_ERROR`, `IDS_UPDATER_SERVICE_DISPLAY_NAME`,
  `IDS_INTERNAL_UPDATER_SERVICE_DISPLAY_NAME`, `IDS_UPDATER_SERVICE_DESCRIPTION`).
- **macOS share/screen-recording copy** (outside the smallest set: not window
  title, app menu, About, helper): `IDS_DESKTOP_MEDIA_PICKER_SCREEN_PERMISSION_TEXT(_PERIOD)_MAC`,
  `IDS_DESKTOP_MEDIA_PICKER_WINDOW_PERMISSION_TEXT(_PERIOD)_MAC`,
  `IDS_DESKTOP_MEDIA_PICKER_PERMISSION_RESTART_TEXT_MAC`,
  `IDS_DESKTOP_MEDIA_PICKER_SYSTEM_AUDIO_PERMISSION_TEXT_MAC`,
  `IDS_DESKTOP_MEDIA_PICKER_SOURCE_TYPE_TAB` ("Chromium Tab"),
  `IDS_DESKTOP_MEDIA_PICKER_TITLE_WEB_CONTENTS_ONLY` ("Share a Chromium tab"),
  `IDS_SEARCHBOX_PICKER_HEADLINE`.
- **Desktop three-dot app menu / profile / sign-in / sync copy** (secondary
  surfaces; deliberately not blanket-replaced per the item):
  `IDS_APPMENU_TOOLTIP*` ("Customize and control Chromium"), `IDS_CUSTOMIZE_CHROME`,
  `IDS_OTHER_CHROME_PROFILES_TITLE`, `IDS_PROFILE_MENU_*` ("Sign out of Chromium",
  "Manage Chromium profiles", "Your account in Chromium", …),
  `IDS_SIGNIN_*`, `IDS_SYNC_*`, `IDS_AVATAR_BUTTON_*`, enterprise/management
  strings, profile picker and first-run copy, user-manager tutorial, NTP
  customize, extensions, password manager, performance/memory-saver, idle
  timeout, `IDS_MISSING_GOOGLE_API_KEYS`, `IDS_CHROMELABS_RELAUNCH_FOOTER_MESSAGE`,
  `IDS_RELAX…`/`IDS_RELAUNCH_RECOMMENDED_*`/`IDS_RELAUNCH_REQUIRED_*`
  (enterprise-managed update UX), Gemini/Glic/omnibox-everywhere, iOS promo
  copy (`IDS_IOS_DESKTOP_*`), permission-dialog copy ("Chromium needs camera
  permission …"). These name the browser generically on surfaces other than
  the reported launch surfaces (window title, app menu, About, chrome://version,
  helper names). A later copy pass can sweep them if product wants.
- **Installer strings decision (explicit, from the item):** `PRODUCT_INSTALLER_FULLNAME`
  / `PRODUCT_INSTALLER_SHORTNAME` in `chrome/app/theme/chromium/BRANDING` stay
  "Chromium Installer" — unused on macOS bundles, and Windows installers are
  not shipped; changing them is deferred.

Grit/locales: only en-US was edited. Because the changed source text changes
grit's translation keys, translated locales fall back to the new English
strings (`<messages fallback_to_english="true">`); verified on the rebuilt
French pak: `branded_strings_fr.pak` contains 6 occurrences of `- CloudChromium`
and 0 of the old `- Chromium`.

## Commands, expected vs actual, exit status

| # | Command (from repo/fork root) | Expected | Actual | Exit |
| --- | --- | --- | --- | --- |
| 1 | `third_party/siso/cipd/siso ninja -C out/WP07-R1-Coherent chrome browser_tests` (in `deps/chromium`) | Build succeeds with the renamed strings and new test | `Build Succeeded: 232 steps` (first), then `230 steps` after the `IDS_TASK_MANAGER_TITLE`/`IDS_ABOUT` follow-ups | 0 |
| 2 | `xvfb-run -a … out/WP07-R1-Coherent/browser_tests --no-sandbox --gtest_filter='CloudChromiumProductNameBrowserTest.*' --test-launcher-jobs=1 --test-launcher-retry-limit=0` | Both new tests pass | `ProductNameStrings` OK (7.6 s), `TabbedWindowTitleIncludesProductName` OK (10.0 s); `SUCCESS: all tests passed` | 0 |
| 3 | Same command with `--gtest_filter='CloudChromiumProductNameBrowserTest.*:SpaceLayoutBrowserTest.*'` (final, after all string edits) | 2 new + all 9 baseline tests pass | 11/11 OK (`ProductNameStrings`, `TabbedWindowTitleIncludesProductName`, `ExpandedSidebarAndToolbar`, `CollapseHidesSidebarAndShowsToolbarToggle`, `PinnedTabsUseFourColumnGrid`, `OverviewOpensAndCloses`, `PlusTileCreatesSpaceAndSwapsWindow`, `CrossProfileSpaceSwitch`, `AltSQuickSwitch`, `AgentSpaceStaysLiveWhileHidden`, `AgentLeaseKeepsLocalSpaceLive`); `Tests took 199 seconds`; `SUCCESS: all tests passed` | 0 |
| 4 | `grep -aoc -- "- Chromium" out/WP07-R1-Coherent/gen/chrome/branded_strings_en-US.pak`; `grep -ao "About CloudChromium" …pak \| wc -l`; `grep -ao "Task Manager - CloudChromium" …pak` | No old title-format hit; new product strings present | `0` old hits; `2` About hits; Task Manager title present; 26+ `CloudChromium` hits total | 0 |
| 5 | Python scan of `branded_strings_fr.pak` for `- Chromium` / `- CloudChromium` | Non-en locales fall back to the new English strings | `0` old / `6` new | 0 |
| 6 | `TMPDIR=$PWD/.qa-tmp bash scripts/chromium/macos-source-patch.sh > .qa-tmp/qa.patch && mv .qa-tmp/qa.patch scripts/chromium/macos-source.patch` | Patch regenerated with grd/grdp + new test + BUILD.gn | 53166 lines, SHA-256 `025fc177…9beab59fab`; contains `product_name_browsertest.cc` (BUILD.gn entry + new-file diff) and `IDS_PRODUCT_NAME`/`IDS_HELPER_NAME`/`IDS_SETTINGS_ABOUT_PROGRAM` hunks | 0 |
| 7 | `rm -f $PWD/.qa-tmp/qa.index && GIT_INDEX_FILE=$PWD/.qa-tmp/qa.index git -C deps/chromium read-tree f1f1c8b && GIT_INDEX_FILE=$PWD/.qa-tmp/qa.index git -C deps/chromium apply --cached --check $PWD/scripts/chromium/macos-source.patch` | Patch applies cleanly to the pinned base | `APPLY_CHECK_OK` | 0 |

(The known `unable to normalize alternate object path:
/tmp/chromium-s2-pairing-delta/.git/objects` git warnings appeared again; every
command returned 0.)

## Test details

`chrome/browser/cloud_chrome/product_name_browsertest.cc`
(`CloudChromiumProductNameBrowserTest`, wired into the existing
`//chrome/browser/cloud_chrome:browser_tests` source set consumed by
`chrome/test:browser_tests`):

- `ProductNameStrings` — `IDS_PRODUCT_NAME` and `IDS_SHORT_PRODUCT_NAME`
  equal `u"CloudChromium"`; on macOS builds also `IDS_APP_MENU_PRODUCT_NAME`
  = "CloudChromium" and `IDS_HELPER_NAME`/`IDS_SHORT_HELPER_NAME`
  = "CloudChromium Helper" (guarded `#if BUILDFLAG(IS_MAC)`, since those
  messages are only generated for mac).
- `TabbedWindowTitleIncludesProductName` — navigates a normal tabbed window to
  a titled page, then requires `BrowserView::GetWindowTitle()` (Linux; the
  `IDS_BROWSER_WINDOW_TITLE_FORMAT` path via
  `WindowMetadataController::GetWindowTitleForCurrentTab`) to contain
  "CloudChromium", polling with `base::test::RunUntil` because the tab title
  lands asynchronously. Also asserts the formatted
  `IDS_BROWSER_WINDOW_TITLE_FORMAT` carries the product name. On macOS the
  native title is the page title alone, so the mac branch checks
  `GetAccessibleWindowTitle()` instead.

## Remains unverified (needs a macOS build/run)

- Window title bar, macOS app menu (About/Hide/Quit), About dialog and
  `chrome://version` showing CloudChromium on an actual macOS build
  (acceptance screenshots).
- Activity Monitor showing `CloudChromium Helper*` (`IDS_HELPER_NAME` is a
  mac-only message; the Linux pak does not contain it — expected).
- Gatekeeper/first-run wording, the Update Recommended dialog, macOS update
  bubbles and TCC screen-recording prompts as rendered by macOS.
- The `#if BUILDFLAG(IS_MAC)` assertions in `ProductNameStrings` have not been
  compiled or executed here (Linux run); they are the macOS-side check that a
  mac build/run must exercise.
