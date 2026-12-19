// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/space_action_provider.h"

#include <string>
#include <vector>

#include "chrome/browser/cloud_chrome/command_bar/command_bar_matching.h"
#include "chrome/browser/cloud_chrome/command_bar/fake_command_bar_environment.h"
#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::command_bar {

namespace {

using Holder = spaces::SpaceControlLeaseRegistry::Holder;

std::vector<CommandBarRow> Provide(const FakeCommandBarEnvironment& env,
                                   std::string_view query_text = "") {
  const CommandBarQuery query(query_text);
  const CommandBarLeaseFacts facts = env.GetLeaseFacts();
  const std::string space = *env.current_space;
  return SpaceActionProvider().Provide(CommandBarProviderContext{
      .environment = &env,
      .facts = &facts,
      .current_space_id = &space,
      .scope = CommandBarScope::kCurrentSpace,
      .query = &query,
  });
}

const CommandBarRow* Find(const std::vector<CommandBarRow>& rows,
                          CommandBarItemKind kind) {
  for (const CommandBarRow& row : rows) {
    if (row.item.kind == kind) {
      return &row;
    }
  }
  return nullptr;
}

size_t Count(const std::vector<CommandBarRow>& rows, CommandBarItemKind kind) {
  size_t count = 0;
  for (const CommandBarRow& row : rows) {
    count += row.item.kind == kind;
  }
  return count;
}

// Three Spaces; the window is in "space-a" (the fake's default).
class SpaceActionProviderTest : public testing::Test {
 protected:
  SpaceActionProviderTest() {
    env_.spaces = {
        {"space-a", "Work"}, {"space-b", "Personal"}, {"space-c", ""}};
  }

  FakeCommandBarEnvironment env_;
};

}  // namespace

TEST_F(SpaceActionProviderTest, SwitchRowsCoverOtherSpacesOnly) {
  const std::vector<CommandBarRow> rows = Provide(env_);
  ASSERT_EQ(Count(rows, CommandBarItemKind::kSpaceSwitch), 2u);
  for (const CommandBarRow& row : rows) {
    if (row.item.kind != CommandBarItemKind::kSpaceSwitch) {
      continue;
    }
    EXPECT_NE(row.item.space_id, "space-a") << "current Space is not offered";
    EXPECT_TRUE(row.item.enabled);
    // Name only: no tab data and no lease state of another Space.
    EXPECT_EQ(row.item.subtitle, "Switch to Space");
    EXPECT_TRUE(row.item.url.empty());
    EXPECT_EQ(row.item.disabled_reason, CommandBarDisabledReason::kNone);
  }
}

TEST_F(SpaceActionProviderTest, UnnamedSpaceGetsPlaceholderTitle) {
  const std::vector<CommandBarRow> rows = Provide(env_, "untitled");
  ASSERT_EQ(rows.size(), 1u);
  EXPECT_EQ(rows[0].item.space_id, "space-c");
  EXPECT_EQ(rows[0].item.title, "Untitled Space");
}

TEST_F(SpaceActionProviderTest, NewLocalSpaceRowFollowsEnvironmentPredicate) {
  const CommandBarRow* row = nullptr;
  std::vector<CommandBarRow> rows = Provide(env_);
  row = Find(rows, CommandBarItemKind::kSpaceNewLocal);
  ASSERT_NE(row, nullptr);
  EXPECT_TRUE(row->item.enabled);

  env_.can_create_local_space = false;
  rows = Provide(env_);
  EXPECT_EQ(Find(rows, CommandBarItemKind::kSpaceNewLocal), nullptr);
}

TEST_F(SpaceActionProviderTest, NoControlRowForNeverPairedSpace) {
  const std::vector<CommandBarRow> rows = Provide(env_);
  EXPECT_EQ(Find(rows, CommandBarItemKind::kSpaceTakeover), nullptr);
  EXPECT_EQ(Find(rows, CommandBarItemKind::kSpaceHandback), nullptr);
}

