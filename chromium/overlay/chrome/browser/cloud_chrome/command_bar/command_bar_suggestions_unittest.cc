// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/command_bar_suggestions.h"

#include <string>
#include <string_view>
#include <vector>

#include "chrome/browser/cloud_chrome/command_bar/command_bar_matching.h"
#include "chrome/browser/cloud_chrome/command_bar/fake_command_bar_environment.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "url/gurl.h"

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

// chrome:// pages: only an allowlist of ordinary pages, and only through the
// separate typed-address check.
class CommandBarTypedInternalUrlTest : public testing::Test {
 protected:
  ScopedChromeUiScheme chrome_ui_scheme_;
};

TEST_F(CommandBarTypedInternalUrlTest, AllowsOrdinaryPagesOnly) {
  for (const char* url : {"chrome://settings", "chrome://settings/",
                          "chrome://settings/clearBrowserData",
                          "chrome://settings/?search=x", "chrome://history/",
                          "chrome://downloads", "chrome://bookmarks",
                          "chrome://extensions/", "chrome://version",
                          "chrome://flags/#enable-x", "chrome://about",
                          "chrome://newtab/", "CHROME://SETTINGS/",
                          "chrome://cloud-chrome-status"}) {
    EXPECT_TRUE(IsAllowedTypedInternalUrl(url)) << url;
  }
}

TEST_F(CommandBarTypedInternalUrlTest, RefusesDebugCrashAndLookAlikePages) {
  for (const char* url : {
           // Debug and crash pages, and everything that ends the process.
           "chrome://crash", "chrome://kill", "chrome://hang",
           "chrome://gpucrash", "chrome://gpuhang", "chrome://gpuclean",
           "chrome://inducebrowsercrashforrealz", "chrome://quit",
           "chrome://restart", "chrome://memory-exhaust",
           "chrome://ppapiflashcrash", "chrome://dino", "chrome://dino/?x",
           "chrome://badcastcrash", "chrome://crashdump",
           // Other internal pages that are not on the list.
           "chrome://net-internals", "chrome://inspect", "chrome://sync-internals",
           "chrome://cloud-chrome-command-bar", "chrome://cloud-chrome-remote",
           "chrome://chrome-urls", "chrome://signin-error",
           // Other schemes.
           "chrome-untrusted://settings/", "chrome-untrusted://terminal/",
           "chrome-extension://abc/page.html", "javascript:alert(1)",
           "view-source:chrome://settings/", "view-source:https://example.com/",
           "file:///etc/passwd", "data:text/html,hi", "about:blank",
           "about:settings", "http://settings/", "https://history/",
           // Look-alikes: trailing dot, other spelling, sub- and parent
           // domain, non-ASCII hosts.
           "chrome://settings./", "chrome://settings@crash/",
           "chrome://settings.evil/", "chrome://evil.settings/",
           "chrome://settingss/", "chrome://setting/", "chrome://sett%00ings/",
           "chrome://s\u0435ttings/", "chrome://\xd1\x95" "ettings/",
           "chrome://", "", "not a url"}) {
    EXPECT_FALSE(IsAllowedTypedInternalUrl(url)) << url;
  }
}

// Spellings that URL canonicalization turns into an allowlisted page (user
// info and port dropped, escapes decoded, full-width letters folded, missing
// slashes added). The destination of such a match is the clean address, but
// the person did not type that address, so none of them counts as typed.
TEST_F(CommandBarTypedInternalUrlTest, DisguisedSpellingsAreNotWhatWasTyped) {
  for (const char* typed :
       {"chrome:settings", "chrome:/settings", "chrome:///settings",
        "chrome://settings:80/", "chrome://settings:0/",
        "chrome://user@settings/", "chrome://user:pw@settings/",
        "chrome://crash@settings/", "chrome://%73ettings/",
        "chrome://settings\\@crash/", "chrome:\\\\settings",
        "chrome://\xef\xbd\x93" "ettings/", "chrome://settings./",
        "chrome://s\u0435ttings/", "chrome://\xd1\x95" "ettings/",
        "chrome://sett\tings", "about:settings",
        "chrome-untrusted://settings/", "http://settings/"}) {
    EXPECT_FALSE(IsAllowedTypedInternalDestination("chrome://settings/", typed))
        << typed;
  }
}

TEST_F(CommandBarTypedInternalUrlTest, OnlyWhatWasTypedCounts) {
  EXPECT_TRUE(IsWhatWasTyped("chrome://settings/", "chrome://settings"));
  EXPECT_TRUE(IsWhatWasTyped("chrome://settings/", "  chrome://settings/  "));
  EXPECT_TRUE(IsWhatWasTyped("chrome://settings/", "CHROME://Settings"));
  EXPECT_TRUE(IsWhatWasTyped("chrome://settings/clearBrowserData",
                             "chrome://settings/clearBrowserData"));

  // A completion, a different page, a search, a rewrite: not typed.
  EXPECT_FALSE(IsWhatWasTyped("chrome://settings/", "sett"));
  EXPECT_FALSE(IsWhatWasTyped("chrome://settings/", "chrome://sett"));
  EXPECT_FALSE(IsWhatWasTyped("chrome://settings/", "chrome://history"));
  EXPECT_FALSE(IsWhatWasTyped("chrome://settings/", "settings"));
  EXPECT_FALSE(IsWhatWasTyped("chrome://settings/", ""));
  EXPECT_FALSE(IsWhatWasTyped("", "chrome://settings"));
  EXPECT_FALSE(IsWhatWasTyped("chrome://crash/", "chrome://settings"));
  EXPECT_FALSE(IsWhatWasTyped("chrome://settings/", "about:settings"));
  EXPECT_FALSE(IsWhatWasTyped("chrome://settings/", "chrome://settings crash"));
  // Text that only canonicalizes to the destination is not literally typed.
  EXPECT_FALSE(IsWhatWasTyped("chrome://settings/", "chrome://set\ttings"));
  EXPECT_FALSE(IsWhatWasTyped("chrome://settings/", "chrome://set\nttings"));
  EXPECT_FALSE(
      IsWhatWasTyped("chrome://settings/", "chrome://\xef\xbd\x93" "ettings"));
  EXPECT_FALSE(IsWhatWasTyped("chrome://settings/", "chrome://s\xc3\x9f" "ettings"));
}

