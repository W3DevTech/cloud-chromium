// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Unit tests for the chrome://cloud-chrome-status checklist state mapping.
// The mapping is the single status model; these tests pin every row's
// pass/fail/unknown behaviour and the reason text rules.

#include "chrome/browser/cloud_chrome/status/cloud_status_model.h"

#include <string>
#include <vector>

#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::status {
namespace {

const CloudStatusCheck* FindRow(const std::vector<CloudStatusCheck>& checks,
                                std::string_view label) {
  for (const CloudStatusCheck& check : checks) {
    if (check.label == label) {
      return &check;
    }
  }
  return nullptr;
}

CloudStatusInputs::ActiveSpace BoundSpace() {
  CloudStatusInputs::ActiveSpace space;
  space.label = "Space 1";
  space.registered = true;
  space.runtime_generation = 3;
  space.lease_holder = CloudLeaseHolder::kHuman;
  space.lease_epoch = 2;
  space.lease_active = true;
  return space;
}

CloudStatusInputs FullPassInputs() {
  CloudStatusInputs inputs;
  inputs.cloud_browsing_enabled = true;
  inputs.relaunch_pending = false;
  inputs.signed_in = true;
  inputs.control_plane = CloudStatusInputs::ControlPlane{};
  inputs.active_space = BoundSpace();
  inputs.command_bar = CloudStatusInputs::CommandBar{.available = true};
  inputs.last_error = "";
  return inputs;
}

}  // namespace

TEST(CloudStatusModelTest, EveryRowPresentInOrder) {
  const auto checks = ComputeCloudStatusChecks(FullPassInputs());
  ASSERT_EQ(7u, checks.size());
  EXPECT_EQ("Cloud browsing", checks[0].label);
  EXPECT_EQ("Relaunch", checks[1].label);
  EXPECT_EQ("Sign-in", checks[2].label);
  EXPECT_EQ("Control plane", checks[3].label);
  EXPECT_EQ("Active Space", checks[4].label);
  EXPECT_EQ("Command bar", checks[5].label);
  EXPECT_EQ("Last error", checks[6].label);
}

TEST(CloudStatusModelTest, PassRowsMapToPass) {
  const auto checks = ComputeCloudStatusChecks(FullPassInputs());
  EXPECT_NE(nullptr, FindRow(checks, "Cloud browsing"));
  const auto* relaunch = FindRow(checks, "Relaunch");
  ASSERT_NE(nullptr, relaunch);
  EXPECT_EQ(CloudStatusState::kPass, relaunch->state);
  const auto* space = FindRow(checks, "Active Space");
  ASSERT_NE(nullptr, space);
  EXPECT_EQ(CloudStatusState::kPass, space->state);
  EXPECT_EQ("Space 1 — runtime generation 3, Human holds control (epoch 2)",
            space->detail);
  const auto* command_bar = FindRow(checks, "Command bar");
  ASSERT_NE(nullptr, command_bar);
  EXPECT_EQ(CloudStatusState::kPass, command_bar->state);
  const auto* sign_in = FindRow(checks, "Sign-in");
  ASSERT_NE(nullptr, sign_in);
  EXPECT_EQ(CloudStatusState::kPass, sign_in->state);
  EXPECT_EQ("Signed in", sign_in->detail);
}

TEST(CloudStatusModelTest, CloudBrowsingOffFailsWithNextAction) {
  auto inputs = FullPassInputs();
  inputs.cloud_browsing_enabled = false;
  const auto checks = ComputeCloudStatusChecks(inputs);
  const auto* browsing = FindRow(checks, "Cloud browsing");
  ASSERT_NE(nullptr, browsing);
  EXPECT_EQ(CloudStatusState::kFail, browsing->state);
  EXPECT_EQ("Off", browsing->detail);
  EXPECT_NE(std::string::npos,
            browsing->reason.find("chrome://settings/labs"));
}

TEST(CloudStatusModelTest, MissingNativeDataAreUnknownWithReasons) {
  CloudStatusInputs inputs;
  inputs.cloud_browsing_enabled = true;
  const auto checks = ComputeCloudStatusChecks(inputs);
  for (std::string_view label :
       {"Relaunch", "Sign-in", "Control plane", "Last error"}) {
    const CloudStatusCheck* row = FindRow(checks, label);
    ASSERT_NE(nullptr, row) << label;
    EXPECT_EQ(CloudStatusState::kUnknown, row->state) << label;
    // Unknown rows explain why, naming what the build does not have.
    EXPECT_NE(std::string::npos, row->reason.find("This build")) << label;
  }
  const auto* control_plane = FindRow(checks, "Control plane");
  ASSERT_NE(nullptr, control_plane);
  EXPECT_EQ("Not configured", control_plane->detail);
  const auto* last_error = FindRow(checks, "Last error");
  ASSERT_NE(nullptr, last_error);
  EXPECT_EQ("None recorded", last_error->detail);
}

