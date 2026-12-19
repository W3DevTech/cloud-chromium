// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/analytics/analytics_eligibility.h"

#include <array>
#include <memory>
#include <optional>
#include <string_view>

#include "base/command_line.h"
#include "base/environment.h"
#include "base/strings/string_util.h"

namespace cloud_chrome::analytics {
namespace {

// What a cloud sandbox or an automation run passes. The control plane starts a
// sandbox's browser with --remote-debugging-port (and --headless=new when it
// has no display); every harness drives the browser the same way.
constexpr auto kAutomationSwitches = std::to_array<std::string_view>({
    "headless",
    "remote-debugging-port",
    "remote-debugging-pipe",
    "remote-debugging-address",
    "remote-allow-origins",
    "enable-automation",
    // The paired native browser and the worker's frame stream.
    "cloud-chrome-native-bridge-token-file",
    "cloud-chrome-frame",
    // Harnesses start browsers that must not talk to anything on their own.
    "disable-background-networking",
    "use-mock-keychain",
});

// What only tests pass.
constexpr auto kTestSwitches = std::to_array<std::string_view>({
    "test-type",
    "enable-cloud-browsing",
    "disable-spaces",
    "spaces-follow-pref-for-testing",
});

constexpr char kDisableSwitch[] = "disable-cloudchromium-analytics";
constexpr char kDisableVariable[] = "CLOUDCHROMIUM_NO_ANALYTICS";

// Set by CI systems and by Chromium's own test infrastructure.
constexpr auto kEnvironmentVariables = std::to_array<std::string_view>({
    "CI",
    "GITHUB_ACTIONS",
    "CHROME_HEADLESS",
});

bool EndsWithForTesting(const std::string& name) {
  return base::EndsWith(name, "for-testing", base::CompareCase::SENSITIVE);
}

}  // namespace

bool IsAutomationSwitch(const std::string& name) {
  for (std::string_view automation : kAutomationSwitches) {
    if (name == automation) {
      return true;
    }
  }
  return false;
}

bool IsTestSwitch(const std::string& name) {
  for (std::string_view test : kTestSwitches) {
    if (name == test) {
      return true;
    }
  }
  return EndsWithForTesting(name);
}

Eligibility EvaluateEligibility(const base::CommandLine& command_line,
                                base::Environment& environment) {
  // Go through every switch rather than asking for a fixed list, so a switch
  // spelled "--Remote-Debugging-Port=0" or one added later is seen too.
  for (const auto& [name, value] : command_line.GetSwitches()) {
    const std::string lower = base::ToLowerASCII(name);
    if (lower == kDisableSwitch) {
      return {BlockReason::kDisabled, lower};
    }
  }
  for (const auto& [name, value] : command_line.GetSwitches()) {
    const std::string lower = base::ToLowerASCII(name);
    if (IsAutomationSwitch(lower)) {
      return {BlockReason::kAutomationSwitch, lower};
    }
  }
  for (const auto& [name, value] : command_line.GetSwitches()) {
    const std::string lower = base::ToLowerASCII(name);
    if (IsTestSwitch(lower)) {
      return {BlockReason::kTestSwitch, lower};
    }
  }
  if (std::optional<std::string> value = environment.GetVar(kDisableVariable);
      value && !value->empty() && *value != "0") {
    return {BlockReason::kDisabled, kDisableVariable};
  }
  for (std::string_view variable : kEnvironmentVariables) {
    if (std::optional<std::string> value = environment.GetVar(std::string(variable));
        value && !value->empty() && *value != "0" && *value != "false") {
      return {BlockReason::kEnvironment, std::string(variable)};
    }
  }
  return {};
}

Eligibility EvaluateEligibilityForThisProcess() {
  std::unique_ptr<base::Environment> environment = base::Environment::Create();
  return EvaluateEligibility(*base::CommandLine::ForCurrentProcess(),
                             *environment);
}

}  // namespace cloud_chrome::analytics
