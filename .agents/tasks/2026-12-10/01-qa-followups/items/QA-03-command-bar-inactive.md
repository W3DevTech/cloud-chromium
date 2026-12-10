# QA-03 Cmd+T command bar does nothing with Cloud browsing on

## Report

A Space-aware command bar was implemented to open on Cmd+T. It is not active, even after enabling Cloud browsing in `chrome://settings/labs`.

## Cause (verified by reading `macos-source.patch` on `origin/main`)

The bar sits behind **two** gates, and the Labs toggle satisfies only one:

1. `cloud_chrome::IsCloudBrowsingEnabled(profile)` (the Labs preference `cloud_chrome.browsing_enabled` or `--enable-cloud-browsing`).
2. `base::FeatureList::IsEnabled(kCloudChromeCommandBar)`, declared `FEATURE_DISABLED_BY_DEFAULT` in the command-bar feature file. Checked at the hook sites, the WebUI enablement and the per-window service creation.

A user cannot flip gate 2 without `--enable-features=CloudChromeCommandBar`. The cloud rows have a third feature, `kCloudChromeCommandBarCloudRows`, also off by default.

Other facts to respect (from `status.md`, WP-11):

- The bar has never been shown in a running browser. No macOS Cmd+T or hosted-Mac evidence exists. No browser test was linked or run.
- No cloud tab or Move row is functional yet (disabled production sources).
- Policy P1 and several UX decisions remain open in `implementation/command-bar.md`.

## Work

1. Decided: the Labs toggle is the only user-facing switch. When on, the command bar is available; keep the feature flags as developer overrides that can force it off.
2. Make the gates agree so enabling Labs makes Cmd+T open the bar in a normal window, in the current Space, and nothing changes when Labs is off.
3. Confirm the Cmd+T accelerator hook actually fires on macOS (the main menu "New Tab" key equivalent and the sidebar "+" path). Incognito keeps the stock new tab.
4. Add a browser test that runs with only the Labs preference on (no `--enable-features`) and expects the bar. Keep the existing tests that force the switch.
5. Be explicit in the UI about what is not functional: cloud rows and Move rows are disabled; show that state rather than hiding it, or hide them with a documented reason.

## Acceptance

- Fresh macOS profile, Labs toggle on, relaunch: Cmd+T opens the command bar; with the toggle off Cmd+T opens the stock new tab. Evidence with screenshots.
- Browser test that fails on current `origin/main` and passes after the change.
- `status.md` WP-11 row updated to the evidence, including what stays unverified.

## Verification gap

macOS Cmd+T needs a hosted Mac run. Linux can cover the logic and the WebUI only.