TEST(CloudStatusModelTest, UnknownRowsNeverClaimUnknownDataWorks) {
  // The unknown reason must not promise that the part works.
  CloudStatusInputs inputs;
  inputs.cloud_browsing_enabled = true;
  const auto checks = ComputeCloudStatusChecks(inputs);
  for (const CloudStatusCheck& check : checks) {
    if (check.state != CloudStatusState::kUnknown) {
      continue;
    }
    EXPECT_EQ(std::string::npos, check.reason.find("is on")) << check.label;
    EXPECT_EQ(std::string::npos, check.reason.find("Reachable"))
        << check.label;
  }
}

TEST(CloudStatusModelTest, UnboundSpaceWindowIsUnknownNotPass) {
  CloudStatusInputs inputs;
  inputs.cloud_browsing_enabled = true;
  CloudStatusInputs::ActiveSpace space;
  space.label = "Space";
  inputs.active_space = space;
  const auto checks = ComputeCloudStatusChecks(inputs);
  const auto* row = FindRow(checks, "Active Space");
  ASSERT_NE(nullptr, row);
  EXPECT_EQ(CloudStatusState::kUnknown, row->state);
  EXPECT_NE(std::string::npos, row->reason.find("registered Space"));
}

TEST(CloudStatusModelTest, RegisteredLocalSpaceWithoutRuntimePassesHonestly) {
  // An unpaired local Space is a working Space with no cloud runtime; the
  // row passes and the detail says so instead of showing a fake generation.
  auto inputs = FullPassInputs();
  inputs.active_space->runtime_generation = std::nullopt;
  inputs.active_space->lease_holder = CloudLeaseHolder::kNone;
  inputs.active_space->lease_epoch = 0;
  const auto checks = ComputeCloudStatusChecks(inputs);
  const auto* row = FindRow(checks, "Active Space");
  ASSERT_NE(nullptr, row);
  EXPECT_EQ(CloudStatusState::kPass, row->state);
  EXPECT_NE(std::string::npos, row->detail.find("no cloud runtime yet"));
  EXPECT_NE(std::string::npos, row->detail.find("no active lease"));
}

TEST(CloudStatusModelTest, NoSpaceWindowFails) {
  CloudStatusInputs inputs;
  inputs.cloud_browsing_enabled = true;
  const auto checks = ComputeCloudStatusChecks(inputs);
  const auto* row = FindRow(checks, "Active Space");
  ASSERT_NE(nullptr, row);
  EXPECT_EQ(CloudStatusState::kFail, row->state);
  EXPECT_EQ("No Space window", row->detail);
}

TEST(CloudStatusModelTest, CommandBarUnavailableFailsWithQa03Reason) {
  CloudStatusInputs inputs;
  inputs.cloud_browsing_enabled = true;
  inputs.command_bar = CloudStatusInputs::CommandBar{.available = false};
  const auto checks = ComputeCloudStatusChecks(inputs);
  const auto* row = FindRow(checks, "Command bar");
  ASSERT_NE(nullptr, row);
  EXPECT_EQ(CloudStatusState::kFail, row->state);
  EXPECT_EQ("Unavailable", row->detail);
  // Names the failing part and the next action.
  EXPECT_NE(std::string::npos,
            row->reason.find("CloudChromeCommandBar"));
}

TEST(CloudStatusModelTest, NoCommandBarDatumFails) {
  CloudStatusInputs inputs;
  inputs.cloud_browsing_enabled = true;
  const auto checks = ComputeCloudStatusChecks(inputs);
  const auto* row = FindRow(checks, "Command bar");
  ASSERT_NE(nullptr, row);
  EXPECT_EQ(CloudStatusState::kFail, row->state);
}

TEST(CloudStatusModelTest, ExpiredLeaseIsShownAsExpired) {
  auto inputs = FullPassInputs();
  inputs.active_space->lease_active = false;
  inputs.active_space->lease_expired = true;
  const auto checks = ComputeCloudStatusChecks(inputs);
  const auto* row = FindRow(checks, "Active Space");
  ASSERT_NE(nullptr, row);
  EXPECT_EQ(CloudStatusState::kPass, row->state);
  EXPECT_NE(std::string::npos, row->detail.find("expired"));
}

TEST(CloudStatusModelTest, AgentLeaseNamesAgent) {
  auto inputs = FullPassInputs();
  inputs.active_space->lease_holder = CloudLeaseHolder::kAgent;
  const auto checks = ComputeCloudStatusChecks(inputs);
  const auto* row = FindRow(checks, "Active Space");
  ASSERT_NE(nullptr, row);
  EXPECT_NE(std::string::npos, row->detail.find("Agent holds control"));
}

