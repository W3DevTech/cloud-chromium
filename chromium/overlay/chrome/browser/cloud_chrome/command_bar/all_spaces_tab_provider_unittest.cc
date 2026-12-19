// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/all_spaces_tab_provider.h"

#include <string>
#include <utility>
#include <vector>

#include "chrome/browser/cloud_chrome/command_bar/command_bar_matching.h"
#include "chrome/browser/cloud_chrome/command_bar/fake_command_bar_environment.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::command_bar {

namespace {

CommandBarEnvironment::OtherSpaceTab OtherTab(std::string space_id,
                                              std::string space_name,
                                              int32_t id,
                                              std::string title,
                                              std::string url,
                                              int64_t last_active_seconds) {
  CommandBarEnvironment::OtherSpaceTab tab;
  tab.space_id = std::move(space_id);
  tab.space_name = std::move(space_name);
  tab.tab_id = id;
  tab.title = std::move(title);
  tab.url = std::move(url);
  tab.last_active = TestTime(last_active_seconds);
  return tab;
}

std::vector<CommandBarRow> Provide(const FakeCommandBarEnvironment& env,
                                   CommandBarScope scope,
                                   std::string_view query_text = "") {
  const CommandBarQuery query(query_text);
  const CommandBarLeaseFacts facts = env.GetLeaseFacts();
  const std::string space = *env.current_space;
  return AllSpacesTabProvider().Provide(CommandBarProviderContext{
      .environment = &env,
      .facts = &facts,
      .current_space_id = &space,
      .scope = scope,
      .query = &query,
  });
}

std::vector<int32_t> TabIds(const std::vector<CommandBarRow>& rows) {
  std::vector<int32_t> ids;
  for (const CommandBarRow& row : rows) {
    ids.push_back(row.tab_id);
  }
  return ids;
}

}  // namespace

TEST(AllSpacesTabProviderTest, DefaultScopeProducesNothingAndReadsNothing) {
  FakeCommandBarEnvironment env;
  env.other_space_tabs = {
      OtherTab("space-b", "Personal", 101, "Budget", "https://b.example/", 10)};

  EXPECT_TRUE(Provide(env, CommandBarScope::kCurrentSpace).empty());
  EXPECT_TRUE(Provide(env, CommandBarScope::kCurrentSpace, "budget").empty());
  // Not merely filtered: other Spaces' tabs are not even loaded by default.
  EXPECT_EQ(env.list_other_space_tabs_calls, 0);
}

TEST(AllSpacesTabProviderTest, AllSpacesScopeLabelsRowsWithTheSpaceName) {
  FakeCommandBarEnvironment env;
  env.other_space_tabs = {
      OtherTab("space-b", "Personal", 101, "Budget", "https://b.example/x", 10)};

  const std::vector<CommandBarRow> rows =
      Provide(env, CommandBarScope::kAllSpaces);
  ASSERT_EQ(rows.size(), 1u);
  EXPECT_EQ(env.list_other_space_tabs_calls, 1);
  EXPECT_EQ(rows[0].item.kind, CommandBarItemKind::kOtherSpaceTab);
  EXPECT_EQ(rows[0].item.title, "Budget");
  EXPECT_EQ(rows[0].item.subtitle, "https://b.example/x");
  EXPECT_EQ(rows[0].item.space_label, "Personal");
  EXPECT_EQ(rows[0].item.space_id, "space-b");
  EXPECT_EQ(rows[0].item.location, CommandBarLocation::kLocal);
  EXPECT_TRUE(rows[0].item.enabled);
  EXPECT_EQ(rows[0].tab_id, 101);
  // No favicon lookup: a URL of one Space is not looked up in another's
  // profile.
  EXPECT_TRUE(rows[0].item.url.empty());
}

TEST(AllSpacesTabProviderTest, QueryMatchesTitleUrlAndSpaceName) {
  FakeCommandBarEnvironment env;
  env.other_space_tabs = {
      OtherTab("space-b", "Personal", 101, "Budget", "https://b.example/", 10),
      OtherTab("space-c", "Research", 201, "Roadmap", "https://r.example/", 20),
  };
  EXPECT_EQ(TabIds(Provide(env, CommandBarScope::kAllSpaces, "road")),
            std::vector<int32_t>{201});
  EXPECT_EQ(TabIds(Provide(env, CommandBarScope::kAllSpaces, "b.example")),
            std::vector<int32_t>{101});
  EXPECT_EQ(TabIds(Provide(env, CommandBarScope::kAllSpaces, "research")),
            std::vector<int32_t>{201});
  EXPECT_TRUE(Provide(env, CommandBarScope::kAllSpaces, "zzz").empty());
}

TEST(AllSpacesTabProviderTest, CurrentSpaceTabsAreNeverProduced) {
  FakeCommandBarEnvironment env;
  // Misbehaving environment: reports a tab of the current Space as "other".
  env.other_space_tabs = {
      OtherTab("space-a", "Work", 1, "Own", "https://own.example/", 10),
      OtherTab("space-b", "Personal", 101, "Budget", "https://b.example/", 10)};
  EXPECT_EQ(TabIds(Provide(env, CommandBarScope::kAllSpaces)),
            std::vector<int32_t>{101});
}

