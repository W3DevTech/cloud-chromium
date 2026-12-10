# QA-05 — First launch opens https://cloudchromium.w3dev.app/

- **Date:** 2026-12-10
- **Platform:** Linux x86_64 (root container, Xvfb 1400x900x24; no macOS run)
- **Outer revision:** `7da423a6c3c87074698e3a26dedf1e67bf616608` (`main`,
  dirty only with this item's files)
- **Fork revision:** `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1` (gitlink
  unchanged; working tree carries the fork changes plus this item)
- **Patch:** `scripts/chromium/macos-source.patch`, SHA-256
  `c4cf9719696cb1f88ee32df1ee362191c85674874b3d73981bfca63b6bebb78d`
  (55,827 lines); applies to the pinned base with `git apply --cached --check`
- **Build:** `out/WP07-R1-Coherent` (Linux debug component build)

## RELEASE GATE (required by the item)

**A release that ships this change must wait until the site is live at
`https://cloudchromium.w3dev.app/`** (QA-06 builds the site; the user is
attaching the domain to Vercel). Until then a fresh first launch opens a tab
that cannot resolve the domain (the browser itself still starts normally).
The URL is one constant (`cloud_chrome::kFirstRunLandingUrl`) and tests bypass
the network entirely via the `--cloudchromium-first-run-url` override.

## Outcome

The very first launch of a user data dir now opens
`https://cloudchromium.w3dev.app/` as the **first tab** of a normal
(non-incognito) window, **regardless of the Labs state**, using the fork's
existing first-run tab machinery. Later launches of the same user data dir do
not open it (first-run sentinel, `ChromeBrowserMainParts` →
`first_run::CreateSentinelIfNeeded()` at startup records it). `--no-first-run`
suppresses it (`first_run::IsChromeFirstRun()` returns false), which covers
every test/automation/headless/CDP launch this repository performs (all of them
pass `--no-first-run`; see "No effect on the repo's launches" below).

## What changed

| File | Change |
| --- | --- |
| `chrome/browser/cloud_chrome/first_run_landing.h` (new) | `kFirstRunLandingUrl` = `https://cloudchromium.w3dev.app/` (the single constant), `GetFirstRunLandingUrl()` and `ShouldAddFirstRunLandingTab(bool is_first_run)`. |
| `chrome/browser/cloud_chrome/first_run_landing.cc` (new) | `GetFirstRunLandingUrl()` returns the `--cloudchromium-first-run-url=<url>` override when it holds a valid URL (tests point the tab at a local page), else the constant. `ShouldAddFirstRunLandingTab(is_first_run)` requires a real first run; it is skipped under the test-only `--force-first-run` unless `--cloudchromium-first-run-url` is also given. |
| `chrome/common/chrome_switches.h` | New switch `kCloudChromeFirstRunUrl` = `"cloudchromium-first-run-url"` (next to the fork's `kEnableCloudBrowsing`). |
| `chrome/browser/ui/startup/startup_tab_provider.cc` | `GetDistributionFirstRunTabs` prepends `StartupTab(cloud_chrome::GetFirstRunLandingUrl())` when `ShouldAddFirstRunLandingTab(first_run::IsChromeFirstRun())` holds. Distribution first-run tabs already become the whole startup tab set (upstream `DetermineStartupTabs` behavior), so the landing page is the first tab and replaces the default NTP; master-preferences `first_run_tabs` (installers) still follow it. |
| `chrome/browser/ui/startup/BUILD.gn` | `:impl` deps += `//chrome/browser/cloud_chrome:first_run_landing`. |
| `chrome/browser/cloud_chrome/BUILD.gn` | New `source_set("first_run_landing")`; `browser_tests` deps += `//chrome/browser/first_run` and `//chrome/browser/ui/startup:startup`. |
| `chrome/browser/cloud_chrome/spaces/space_layout_browsertest.cc` | Three new browser tests (below) in the `SpaceLayoutBrowserTest` fixture. |
| `scripts/chromium/macos-source.patch` | Regenerated (new files under `chrome/browser/cloud_chrome` are covered by the existing script; no script change needed). |

### Verified symbols (against `deps/chromium`)

- `first_run::IsChromeFirstRun()` — `chrome/browser/first_run/first_run.cc:352`
  (`DetermineFirstRunState(sentinel, force, no_first_run)`); sentinel per
  user-data-dir; `--no-first-run` forces false, `--force-first-run` forces true.
- First-run tab machinery: `StartupBrowserCreator::AddFirstRunTabs` /
  `first_run_tabs_` (`startup_browser_creator.cc:690`), consumed by
  `StartupTabProviderImpl::GetDistributionFirstRunTabs` →
  `GetInitialPrefsTabsForState` (`startup_tab_provider.cc:105`), reached from
  `StartupBrowserCreatorImpl::DetermineStartupTabs`
  (`startup_browser_creator_impl.cc:656`), where non-empty distribution tabs
  become the entire startup tab set (first tab wins).
- Sentinel creation at startup: `chrome_browser_main.cc:1944`
  (`first_run::CreateSentinelIfNeeded()`), and master-preferences tabs
  (`chrome_browser_main.cc:1345`) so the landing page still leads on the
  Dice FRE relaunch path (`OpenNewWindowForFirstRun` re-enters
  `GetDistributionFirstRunTabs` with the cached first-run state).

### Suppression matrix (by construction)

| Launch | Landing tab? | Why |
| --- | --- | --- |
| First launch of a fresh user-data-dir (normal window) | Yes, first tab | `IsChromeFirstRun()` true (no sentinel, no `--no-first-run`). |
| Any later launch (sentinel exists) | No | `IsChromeFirstRun()` false. |
| `--no-first-run` | No | `DetermineFirstRunState` forces false. |
| Browser tests (all of them) | No | Test harness appends `--no-first-run` (`chrome/test/base/test_launcher_utils.cc:34`). |
| Test-only `--force-first-run` replay (upstream first-run suites) | No | `ShouldAddFirstRunLandingTab` skips it, unless `--cloudchromium-first-run-url` opts in (what this item's tests use). |
| The repo's automation / headless / CDP launches | No | All pass `--no-first-run`: `services/control-plane/src/chromium-runtime.ts:2378`, `infra/ci/vnc/lib/chrome.ts:28`, `infra/ci/build-macos-fork.sh:48-50`. |
| Incognito / guest / post-crash launch | No | Upstream `DetermineStartupTabs` returns before distribution tabs for those. |
| Command-line URL launch | No | Command-line tabs supersede distribution tabs (upstream `launch_result == kNormally` gate). |

### Offline

The landing tab is an ordinary navigation like any startup tab: nothing in the
startup path waits for or depends on the page. If the site is unreachable the
browser still starts and shows its windows (the landing tab shows the standard
network error and can be navigated away). Not exercised with the network
physically down (see unverified).

## New browser tests (`SpaceLayoutBrowserTest.*`, Linux-verified)

- `SpaceLayoutBrowserTest.FirstRunOpensLandingPageAsFirstTab` — forces first
  run the upstream way (`--force-first-run`) and points the landing tab at the
  embedded test server via `--cloudchromium-first-run-url` (which also opts the
  forced run in). Asserts the new window is `TYPE_NORMAL`, has exactly one tab,
  and that tab's visible URL is the test-server page (the first tab).
- `SpaceLayoutBrowserTest.PRE_SecondLaunchKeepsLandingPageClosed` — the first
  launch: forced first run + override, and it records the sentinel exactly as
  the browser main does (`first_run::CreateSentinelIfNeeded()`). Asserts the
  landing page is the single first tab.
- `SpaceLayoutBrowserTest.SecondLaunchKeepsLandingPageClosed` — shares the
  user data dir with the `PRE_` launch (launcher strips `PRE_`), so the
  sentinel now exists; asserts `first_run::IsChromeFirstRun()` is false and a
  second launch opens a window whose first tab is **not** the landing page
  (override stays pointed at the test server so a regression never touches the
  network).

Both simulated launches run through the real `StartupBrowserCreatorImpl`
machinery (`chrome::startup::IsProcessStartup::kYes`), not a synthetic
tab list. The first-run sentinel/switch state is re-read inside
`base::ScopedAllowBlockingForTesting` (sentinel IO is disallowed in a browser
test body) and the cache is warmed so the launch itself stays IO-free.

## Runs, expected vs actual, exit status

| # | Command (from `deps/chromium` unless noted) | Expected | Actual | Exit |
| --- | --- | --- | --- | --- |
| 1 | `third_party/siso/cipd/siso ninja -C out/WP07-R1-Coherent chrome browser_tests` | Compiles | `Build Succeeded: 474 steps`; after the test fix `Build Succeeded: 2 steps` | 0 |
| 2 | `xvfb-run -a -s "-screen 0 1400x900x24" out/WP07-R1-Coherent/browser_tests --no-sandbox --gtest_filter='SpaceLayoutBrowserTest.*' --test-launcher-jobs=1 --test-launcher-retry-limit=0` (first attempt) | 12 pass | 10 pass, 2 crashed (`FirstRunOpensLandingPageAsFirstTab`, `SecondLaunchKeepsLandingPageClosed`): `AssertBlockingAllowed` in `PathExists` ← `first_run::IsChromeFirstRun()` with a reset cache called inside the browser-test body's `ScopedDisallowBlocking` scope (`space_layout_browsertest.cc:599`). Fixed by wrapping sentinel IO in `ScopedAllowBlockingForTesting` and warming the cache before the launch. | 1 |
| 3 | Same as 2 (after the fix) | 12 pass | **12/12 pass**, `SUCCESS: all tests passed`, 214 s (9 existing SpaceLayout tests + 3 new) | 0 |
| 4 | `xvfb-run -a … browser_tests --no-sandbox --gtest_filter='StartupBrowserCreatorFirstRunTest.*:FirstRunMasterPrefsImportDefault.*:FirstRunMasterPrefsImportAll.*:FirstRunMasterPrefsImportNothing.*:FirstRunMasterPrefsWithTrackedPreferences.*' …` | Upstream first-run suites unaffected by the force-switch suppression | **7/7 pass** (`AddFirstRunTabs`, `RestoreOnStartupURLsPolicySpecified`, `FirstRunTabsWithRestoreSession`, 4 master-prefs import tests), `SUCCESS: all tests passed`, 90 s | 0 |
| 5 | `bash scripts/chromium/macos-source-patch.sh > .qa-tmp/qa.patch && mv .qa-tmp/qa.patch scripts/chromium/macos-source.patch` | Regenerate patch incl. the two new files | 55,827 lines; contains `chrome/browser/cloud_chrome/first_run_landing.{h,cc}` as new-file hunks and the `startup_tab_provider.cc` / switch / BUILD hunks | 0 |
| 6 | `rm -f .qa-tmp/qa.index && GIT_INDEX_FILE=.qa-tmp/qa.index git -C deps/chromium read-tree f1f1c8b && GIT_INDEX_FILE=.qa-tmp/qa.index git -C deps/chromium apply --cached --check scripts/chromium/macos-source.patch` | Applies to pinned base | `APPLY_CHECK_OK` | 0 |

Git printed the known stale `unable to normalize alternate object path:
/tmp/chromium-s2-pairing-delta/…` warning on every git call; all commands
still exited 0.

## Remains unverified

- **macOS first/second launch** with screenshots (the item's acceptance is a
  fresh user-data-dir on macOS). The Linux browser tests exercise the shared
  startup-tab code; the macOS-specific launch shell (dock invocation, first-run
  dialog suppression) was not run. No macOS acceptance is claimed from Linux.
- **A real offline launch**: the landing tab never blocks startup by
  construction, but "network physically down, browser still starts" was not
  exercised in a run.
- **The live site**: `https://cloudchromium.w3dev.app/` does not resolve yet
  (QA-06). The release containing this change must wait until the domain is
  attached to Vercel and the site is live; until then the tab shows a network
  error page.
- Per-profile semantics beyond Chromium's first-run model: the landing page
  opens on the first launch of a **user data dir** (Chromium's first-run
  sentinel scope), which covers the default profile of a fresh install.
  Profiles created later via the profile picker do not re-trigger it (no
  upstream per-profile first-run machinery exists to reuse).