// Take over / hand back exist for the current Space but are disabled: no
// native control transport exists, and the row is never faked.
TEST_F(SpaceActionProviderTest, TakeoverRowIsDisabledForAgentOwnedSpace) {
  env_.Pair(2);
  env_.SetLease(Holder::kAgent, 2, TestTime(2000));
  const std::vector<CommandBarRow> rows = Provide(env_);
  const CommandBarRow* takeover =
      Find(rows, CommandBarItemKind::kSpaceTakeover);
  ASSERT_NE(takeover, nullptr);
  EXPECT_EQ(Find(rows, CommandBarItemKind::kSpaceHandback), nullptr);
  EXPECT_FALSE(takeover->item.enabled);
  EXPECT_EQ(takeover->item.disabled_reason,
            CommandBarDisabledReason::kTakeoverUnavailable);
  EXPECT_FALSE(takeover->item.disabled_explanation.empty());
  EXPECT_EQ(takeover->item.space_id, "space-a");
  EXPECT_EQ(takeover->item.subtitle, "An agent is controlling this Space");
}

TEST_F(SpaceActionProviderTest, HandbackRowIsDisabledForHumanOwnedSpace) {
  env_.Pair(2);
  env_.SetLease(Holder::kHuman, 2, TestTime(2000));
  const std::vector<CommandBarRow> rows = Provide(env_);
  const CommandBarRow* handback =
      Find(rows, CommandBarItemKind::kSpaceHandback);
  ASSERT_NE(handback, nullptr);
  EXPECT_EQ(Find(rows, CommandBarItemKind::kSpaceTakeover), nullptr);
  EXPECT_FALSE(handback->item.enabled);
  EXPECT_EQ(handback->item.disabled_reason,
            CommandBarDisabledReason::kTakeoverUnavailable);
}

// With an expired or replaced lease the row is still the disabled Take over
// row; it never turns into a Hand back for a lease the policy does not honor.
TEST_F(SpaceActionProviderTest, ExpiredOrReplacedLeaseIsNotHandback) {
  env_.Pair(2);
  env_.SetLease(Holder::kHuman, 2, TestTime(500));  // Expired at now=1000.
  std::vector<CommandBarRow> rows = Provide(env_);
  EXPECT_NE(Find(rows, CommandBarItemKind::kSpaceTakeover), nullptr);
  EXPECT_EQ(Find(rows, CommandBarItemKind::kSpaceHandback), nullptr);

  env_.SetLease(Holder::kHuman, 1, TestTime(2000));  // Wrong generation.
  rows = Provide(env_);
  const CommandBarRow* takeover =
      Find(rows, CommandBarItemKind::kSpaceTakeover);
  ASSERT_NE(takeover, nullptr);
  EXPECT_EQ(takeover->item.subtitle,
            "This Space's runtime was replaced; waiting for a new lease");
}

TEST_F(SpaceActionProviderTest, SignInIsAnExplainedDisabledPlaceholder) {
  const std::vector<CommandBarRow> rows = Provide(env_);
  const CommandBarRow* sign_in = Find(rows, CommandBarItemKind::kSignIn);
  ASSERT_NE(sign_in, nullptr);
  EXPECT_FALSE(sign_in->item.enabled);
  EXPECT_EQ(sign_in->item.disabled_reason,
            CommandBarDisabledReason::kSignInUnavailable);
  EXPECT_FALSE(sign_in->item.disabled_explanation.empty());
}

TEST_F(SpaceActionProviderTest, QueryFiltersActions) {
  env_.Pair(2);
  std::vector<CommandBarRow> rows = Provide(env_, "personal");
  ASSERT_EQ(rows.size(), 1u);
  EXPECT_EQ(rows[0].item.kind, CommandBarItemKind::kSpaceSwitch);

  rows = Provide(env_, "take over");
  ASSERT_EQ(rows.size(), 1u);
  EXPECT_EQ(rows[0].item.kind, CommandBarItemKind::kSpaceTakeover);

  EXPECT_TRUE(Provide(env_, "zzz").empty());
}

}  // namespace cloud_chrome::command_bar