TEST(CloudStatusModelTest, LastErrorReportsItsStableCode) {
  auto inputs = FullPassInputs();
  inputs.last_error = std::string("LEASE_EXPIRED");
  const auto checks = ComputeCloudStatusChecks(inputs);
  const auto* row = FindRow(checks, "Last error");
  ASSERT_NE(nullptr, row);
  EXPECT_EQ(CloudStatusState::kFail, row->state);
  EXPECT_EQ("LEASE_EXPIRED", row->detail);
}

TEST(CloudStatusModelTest, PendingRelaunchFails) {
  auto inputs = FullPassInputs();
  inputs.relaunch_pending = true;
  const auto checks = ComputeCloudStatusChecks(inputs);
  const auto* row = FindRow(checks, "Relaunch");
  ASSERT_NE(nullptr, row);
  EXPECT_EQ(CloudStatusState::kFail, row->state);
  EXPECT_NE(std::string::npos, row->reason.find("Relaunch"));
}

TEST(CloudStatusModelTest, RedactEndpointDropsPathAndCredentials) {
  EXPECT_EQ("https://worker.example.com",
            RedactEndpoint("https://user:pass@worker.example.com/tenant/x"));
  EXPECT_EQ("https://worker.example.com:8443",
            RedactEndpoint("https://worker.example.com:8443/?token=z"));
  EXPECT_EQ("http://127.0.0.1:3000", RedactEndpoint("http://127.0.0.1:3000/"));
}

TEST(CloudStatusModelTest, RedactEndpointRejectsGarbage) {
  EXPECT_EQ("", RedactEndpoint(""));
  EXPECT_EQ("", RedactEndpoint("not a url"));
  EXPECT_EQ("", RedactEndpoint("chrome://cloud-chrome-status"));
  EXPECT_EQ("", RedactEndpoint("file:///etc/passwd"));
}

TEST(CloudStatusModelTest, CloudSandboxReplacesSignInRows) {
  using State = CloudStatusInputs::CloudSandbox::State;
  CloudStatusInputs inputs = FullPassInputs();
  inputs.cloud_sandbox = CloudStatusInputs::CloudSandbox{};
  auto checks = ComputeCloudStatusChecks(inputs);
  ASSERT_EQ(7u, checks.size());
  EXPECT_EQ("System ID", checks[2].label);
  EXPECT_EQ(CloudStatusState::kUnknown, checks[2].state);
  EXPECT_EQ("Cloud sandbox", checks[3].label);
  EXPECT_EQ(CloudStatusState::kUnknown, checks[3].state);
  EXPECT_EQ(nullptr, FindRow(checks, "Sign-in"));
  EXPECT_EQ(nullptr, FindRow(checks, "Control plane"));

  inputs.cloud_sandbox->system_id = "inst_123";
  inputs.cloud_sandbox->state = State::kWaitlist;
  inputs.cloud_sandbox->message = "On the waitlist.";
  checks = ComputeCloudStatusChecks(inputs);
  EXPECT_EQ(CloudStatusState::kPass, checks[2].state);
  EXPECT_EQ("inst_123", checks[2].detail);
  EXPECT_EQ(CloudStatusState::kFail, checks[3].state);
  EXPECT_EQ("Waiting for approval", checks[3].detail);
  EXPECT_EQ("On the waitlist.", checks[3].reason);

  inputs.cloud_sandbox->state = State::kRunning;
  inputs.cloud_sandbox->worker_origin =
      "https://box-1.on.boat.dev/secret/path?token=x";
  checks = ComputeCloudStatusChecks(inputs);
  EXPECT_EQ(CloudStatusState::kPass, checks[3].state);
  EXPECT_EQ("https://box-1.on.boat.dev", checks[3].detail);
}

TEST(CloudStatusModelTest, NoAccountService_NoAccountRows) {
  const auto checks = ComputeCloudStatusChecks(FullPassInputs());
  EXPECT_EQ(nullptr, FindRow(checks, "Account"));
  EXPECT_EQ(nullptr, FindRow(checks, "Linked"));
}