TEST(AllSpacesTabProviderTest, MissingTitleAndNameFallBack) {
  FakeCommandBarEnvironment env;
  env.other_space_tabs = {
      OtherTab("space-b", "", 101, "", "https://b.example/", 10)};
  const std::vector<CommandBarRow> rows =
      Provide(env, CommandBarScope::kAllSpaces);
  ASSERT_EQ(rows.size(), 1u);
  EXPECT_EQ(rows[0].item.title, "https://b.example/");
  EXPECT_EQ(rows[0].item.space_label, "Untitled Space");
}

TEST(AllSpacesTabProviderTest, OrdersByMatchThenRecencyAndIsBounded) {
  FakeCommandBarEnvironment env;
  env.other_space_tabs = {
      OtherTab("space-b", "Personal", 101, "Old", "https://x/", 10),
      OtherTab("space-b", "Personal", 102, "New", "https://y/", 30),
      OtherTab("space-c", "Research", 201, "Mid", "https://z/", 20),
  };
  EXPECT_EQ(TabIds(Provide(env, CommandBarScope::kAllSpaces)),
            (std::vector<int32_t>{102, 201, 101}));

  env.other_space_tabs.clear();
  for (int i = 0; i < 150; ++i) {
    env.other_space_tabs.push_back(
        OtherTab("space-b", "Personal", i, "Tab", "https://t/", i));
  }
  EXPECT_EQ(Provide(env, CommandBarScope::kAllSpaces).size(),
            AllSpacesTabProvider::kMaxRows);
}

// Decided by the user: the TARGET Space's lease decides whether a row can be
// activated. Denied rows stay listed, disabled, with a stable reason.
TEST(AllSpacesTabProviderTest, TargetSpaceLeaseDisablesOnlyThatSpacesRows) {
  FakeCommandBarEnvironment env;
  env.spaces = {{"space-a", "Work"},
                {"space-b", "Personal"},
                {"space-c", "Research"},
                {"space-d", "Archive"},
                {"space-e", "Lab"}};
  env.other_space_tabs = {
      OtherTab("space-b", "Personal", 101, "B1", "https://b/1", 50),
      OtherTab("space-b", "Personal", 102, "B2", "https://b/2", 40),
      OtherTab("space-c", "Research", 201, "C1", "https://c/1", 30),
      OtherTab("space-d", "Archive", 301, "D1", "https://d/1", 20),
      OtherTab("space-e", "Lab", 401, "E1", "https://e/1", 10),
  };
  env.PairSpace("space-b", 3);
  env.SetSpaceLease("space-b", spaces::SpaceControlLeaseRegistry::Holder::kAgent,
                    3, TestTime(5000));
  env.PairSpace("space-c", 3);
  env.SetSpaceLease("space-c", spaces::SpaceControlLeaseRegistry::Holder::kHuman,
                    3, TestTime(500));  // Expired at now=1000.
  env.PairSpace("space-d", 4);
  env.SetSpaceLease("space-d", spaces::SpaceControlLeaseRegistry::Holder::kHuman,
                    3, TestTime(5000));  // Runtime replaced.
  // space-e: no lease at all.

  const std::vector<CommandBarRow> rows =
      Provide(env, CommandBarScope::kAllSpaces);
  ASSERT_EQ(rows.size(), 5u);
  for (const CommandBarRow& row : rows) {
    SCOPED_TRACE(row.item.title);
    if (row.item.space_id == "space-b") {
      EXPECT_FALSE(row.item.enabled);
      EXPECT_EQ(DisabledReasonCode(row.item.disabled_reason),
                "AGENT_OWNS_SPACE");
    } else if (row.item.space_id == "space-c") {
      EXPECT_FALSE(row.item.enabled);
      EXPECT_EQ(DisabledReasonCode(row.item.disabled_reason), "LEASE_EXPIRED");
    } else if (row.item.space_id == "space-d") {
      EXPECT_FALSE(row.item.enabled);
      EXPECT_EQ(DisabledReasonCode(row.item.disabled_reason),
                "RUNTIME_REPLACED");
    } else {
      EXPECT_TRUE(row.item.enabled);
      EXPECT_EQ(row.item.disabled_reason, CommandBarDisabledReason::kNone);
    }
    EXPECT_EQ(row.item.enabled, row.item.disabled_explanation.empty());
  }
}

// The current Space's own lease is irrelevant to the target's rows.
TEST(AllSpacesTabProviderTest, CurrentSpaceLeaseDoesNotDisableTargetRows) {
  FakeCommandBarEnvironment env;
  env.spaces = {{"space-a", "Work"}, {"space-b", "Personal"}};
  env.other_space_tabs = {
      OtherTab("space-b", "Personal", 101, "B1", "https://b/1", 10)};
  env.Pair(1);
  env.SetLease(spaces::SpaceControlLeaseRegistry::Holder::kAgent, 1,
               TestTime(5000));
  const std::vector<CommandBarRow> rows =
      Provide(env, CommandBarScope::kAllSpaces);
  ASSERT_EQ(rows.size(), 1u);
  EXPECT_TRUE(rows[0].item.enabled);
}

}  // namespace cloud_chrome::command_bar
