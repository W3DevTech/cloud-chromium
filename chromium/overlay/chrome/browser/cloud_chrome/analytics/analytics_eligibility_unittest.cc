// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/analytics/analytics_eligibility.h"

#include <map>
#include <string>

#include "base/command_line.h"
#include "base/environment.h"
#include "base/strings/cstring_view.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::analytics {
namespace {

class FakeEnvironment : public base::Environment {
 public:
  std::optional<std::string> GetVar(base::cstring_view variable_name) override {
    auto it = vars.find(std::string(variable_name));
    if (it == vars.end()) {
      return std::nullopt;
    }
    return it->second;
  }
  bool SetVar(base::cstring_view variable_name,
              const std::string& new_value) override {
    vars[std::string(variable_name)] = new_value;
    return true;
  }
  bool UnSetVar(base::cstring_view variable_name) override {
    return vars.erase(std::string(variable_name)) > 0;
  }
  std::map<std::string, std::string> vars;
};

Eligibility Evaluate(std::initializer_list<const char*> args,
                     FakeEnvironment* environment = nullptr) {
  base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
  for (const char* arg : args) {
    command_line.AppendSwitchASCII(arg, "");
  }
  FakeEnvironment empty;
  return EvaluateEligibility(command_line, environment ? *environment : empty);
}

TEST(AnalyticsEligibilityTest, AnOrdinaryLaunchMaySend) {
  EXPECT_TRUE(Evaluate({}).allowed());
  // Switches people really use do not block.
  EXPECT_TRUE(Evaluate({"no-sandbox", "user-data-dir", "profile-directory",
                        "no-first-run", "disable-gpu", "window-size",
                        "proxy-server", "host-resolver-rules",
                        "ignore-certificate-errors-spki-list", "incognito"})
                  .allowed());
}

TEST(AnalyticsEligibilityTest, AutomationAndSandboxSwitchesBlock) {
  for (const char* name :
       {"headless", "remote-debugging-port", "remote-debugging-pipe",
        "remote-debugging-address", "remote-allow-origins", "enable-automation",
        "cloud-chrome-native-bridge-token-file", "cloud-chrome-frame",
        "disable-background-networking", "use-mock-keychain"}) {
    const Eligibility result = Evaluate({"no-first-run", name});
    EXPECT_EQ(result.reason, BlockReason::kAutomationSwitch) << name;
    EXPECT_EQ(result.detail, name);
  }
}

TEST(AnalyticsEligibilityTest, TestSwitchesBlock) {
  for (const char* name :
       {"test-type", "enable-cloud-browsing", "disable-spaces",
        "spaces-follow-pref-for-testing",
        "cloudchromium-launcher-origin-for-testing",
        "cloudchromium-update-base-url-for-testing",
        "cloudchromium-update-public-key-for-testing",
        "anything-new-for-testing"}) {
    const Eligibility result = Evaluate({name});
    EXPECT_EQ(result.reason, BlockReason::kTestSwitch) << name;
    EXPECT_EQ(result.detail, name);
  }
}

TEST(AnalyticsEligibilityTest, TurningItOffForThisLaunchBlocks) {
  EXPECT_EQ(Evaluate({"disable-cloudchromium-analytics"}).reason,
            BlockReason::kDisabled);
  FakeEnvironment environment;
  environment.vars["CLOUDCHROMIUM_NO_ANALYTICS"] = "1";
  EXPECT_EQ(Evaluate({}, &environment).reason, BlockReason::kDisabled);
  environment.vars["CLOUDCHROMIUM_NO_ANALYTICS"] = "0";
  EXPECT_TRUE(Evaluate({}, &environment).allowed());
  environment.vars["CLOUDCHROMIUM_NO_ANALYTICS"] = "";
  EXPECT_TRUE(Evaluate({}, &environment).allowed());
}

TEST(AnalyticsEligibilityTest, CiVariablesBlock) {
  for (const char* variable : {"CI", "GITHUB_ACTIONS", "CHROME_HEADLESS"}) {
    FakeEnvironment environment;
    environment.vars[variable] = "true";
    const Eligibility result = Evaluate({}, &environment);
    EXPECT_EQ(result.reason, BlockReason::kEnvironment) << variable;
    EXPECT_EQ(result.detail, variable);
    environment.vars[variable] = "false";
    EXPECT_TRUE(Evaluate({}, &environment).allowed()) << variable;
    environment.vars[variable] = "";
    EXPECT_TRUE(Evaluate({}, &environment).allowed()) << variable;
  }
}

TEST(AnalyticsEligibilityTest, TheDetailNeverHoldsAValue) {
  base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
  command_line.AppendSwitchASCII("remote-debugging-port", "9222");
  FakeEnvironment environment;
  const Eligibility result = EvaluateEligibility(command_line, environment);
  EXPECT_EQ(result.detail, "remote-debugging-port");
}

TEST(AnalyticsEligibilityTest, TheStrongestReasonWinsAndOneIsEnough) {
  // Several reasons at once: still blocked, with the first kind named.
  EXPECT_FALSE(Evaluate({"headless", "test-type"}).allowed());
  EXPECT_EQ(Evaluate({"headless", "test-type"}).reason,
            BlockReason::kAutomationSwitch);
  EXPECT_EQ(Evaluate({"test-type", "disable-cloudchromium-analytics"}).reason,
            BlockReason::kDisabled);
}

}  // namespace
}  // namespace cloud_chrome::analytics