TEST(CloudStatusModelTest, SignedOutAccountIsUnknownNotAFailure) {
  CloudStatusInputs inputs = FullPassInputs();
  inputs.cloud_sandbox = CloudStatusInputs::CloudSandbox{};
  inputs.account = CloudStatusInputs::Account{};
  const auto checks = ComputeCloudStatusChecks(inputs);
  ASSERT_EQ(9u, checks.size());
  // Right after the sandbox rows and before the Space rows.
  EXPECT_EQ("Cloud sandbox", checks[3].label);
  EXPECT_EQ("Account", checks[4].label);
  EXPECT_EQ("Linked", checks[5].label);
  EXPECT_EQ("Active Space", checks[6].label);
  EXPECT_EQ(CloudStatusState::kUnknown, checks[4].state);
  EXPECT_EQ("Not signed in", checks[4].detail);
  EXPECT_EQ(CloudStatusState::kUnknown, checks[5].state);
  EXPECT_EQ("No", checks[5].detail);
  EXPECT_FALSE(checks[4].reason.empty());
  EXPECT_FALSE(checks[5].reason.empty());
}

TEST(CloudStatusModelTest, SignedInLinkedAccountPasses) {
  CloudStatusInputs inputs = FullPassInputs();
  inputs.account = CloudStatusInputs::Account{
      .signed_in = true, .display_name = "ada@example.test", .linked = true};
  const auto checks = ComputeCloudStatusChecks(inputs);
  const auto* account = FindRow(checks, "Account");
  ASSERT_NE(nullptr, account);
  EXPECT_EQ(CloudStatusState::kPass, account->state);
  EXPECT_EQ("ada@example.test", account->detail);
  const auto* linked = FindRow(checks, "Linked");
  ASSERT_NE(nullptr, linked);
  EXPECT_EQ(CloudStatusState::kPass, linked->state);
  EXPECT_EQ("Yes", linked->detail);
}

TEST(CloudStatusModelTest, SignedInButUnlinkedAccount) {
  CloudStatusInputs inputs = FullPassInputs();
  inputs.account = CloudStatusInputs::Account{
      .signed_in = true, .display_name = "ada@example.test"};

  // Not linked yet and nothing failed: unknown, with the next step.
  auto checks = ComputeCloudStatusChecks(inputs);
  const auto* linked = FindRow(checks, "Linked");
  ASSERT_NE(nullptr, linked);
  EXPECT_EQ(CloudStatusState::kUnknown, linked->state);
  EXPECT_EQ("No", linked->detail);

  inputs.account->linking = true;
  checks = ComputeCloudStatusChecks(inputs);
  EXPECT_EQ("Linking", FindRow(checks, "Linked")->detail);

  // A failed link is a failure and carries the server's reason.
  inputs.account->linking = false;
  inputs.account->link_error = "The cloud service did not answer.";
  checks = ComputeCloudStatusChecks(inputs);
  linked = FindRow(checks, "Linked");
  EXPECT_EQ(CloudStatusState::kFail, linked->state);
  EXPECT_EQ("The cloud service did not answer.", linked->reason);
  // The account itself is still signed in.
  EXPECT_EQ(CloudStatusState::kPass, FindRow(checks, "Account")->state);
}

TEST(CloudStatusModelTest, SignedInWithoutDisplayNameStillShowsSignedIn) {
  CloudStatusInputs inputs = FullPassInputs();
  inputs.account = CloudStatusInputs::Account{.signed_in = true};
  const auto checks = ComputeCloudStatusChecks(inputs);
  EXPECT_EQ("Signed in", FindRow(checks, "Account")->detail);
}

TEST(CloudStatusModelTest, OwnComputersAreListedAfterTheOtherRows) {
  CloudStatusInputs inputs;
  const size_t without = ComputeCloudStatusChecks(inputs).size();
  inputs.computers.push_back({.name = "Studio Linux",
                              .address = "100.101.102.103",
                              .state = CloudStatusState::kPass,
                              .label = "Connected",
                              .reason = "Tabs moved there run on it."});
  inputs.computers.push_back({.name = "Attic",
                              .address = "100.101.102.104",
                              .state = CloudStatusState::kFail,
                              .label = "Asleep or offline",
                              .reason = "Attic is not answering."});
  const auto checks = ComputeCloudStatusChecks(inputs);
  ASSERT_EQ(without + 2, checks.size());
  EXPECT_EQ("Computer: Studio Linux", checks[without].label);
  EXPECT_EQ(CloudStatusState::kPass, checks[without].state);
  EXPECT_EQ("Connected \u00b7 100.101.102.103", checks[without].detail);
  EXPECT_EQ("Computer: Attic", checks[without + 1].label);
  EXPECT_EQ(CloudStatusState::kFail, checks[without + 1].state);
  EXPECT_EQ("Attic is not answering.", checks[without + 1].reason);
  // Cloud browsing being off is no failure for someone with a computer.
  EXPECT_EQ(CloudStatusState::kUnknown, checks[0].state);
  EXPECT_NE(std::string::npos, checks[0].reason.find("do not need it"));
}

}  // namespace cloud_chrome::status
