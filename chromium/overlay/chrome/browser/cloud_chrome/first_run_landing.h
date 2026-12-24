// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_FIRST_RUN_LANDING_H_
#define CHROME_BROWSER_CLOUD_CHROME_FIRST_RUN_LANDING_H_

#include <string_view>

#include "url/gurl.h"

class PrefRegistrySimple;

namespace cloud_chrome {

// The built-in first-run onboarding page.
inline constexpr char kOnboardingUrl[] = "chrome://cloud-chrome-onboarding/";

// The very first launch of a user data dir shows kOnboardingUrl in a window of
// its own, before any browser window, so a new user can set up what the browser
// adds over stock Chromium. Regardless of the Labs state.

// The --cloudchromium-first-run-url override when it holds a valid URL (used by
// tests to point at a local page), otherwise kOnboardingUrl.
GURL GetFirstRunLandingUrl();

// Whether this launch should add GetFirstRunLandingUrl() as its first tab: only
// a first run with --cloudchromium-first-run-url, which replaces the onboarding
// window with that page.
bool ShouldAddFirstRunLandingTab(bool is_first_run);

// Whether this launch opens the onboarding window before the browser: on the
// first launch of a user data dir, or while an onboarding that a quit cut short
// is pending. Never under --no-first-run (tests, automation and CDP launches),
// --force-first-run (tests replaying the first-run machinery), an app launch or
// the URL override. `is_first_run` comes from first_run::IsChromeFirstRun().
bool ShouldShowFirstRunWindow(bool is_first_run);

// Whether Chromium's own first-run screen stays away.
bool ReplacesChromiumFirstRun();

// An onboarding that has not been finished or closed is remembered in Local
// State, with the step it was on, so it comes back after a restart.
void RegisterOnboardingLocalStatePrefs(PrefRegistrySimple* registry);
// The onboarding window is about to open for a first run.
void MarkOnboardingPending();
// The person finished or closed it.
void ClearOnboardingPending();
// Unfinished, and not already brought back too often without getting anywhere
// (so a crash at startup cannot repeat for ever).
bool IsOnboardingPending();
// The page's URL fragment names its step.
void SaveOnboardingStep(std::string_view step);
// kOnboardingUrl at the saved step.
GURL GetOnboardingResumeUrl();

}  // namespace cloud_chrome

#endif  // CHROME_BROWSER_CLOUD_CHROME_FIRST_RUN_LANDING_H_
