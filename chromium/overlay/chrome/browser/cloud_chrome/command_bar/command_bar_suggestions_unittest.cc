// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/command_bar_suggestions.h"

#include <string>
#include <vector>

#include "chrome/browser/cloud_chrome/command_bar/command_bar_matching.h"
#include "chrome/browser/cloud_chrome/command_bar/fake_command_bar_environment.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::command_bar {

TEST(CommandBarSuggestionUrlTest, AllowsOnlyPlainHttpAndHttps) {
  EXPECT_TRUE(IsAllowedSuggestionUrl("http://example.com/"));
  EXPECT_TRUE(IsAllowedSuggestionUrl("https://example.com/path?q=1#frag"));
  EXPECT_TRUE(IsAllowedSuggestionUrl("HTTPS://EXAMPLE.COM/"));
  EXPECT_TRUE(IsAllowedSuggestionUrl("https://example.com:8443/"));
  EXPECT_TRUE(IsAllowedSuggestionUrl("http://127.0.0.1:3000/"));
}

TEST(CommandBarSuggestionUrlTest, RefusesEverythingElse) {
  for (const char* url : {"javascript:alert(1)",
                          "file:///etc/passwd",
                          "data:text/html,hi",
                          "view-source:https://example.com/",
                          "chrome://settings/",
                          "chrome-untrusted://terminal/",
                          "chrome-extension://abc/page.html",
                          "blob:https://example.com/uuid",
                          "filesystem:https://example.com/temporary/x",
                          "ftp://example.com/",
                          "ws://example.com/",
                          "about:blank",
                          "about:srcdoc",
                          "https://user@example.com/",
                          "https://user:pw@example.com/",
                          "https://:pw@example.com/",
                          "example.com",
                          "not a url",
                          ""}) {
    EXPECT_FALSE(IsAllowedSuggestionUrl(url)) << url;
  }
}

namespace {

class BuildSuggestionRowsTest : public testing::Test {
 protected:
  std::vector<CommandBarRow> Build(
      const std::vector<CommandBarSuggestion>& suggestions) {
    const CommandBarLeaseFacts facts = env_.GetLeaseFacts();
    const std::string space = "space-a";
    const CommandBarQuery query("x");
    const CommandBarProviderContext context{
        .environment = &env_,
        .facts = &facts,
        .current_space_id = &space,
        .scope = CommandBarScope::kCurrentSpace,
        .query = &query,
    };
    return BuildSuggestionRows(suggestions, context);
  }

  FakeCommandBarEnvironment env_;
};

TEST_F(BuildSuggestionRowsTest, UrlRowShowsTitleAndUrl) {
  const std::vector<CommandBarRow> rows = Build(
      {MakeSuggestion("https://example.com/a", "example.com/a", "A page")});
  ASSERT_EQ(rows.size(), 1u);
  EXPECT_EQ(rows[0].item.kind, CommandBarItemKind::kSuggestionUrl);
  EXPECT_EQ(rows[0].item.title, "A page");
  EXPECT_EQ(rows[0].item.subtitle, "https://example.com/a");
  EXPECT_EQ(rows[0].item.space_id, "space-a");
  EXPECT_EQ(rows[0].item.location, CommandBarLocation::kLocal);
  EXPECT_TRUE(rows[0].item.enabled);
  EXPECT_EQ(rows[0].url, "https://example.com/a");
  EXPECT_EQ(rows[0].transition, 1u);
}

TEST_F(BuildSuggestionRowsTest, UrlRowWithoutTitleFallsBackToContents) {
  const std::vector<CommandBarRow> rows =
      Build({MakeSuggestion("https://example.com/", "example.com", "")});
  ASSERT_EQ(rows.size(), 1u);
  EXPECT_EQ(rows[0].item.title, "example.com");
}

TEST_F(BuildSuggestionRowsTest, SearchRowShowsTerms) {
  const std::vector<CommandBarRow> rows = Build(
      {MakeSuggestion("https://s.example/?q=cats", "cats", "", true)});
  ASSERT_EQ(rows.size(), 1u);
  EXPECT_EQ(rows[0].item.kind, CommandBarItemKind::kSuggestionSearch);
  EXPECT_EQ(rows[0].item.title, "cats");
  EXPECT_EQ(rows[0].item.subtitle, "Search");
  EXPECT_TRUE(rows[0].item.url.empty());
  EXPECT_EQ(rows[0].url, "https://s.example/?q=cats");
}

TEST_F(BuildSuggestionRowsTest, PreservesAutocompleteOrder) {
  const std::vector<CommandBarRow> rows =
      Build({MakeSuggestion("https://b.example/", "b"),
             MakeSuggestion("https://a.example/", "a"),
             MakeSuggestion("https://c.example/", "c")});
  ASSERT_EQ(rows.size(), 3u);
  EXPECT_EQ(rows[0].item.title, "b");
  EXPECT_EQ(rows[1].item.title, "a");
  EXPECT_EQ(rows[2].item.title, "c");
}

TEST_F(BuildSuggestionRowsTest, DropsDuplicateOfAnOpenTabWithEquivalentSpelling) {
  CommandBarEnvironment::OpenTab tab;
  tab.tab_id = 7;
  tab.title = "Docs";
  tab.url = "https://docs.example/";
  env_.tabs = {tab};
  // GURL canonicalization makes these the same URL.
  EXPECT_TRUE(Build({MakeSuggestion("https://DOCS.example", "docs")}).empty());
}

TEST_F(BuildSuggestionRowsTest, DeniedPolicyRendersRowsDisabledWithTheReason) {
  env_.Pair(2);
  env_.SetLease(spaces::SpaceControlLeaseRegistry::Holder::kAgent, 2,
                TestTime(2000));
  const std::vector<CommandBarRow> rows =
      Build({MakeSuggestion("https://example.com/", "example.com")});
  ASSERT_EQ(rows.size(), 1u);
  EXPECT_FALSE(rows[0].item.enabled);
  EXPECT_EQ(rows[0].item.disabled_reason,
            CommandBarDisabledReason::kAgentOwnsSpace);
}

TEST_F(BuildSuggestionRowsTest, CapsTheNumberOfRows) {
  std::vector<CommandBarSuggestion> many;
  for (int i = 0; i < 50; ++i) {
    many.push_back(MakeSuggestion("https://s" + std::to_string(i) + ".example/",
                                  "s" + std::to_string(i)));
  }
  EXPECT_EQ(Build(many).size(), kMaxSuggestionRows);
}

TEST_F(BuildSuggestionRowsTest, NoSuggestionsNoRows) {
  EXPECT_TRUE(Build({}).empty());
}

}  // namespace

}  // namespace cloud_chrome::command_bar
