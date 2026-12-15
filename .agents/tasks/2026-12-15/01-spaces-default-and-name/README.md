# Spaces on by default, working settings toggles, CloudChromium name everywhere

Reported on v2026-12-12 (macOS):

1. Spaces should be on by default; only the cloud features are experimental.
2. Turning on Labs -> Cloud browsing did nothing, and after a reload the toggle
   was off again.
3. The default-browser bar said "Chromium isn't your default browser".

## Causes

- The Labs toggle wrote `cloud_chrome.browsing_enabled` through
  `chrome.settingsPrivate`, which only accepts prefs on the allowlist in
  `chrome/browser/extensions/api/settings_private/prefs_util.cc`. The pref was
  never added, so the write was refused. The toggle flipped on screen and a
  reload showed the stored value (off).
- The one Labs pref gated all of Spaces: the layout, overview, Alt+S and the
  command bar.
- Only 32 strings in `chrome/app/chromium_strings.grd` had been renamed. 700+
  user-visible strings still said "Chromium", in `chromium_strings.grd`,
  `settings_chromium_strings.grdp`, `components/components_chromium_strings.grd`
  and the non-Google-Chrome branches of the shared components, settings and
  extensions string files.

## Changes

- New profile pref `cloud_chrome.spaces_enabled`, on by default.
  - Shown as "Use Spaces" on chrome://settings/appearance.
  - `IsSpacesEnabled()` gates the Space layout and the command bar.
  - `--enable-cloud-browsing` forces it on; the new `--disable-spaces` forces it
    off.
- `cloud_chrome.browsing_enabled` (Labs) now gates only the experimental parts:
  - the cloud tab and Move rows in the command bar;
  - the sidebar's "Cloud browsing" badge;
  - chrome://cloud-chrome-status.
- Both prefs added to the settings allowlist.
- The Labs text was rewritten to describe only the cloud features.
- The sidebar's first-run card now introduces Spaces.
- User-visible "Chromium" renamed to "CloudChromium" in the string files above.
  Kept unchanged:
  - "The Chromium Authors" (copyright);
  - the "Chromium open source project" attribution;
  - "Chromium developers";
  - ChromeOS-only "ChromiumOS" strings;
  - translator-only `<ex>` examples.
- `scripts/chromium/macos-source-patch.sh` now also collects the `components/`
  and `extensions/strings` string files.
- Browser tests default to `--disable-spaces`
  (`chrome/test/base/test_launcher_utils.cc`), so upstream suites still see the
  stock window. Cloud Chromium tests opt in with `--enable-cloud-browsing` or
  the test-only `--spaces-follow-pref-for-testing`.

## Tests

- New tests:
  - `CloudChromeSettingsTogglesBrowserTest.SpacesAndCloudBrowsingTogglesSave`
    writes both prefs through `chrome.settingsPrivate` from the real settings
    pages.
  - `SpaceLayoutDefaultBrowserTest.*` covers default on and pref-off for new
    windows.
  - `CommandBarLabsBrowserTest.SpacesOnByDefaultOpenBarOnCmdT` checks the bar
    works with no Labs and that no cloud or Move rows appear.
  - `CommandBarLabsBrowserTest.SpacesOffKeepsStockNewTab`.
  - `CloudStatusLabsOffBrowserTest.PageIsNotRegisteredAndNoBadge`.
  - `CloudStatusSpacesOffBrowserTest.NoBadgeOrHint`.
- Results, Linux, `out/WP07-R1-Coherent`, 2026-12-15:
  - `cloud_chrome_status_unittests`: 16/16.
  - `cloud_chrome_command_bar_unittests`: 275/275.
  - `browser_tests` 136/136 SUCCESS, first try, `--test-launcher-jobs=1
    --test-launcher-retry-limit=0`, under
    `xvfb-run -a -s "-screen 0 1400x900x24"`, with filter
    `CloudChromeSettingsToggles*:CommandBar*:SpaceLayout*:CloudStatus*:SpaceSidebar*:SpaceRestore*:SpaceProfileManager*:DevToolsActionExecutor*:SnapshotRefs*:NativePageRuntime*:ProductName*:CloudChromiumProductName*:SpaceInputEventHandler*:VerticalTabStripRegionView*`.
- Note: under `testing/xvfb.py` instead of that `xvfb-run` screen,
  `SpaceRestoreBrowserTest.WidthAndCollapsedStateSurviveRestart` fails
  consistently. It passes 2/2 with the SP-02 `xvfb-run` setup. It is a display
  setup difference, not this change.
- English strings in the built `locales/en-US.pak`: only the intentional
  "Chromium" mentions above remain.

## Not done here

- Translations: renamed messages get new IDs, so other languages show the
  English text for them until translations are updated.
- Upstream unit tests that build a browser window from a `TestingProfile` now
  see Spaces on by default. They are not part of this repo's CI and were not
  run.
- macOS behaviour was not run on a Mac.
- The website guide (get-started, features, capabilities) still says Spaces sit
  behind Labs. Update it when a release with this change ships.
