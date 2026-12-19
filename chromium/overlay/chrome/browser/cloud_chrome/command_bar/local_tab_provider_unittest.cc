// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/local_tab_provider.h"

#include <string>
#include <vector>

#include "chrome/browser/cloud_chrome/command_bar/command_bar_matching.h"
#include "chrome/browser/cloud_chrome/command_bar/fake_command_bar_environment.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::command_bar {

namespace {

CommandBarEnvironment::OpenTab Tab(int32_t id,
                                   std::string title,
                                   std::string url,
                                   int64_t last_active_seconds) {
  CommandBarEnvironment::OpenTab tab;
  tab.tab_id = id;
  tab.title = std::move(title);
  tab.url = std::move(url);
  tab.last_active = TestTime(last_active_seconds);
  return tab;
}

std::vector<CommandBarRow> Provide(const FakeCommandBarEnvironment& env,
                                   std::string_view query_text) {
  const CommandBarQuery query(query_text);
  const CommandBarLeaseFacts facts = env.GetLeaseFacts();
  const std::string space = *env.current_space;
  return LocalTabProvider().Provide(CommandBarProviderContext{
      .environment = &env,
      .facts = &facts,
      .current_space_id = &space,
      .scope = CommandBarScope::kCurrentSpace,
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

TEST(LocalTabProviderTest, RowsDescribeCurrentSpaceTabs) {
  FakeCommandBarEnvironment env;
  env.tabs = {Tab(7, "Docs", "https://docs.example/a", 10)};

  const std::vector<CommandBarRow> rows = Provide(env, "");
  ASSERT_EQ(rows.size(), 1u);
  EXPECT_EQ(rows[0].item.kind, CommandBarItemKind::kOpenTab);
  EXPECT_EQ(rows[0].item.title, "Docs");
  EXPECT_EQ(rows[0].item.url, "https://docs.example/a");
  EXPECT_EQ(rows[0].item.space_id, "space-a");
  EXPECT_EQ(rows[0].item.location, CommandBarLocation::kLocal);
  EXPECT_TRUE(rows[0].item.enabled);
  EXPECT_EQ(rows[0].item.disabled_reason, CommandBarDisabledReason::kNone);
  EXPECT_EQ(rows[0].tab_id, 7);
}

TEST(LocalTabProviderTest, EmptyQueryOrdersByRecency) {
  FakeCommandBarEnvironment env;
  env.tabs = {Tab(1, "Old", "https://a.example/", 10),
              Tab(2, "Newest", "https://b.example/", 30),
              Tab(3, "Middle", "https://c.example/", 20)};
  EXPECT_EQ(TabIds(Provide(env, "")), (std::vector<int32_t>{2, 3, 1}));
}

TEST(LocalTabProviderTest, MatchesTitleThenUrlCaseInsensitively) {
  FakeCommandBarEnvironment env;
  env.tabs = {Tab(1, "Mail", "https://mail.example/inbox", 30),
              Tab(2, "Inbox zero", "https://zero.example/", 10),
              Tab(3, "Reading list", "https://example.org/inbox", 20),
              Tab(4, "Calendar", "https://cal.example/", 40)};
  // Title prefix first, then title contains, then URL-only; no match dropped.
  EXPECT_EQ(TabIds(Provide(env, "INBOX")), (std::vector<int32_t>{2, 1, 3}));
}

TEST(LocalTabProviderTest, EveryTermMustMatch) {
  FakeCommandBarEnvironment env;
  env.tabs = {Tab(1, "Project plan", "https://docs.example/plan", 10),
              Tab(2, "Project board", "https://board.example/", 20)};
  EXPECT_EQ(TabIds(Provide(env, "project plan")), (std::vector<int32_t>{1}));
  EXPECT_TRUE(Provide(env, "project nothing").empty());
}

TEST(LocalTabProviderTest, UntitledTabIsIdentifiedByUrl) {
  FakeCommandBarEnvironment env;
  env.tabs = {Tab(1, "", "https://untitled.example/", 10)};
  const std::vector<CommandBarRow> rows = Provide(env, "");
  ASSERT_EQ(rows.size(), 1u);
  EXPECT_EQ(rows[0].item.title, "https://untitled.example/");
}

TEST(LocalTabProviderTest, SnapshotSizeIsBounded) {
  FakeCommandBarEnvironment env;
  for (int i = 0; i < 150; ++i) {
    env.tabs.push_back(Tab(i + 1, "Tab", "https://t.example/", i));
  }
  const std::vector<CommandBarRow> rows = Provide(env, "");
  ASSERT_EQ(rows.size(), LocalTabProvider::kMaxRows);
  // The most recent tabs survive the cap.
  EXPECT_EQ(rows.front().tab_id, 150);
}

TEST(CommandBarQueryTest, ScoresAreOrdered) {
  const CommandBarQuery query("ab");
  EXPECT_EQ(query.Score("ABc", "x"), 0);
  EXPECT_EQ(query.Score("xabc", "x"), 1);
  EXPECT_EQ(query.Score("x", "https://AB.example"), 2);
  EXPECT_EQ(query.Score("x", "y"), std::nullopt);
  EXPECT_EQ(CommandBarQuery("  ").Score("anything", ""), 0);
}

}  // namespace cloud_chrome::command_bar
