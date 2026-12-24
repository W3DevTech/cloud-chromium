// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_FIRST_RUN_LANDING_H_
#define CHROME_BROWSER_CLOUD_CHROME_FIRST_RUN_LANDING_H_

#include "url/gurl.h"

namespace cloud_chrome {

// The built-in first-run onboarding page.
inline constexpr char kOnboardingUrl[] = "chrome://cloud-chrome-onboarding/";

// The page Cloud Chromium opens as the first tab of the very first launch of a
// user data dir, so a new user can set up what the browser adds over stock
// Chromium. It is shown once per user data dir, regardless of the Labs state.
inline constexpr const char* kFirstRunLandingUrl = kOnboardingUrl;

// Returns the URL to open as the first-run landing tab: the value of the
// --cloudchromium-first-run-url command-line override when it holds a valid
// URL (used by tests to point the tab at a local page), otherwise
// kFirstRunLandingUrl.
GURL GetFirstRunLandingUrl();

// Whether this launch should add GetFirstRunLandingUrl() as its first tab.
// `is_first_run` comes from first_run::IsChromeFirstRun(): true only on the
// first launch of a user data dir, so later launches and --no-first-run (tests,
// automation, headless and CDP launches) never see the page. The page is also
// skipped under --force-first-run, which browser tests use to replay the
// first-run machinery and which must not open a product page; an explicit
// --cloudchromium-first-run-url opts a run back in.
bool ShouldAddFirstRunLandingTab(bool is_first_run);

}  // namespace cloud_chrome

#endif  // CHROME_BROWSER_CLOUD_CHROME_FIRST_RUN_LANDING_H_
