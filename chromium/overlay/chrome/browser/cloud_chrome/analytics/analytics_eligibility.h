// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_ANALYTICS_ANALYTICS_ELIGIBILITY_H_
#define CHROME_BROWSER_CLOUD_CHROME_ANALYTICS_ANALYTICS_ELIGIBILITY_H_

#include <string>

namespace base {
class CommandLine;
class Environment;
}  // namespace base

namespace cloud_chrome::analytics {

// Why this run may never send usage statistics, whatever was agreed to.
//
// Consent is the first gate. This is the second and does not look at consent:
// cloud sandboxes (the browsers that workers start for agents) and every test
// run (a browser started with automation flags, the browser tests, the end to
// end harnesses and CI) must not be counted, even when a profile of theirs
// says yes. Nothing here can be turned off by the page, a pref or the server.
enum class BlockReason {
  kNone,
  // A switch that automation, a harness or a cloud sandbox always passes (for
  // example --remote-debugging-port, --headless, --enable-automation).
  kAutomationSwitch,
  // A switch that only tests pass (--test-type, anything ending in
  // "-for-testing", --enable-cloud-browsing).
  kTestSwitch,
  // The person (or an operator) turned analytics off for this launch:
  // --disable-cloudchromium-analytics or CLOUDCHROMIUM_NO_ANALYTICS.
  kDisabled,
  // An environment variable that CI systems set.
  kEnvironment,
};

struct Eligibility {
  BlockReason reason = BlockReason::kNone;
  // The name of the switch or variable that blocked, never its value.
  std::string detail;

  bool allowed() const { return reason == BlockReason::kNone; }
};

// The switches that mark automation or a cloud sandbox. Exposed for tests and
// for the privacy page's description.
bool IsAutomationSwitch(const std::string& name);
// The switches that mark a test run.
bool IsTestSwitch(const std::string& name);

// Looks at the command line and the environment only.
Eligibility EvaluateEligibility(const base::CommandLine& command_line,
                                base::Environment& environment);

// For the running process.
Eligibility EvaluateEligibilityForThisProcess();

}  // namespace cloud_chrome::analytics

#endif  // CHROME_BROWSER_CLOUD_CHROME_ANALYTICS_ANALYTICS_ELIGIBILITY_H_