TEST_F(CommandBarTypedInternalUrlTest, BothChecksAreNeeded) {
  EXPECT_TRUE(IsAllowedTypedInternalDestination("chrome://settings/",
                                                "chrome://settings"));
  // Typed, but not on the allowlist.
  for (const char* page :
       {"chrome://crash", "chrome://kill", "chrome://hang", "chrome://gpucrash",
        "chrome://inducebrowsercrashforrealz", "chrome://quit",
        "chrome://restart", "chrome://dino"}) {
    const GURL gurl(page);
    EXPECT_FALSE(IsAllowedTypedInternalDestination(gurl.spec(), page)) << page;
  }
  // On the allowlist, but another page than the one typed.
  EXPECT_FALSE(IsAllowedTypedInternalDestination("chrome://settings/",
                                                 "chrome://history"));
  EXPECT_FALSE(IsAllowedTypedInternalDestination("chrome://settings/", ""));
}

namespace {

class BuildSuggestionRowsTest : public testing::Test {
 protected:
  ScopedChromeUiScheme chrome_ui_scheme_;

  std::vector<CommandBarRow> Build(
      const std::vector<CommandBarSuggestion>& suggestions,
      std::string_view typed_text = "x") {
    const CommandBarLeaseFacts facts = env_.GetLeaseFacts();
    const std::string space = "space-a";
    const CommandBarQuery query(typed_text);
    const CommandBarProviderContext context{
        .environment = &env_,
        .facts = &facts,
        .current_space_id = &space,
        .scope = CommandBarScope::kCurrentSpace,
        .query = &query,
        .typed_text = typed_text,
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

TEST_F(BuildSuggestionRowsTest, TypedInternalPageBecomesAFlaggedRow) {
  const std::vector<CommandBarRow> rows =
      Build({MakeSuggestion("chrome://settings/", "chrome://settings")},
            "chrome://settings");
  ASSERT_EQ(rows.size(), 1u);
  EXPECT_EQ(rows[0].item.kind, CommandBarItemKind::kSuggestionUrl);
  EXPECT_EQ(rows[0].url, "chrome://settings/");
  EXPECT_TRUE(rows[0].typed_destination);
  EXPECT_TRUE(rows[0].item.enabled);

  // An http(s) row is never flagged.
  const std::vector<CommandBarRow> web =
      Build({MakeSuggestion("https://example.com/", "example.com")});
  ASSERT_EQ(web.size(), 1u);
  EXPECT_FALSE(web[0].typed_destination);
}

TEST_F(BuildSuggestionRowsTest, InternalPageThatWasNotTypedIsDropped) {
  // A completion offered while typing, or a page the query merely mentions.
  EXPECT_TRUE(Build({MakeSuggestion("chrome://settings/", "chrome://settings")},
                    "chrome://sett")
                  .empty());
  EXPECT_TRUE(Build({MakeSuggestion("chrome://settings/", "chrome://settings")},
                    "settings")
                  .empty());
  EXPECT_TRUE(Build({MakeSuggestion("chrome://settings/", "chrome://settings")},
                    "chrome://history")
                  .empty());
  EXPECT_TRUE(Build({MakeSuggestion("chrome://settings/", "chrome://settings")},
                    "")
                  .empty());
  // A search match never carries the flag, whatever its destination says.
  EXPECT_TRUE(Build({MakeSuggestion("chrome://settings/", "chrome://settings",
                                    "", /*is_search=*/true)},
                    "chrome://settings")
                  .empty());
}

TEST_F(BuildSuggestionRowsTest, TypedDangerousPagesAreDropped) {
  for (const char* typed :
       {"chrome://crash", "chrome://kill", "chrome://hang",
        "chrome://gpucrash", "chrome://gpuhang",
        "chrome://inducebrowsercrashforrealz", "chrome://quit",
        "chrome://restart", "chrome://dino", "chrome://dino/?x",
        "chrome://settings./", "chrome://user@settings/",
        "chrome://settings:80/", "chrome-untrusted://terminal/",
        "javascript:alert(1)", "view-source:https://example.com/",
        "file:///etc/passwd", "data:text/html,hi", "about:blank"}) {
    const GURL gurl(typed);
    EXPECT_TRUE(Build({MakeSuggestion(gurl.spec(), typed)}, typed).empty())
        << typed;
  }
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

TEST_F(BuildSuggestionRowsTest, ExactAddressOffersFreshTab) {
  CommandBarEnvironment::OpenTab tab;
  tab.tab_id = 7;
  tab.url = "https://docs.example/page?q=1#notes";
  env_.tabs = {tab};
  const auto rows = Build({}, tab.url);
  ASSERT_EQ(1u, rows.size());
  EXPECT_EQ(tab.url, rows[0].url);
  EXPECT_EQ(CommandBarItemKind::kSuggestionUrl, rows[0].item.kind);
  EXPECT_TRUE(Build({}, "https://docs.example/page?q=1").empty());
  EXPECT_TRUE(Build({}, "https://docs.example/page?q=2#notes").empty());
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
