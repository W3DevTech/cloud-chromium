// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/first_run_landing.h"

#include "base/command_line.h"
#include "chrome/common/chrome_switches.h"

namespace cloud_chrome {

GURL GetFirstRunLandingUrl() {
  const base::CommandLine* command_line =
      base::CommandLine::ForCurrentProcess();
  if (command_line->HasSwitch(switches::kCloudChromeFirstRunUrl)) {
    GURL url(
        command_line->GetSwitchValueASCII(switches::kCloudChromeFirstRunUrl));
    if (url.is_valid()) {
      return url;
    }
  }
  return GURL(kFirstRunLandingUrl);
}

bool ShouldAddFirstRunLandingTab(bool is_first_run) {
  if (!is_first_run) {
    return false;
  }
  const base::CommandLine* command_line =
      base::CommandLine::ForCurrentProcess();
  // An explicit --cloudchromium-first-run-url opts a run (including a forced
  // one) into the landing tab, so tests can exercise it against a local page.
  if (command_line->HasSwitch(switches::kCloudChromeFirstRunUrl)) {
    return true;
  }
  // --force-first-run replays the first-run machinery for browser tests; their
  // assertions (and automation) must not get the product landing page.
  return !command_line->HasSwitch(switches::kForceFirstRun);
}

}  // namespace cloud_chrome
