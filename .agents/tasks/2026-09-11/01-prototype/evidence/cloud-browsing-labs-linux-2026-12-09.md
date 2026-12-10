# Cloud browsing gated behind chrome://settings/labs

- Date: 2026-12-09
- Platform: Linux x86_64 (local development container), Chromium 155.0.8052.0
- Base: `600b1ff` (v2026-12-07 release commit line)
- Native source patch: `scripts/chromium/macos-source.patch` regenerated from
  `f1f1c8b` plus this change

## Change

- New profile preference `cloud_chrome.browsing_enabled`, default `false`,
  registered in `RegisterProfilePrefs`.
- New `chrome://settings/labs` page (route `/labs`, menu entry with the
  science icon) exposing a single "Cloud browsing" toggle bound to the
  preference, with a description explaining the surfaces it covers and that a
  relaunch applies the change.
- The product sidebar attach (`BrowserView`), the Space-aware command bar
  service (`EmbedderBrowserWindowFeatures::Init`) and the
  `chrome://cloud-chrome-command-bar` WebUI enablement now additionally
  require `cloud_chrome::IsCloudBrowsingEnabled(profile)`.
- `--enable-cloud-browsing` force-enables cloud browsing regardless of the
  preference; Cloud Chromium browser tests append it in `SetUpCommandLine` so
  they keep covering the gated surfaces.
- `scripts/chromium/macos-source-patch.sh` includes the new
  `chrome/browser/resources/settings/labs_page` sources in the generated
  native patch.

## Commands and results

```
gn gen (release args)                                  # exit 0
autoninja -C out/WP07-R1-Coherent chrome               # exit 0
CloudChromium --version                                # CloudChromium 155.0.8052.0
xvfb + CDP: chrome://settings/labs
#   settings-labs-page present, toggle with pref-key
#   cloud_chrome.browsing_enabled present
```

## Notes

- The preference is per-profile and defaults to off; the SpaceBrowserService
  itself keeps initializing so the worker runtime and the acceptance harnesses
  are unaffected.
- macOS verification runs in CI (release build is build-only).

- `SpaceSidebarBrowserTest.*` passed on the gated build with
  `--enable-cloud-browsing` (exit 0; the switch appended by the updated test
  fixtures is what the gate now requires).

- Published [v2026-12-09 Linux artifact](https://github.com/W3DevTech/cloud-chromium/releases/download/v2026-12-09/cloud-chromium-v2026-12-09-linux-x86_64.tar.gz)
  verified: checksums pass, `CloudChromium 155.0.8052.0`, and under Xvfb/CDP the
  shipped browser renders `chrome://settings/labs` with the
  `cloud_chrome.browsing_enabled` toggle checked **off** by default.

- The same release's [macOS artifact](https://github.com/W3DevTech/cloud-chromium/releases/download/v2026-12-09/cloud-chromium-v2026-12-09-macos-arm64.zip)
  checksum passed and contains
  `CloudChromium.app/Contents/MacOS/CloudChromium`; the build log printed
  `CloudChromium 155.0.8052.0`.
