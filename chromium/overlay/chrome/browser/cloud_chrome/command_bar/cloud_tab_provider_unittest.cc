// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/cloud_tab_provider.h"

#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_cloud_tabs.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_matching.h"
#include "chrome/browser/cloud_chrome/command_bar/fake_command_bar_environment.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::command_bar {

namespace {

// The window's own product Space, as FakeCommandBarEnvironment::Pair() names
// it.
constexpr char kOwnSpace[] = "product-1";
constexpr char kOtherSpace[] = "cloud-9";

CloudTab MakeTab(std::string space_id,
                 std::string page_id,
                 uint64_t generation,
                 std::string title,
                 std::string url,
                 CloudViewerState viewer = CloudViewerState::kNone) {
  CloudTab tab;
  tab.space_id = std::move(space_id);
  tab.page_id = std::move(page_id);
  tab.runtime_generation = generation;
  tab.document_generation = 1;
  tab.title = std::move(title);
  tab.url = std::move(url);
  tab.viewer_state = viewer;
  return tab;
}

CloudSpaceListing MakeListing(std::string space_id,
                              std::string name,
                              uint64_t generation,
                              std::vector<CloudTab> tabs,
                              CloudRuntimeState runtime = CloudRuntimeState::kActive) {
  CloudSpaceListing listing;
  listing.space_id = std::move(space_id);
  listing.space_name = std::move(name);
  listing.requested_runtime_generation = generation;
  listing.runtime_state = runtime;
  listing.tabs = std::move(tabs);
  return listing;
}

CloudTabsResult Ok(std::vector<CloudSpaceListing> spaces) {
  CloudTabsResult result;
  result.status = CloudTabsStatus::kOk;
  result.spaces = std::move(spaces);
  return result;
}

CloudTabsResult Failed(CloudTabsStatus status) {
  CloudTabsResult result;
  result.status = status;
  return result;
}

std::vector<CommandBarRow> Provide(const FakeCommandBarEnvironment& env,
                                   const CloudTabsResult* result,
                                   CommandBarScope scope,
                                   std::string_view query_text = "") {
  const CommandBarQuery query(query_text);
  const CommandBarLeaseFacts facts = env.GetLeaseFacts();
  const std::string space = *env.current_space;
  return CloudTabProvider().Provide(CommandBarProviderContext{
      .environment = &env,
      .facts = &facts,
      .current_space_id = &space,
      .scope = scope,
      .query = &query,
      .cloud_tabs = result,
  });
}

std::vector<const CommandBarRow*> TabRows(
    const std::vector<CommandBarRow>& rows) {
  std::vector<const CommandBarRow*> out;
  for (const CommandBarRow& row : rows) {
    if (row.item.kind == CommandBarItemKind::kCloudTab) {
      out.push_back(&row);
    }
  }
  return out;
}

std::vector<const CommandBarRow*> StatusRows(
    const std::vector<CommandBarRow>& rows) {
  std::vector<const CommandBarRow*> out;
  for (const CommandBarRow& row : rows) {
    if (row.item.kind == CommandBarItemKind::kStatus) {
      out.push_back(&row);
    }
  }
  return out;
}

// True when `needle` appears in any text field of any row.
bool AnyRowMentions(const std::vector<CommandBarRow>& rows,
                    std::string_view needle) {
  for (const CommandBarRow& row : rows) {
    for (const std::string* field :
         {&row.item.title, &row.item.subtitle, &row.item.space_id,
          &row.item.url, &row.item.disabled_explanation, &row.url,
          &row.cloud.space_id, &row.cloud.page_id}) {
      if (field->find(needle) != std::string::npos) {
        return true;
      }
    }
  }
  return false;
}

}  // namespace

TEST(CloudTabProviderTest, NoResultProducesNothing) {
  FakeCommandBarEnvironment env;
  env.Pair(2);
  EXPECT_TRUE(Provide(env, nullptr, CommandBarScope::kCurrentSpace).empty());
  EXPECT_TRUE(Provide(env, nullptr, CommandBarScope::kAllSpaces).empty());
}

TEST(CloudTabProviderTest, OtherSpaceCloudTabsAreHiddenByDefault) {
  FakeCommandBarEnvironment env;
  env.Pair(2);
  const CloudTabsResult result = Ok({
      MakeListing(kOtherSpace, "Secret Project", 5,
                  {MakeTab(kOtherSpace, "p1", 5, "Quarterly plan",
                           "https://plan.example/q4")}),
      MakeListing(kOwnSpace, "Own", 2, {}),
  });

  const std::vector<CommandBarRow> rows =
      Provide(env, &result, CommandBarScope::kCurrentSpace);
  EXPECT_TRUE(TabRows(rows).empty());
  // Nothing about the other Space leaks through any field: not its tabs, its
  // name, its id or its URLs.
  for (std::string_view secret :
       {"Quarterly plan", "plan.example", "Secret Project", kOtherSpace}) {
    EXPECT_FALSE(AnyRowMentions(rows, secret)) << secret;
  }
  EXPECT_TRUE(StatusRows(rows).empty());

  // Only the explicit All Spaces scope produces them.
  const std::vector<CommandBarRow> all =
      Provide(env, &result, CommandBarScope::kAllSpaces);
  ASSERT_EQ(TabRows(all).size(), 1u);
  EXPECT_EQ(TabRows(all)[0]->item.title, "Quarterly plan");
}

TEST(CloudTabProviderTest, OtherSpaceStoppedStateIsAlsoHiddenByDefault) {
  FakeCommandBarEnvironment env;
  env.Pair(2);
  const CloudTabsResult result = Ok({MakeListing(
      kOtherSpace, "Secret Project", 5, {}, CloudRuntimeState::kStopped)});
  const std::vector<CommandBarRow> rows =
      Provide(env, &result, CommandBarScope::kCurrentSpace);
  EXPECT_TRUE(rows.empty());
  EXPECT_FALSE(AnyRowMentions(rows, "Secret Project"));
}

TEST(CloudTabProviderTest, UnpairedSpaceShowsNothingInDefaultScope) {
  FakeCommandBarEnvironment env;  // Never paired: no binding.
  for (const CloudTabsResult& result :
       {Failed(CloudTabsStatus::kProviderDisabled),
        Failed(CloudTabsStatus::kNotSignedIn),
        Ok({MakeListing(kOtherSpace, "Cloud", 5,
                        {MakeTab(kOtherSpace, "p1", 5, "T", "https://t/")})})}) {
    EXPECT_TRUE(Provide(env, &result, CommandBarScope::kCurrentSpace).empty());
  }
}

TEST(CloudTabProviderTest, OwnSpaceNeverYieldsTabRowsInAnyScope) {
  FakeCommandBarEnvironment env;
  env.Pair(2);
  const CloudTabsResult result = Ok({MakeListing(
      kOwnSpace, "Own", 2,
      {MakeTab(kOwnSpace, "p1", 2, "Duplicate of an open tab",
               "https://dup.example/")})});
  EXPECT_TRUE(TabRows(Provide(env, &result, CommandBarScope::kCurrentSpace))
                  .empty());
  EXPECT_TRUE(
      TabRows(Provide(env, &result, CommandBarScope::kAllSpaces)).empty());
}

TEST(CloudTabProviderTest, RowsCarryCloudBadgeAndNoFaviconUrl) {
  FakeCommandBarEnvironment env;
  env.Pair(2);
  const CloudTabsResult result = Ok({MakeListing(
      kOtherSpace, "Research", 5,
      {MakeTab(kOtherSpace, "page-7", 5, "Paper", "https://paper.example/x",
               CloudViewerState::kStreaming)})});
  const std::vector<CommandBarRow> rows =
      Provide(env, &result, CommandBarScope::kAllSpaces);
  ASSERT_EQ(TabRows(rows).size(), 1u);
  const CommandBarRow& row = *TabRows(rows)[0];
  EXPECT_EQ(row.item.location, CommandBarLocation::kCloud);
  EXPECT_TRUE(row.item.enabled);
  EXPECT_EQ(row.item.disabled_reason, CommandBarDisabledReason::kNone);
  EXPECT_EQ(row.item.space_id, kOtherSpace);
  // Name and URL are shown as text; the URL is never handed to the favicon
  // lookup (item.url), which would send it to a favicon service.
  EXPECT_EQ(row.item.subtitle, "Research · https://paper.example/x");
  EXPECT_TRUE(row.item.url.empty());
  EXPECT_EQ(row.cloud.space_id, kOtherSpace);
  EXPECT_EQ(row.cloud.page_id, "page-7");
  EXPECT_EQ(row.cloud.runtime_generation, 5u);
}

TEST(CloudTabProviderTest, UntitledTabIsIdentifiedByUrl) {
  FakeCommandBarEnvironment env;
  env.Pair(2);
  const CloudTabsResult result = Ok({MakeListing(
      kOtherSpace, "", 5, {MakeTab(kOtherSpace, "p", 5, "", "https://u.example/")})});
  const std::vector<CommandBarRow> rows =
      Provide(env, &result, CommandBarScope::kAllSpaces);
  ASSERT_EQ(TabRows(rows).size(), 1u);
  EXPECT_EQ(TabRows(rows)[0]->item.title, "https://u.example/");
  EXPECT_EQ(TabRows(rows)[0]->item.subtitle,
            "Cloud Space · https://u.example/");
}

TEST(CloudTabProviderTest, QueryFiltersByTitleUrlAndSpaceName) {
  FakeCommandBarEnvironment env;
  env.Pair(2);
  const CloudTabsResult result = Ok({MakeListing(
      kOtherSpace, "Research", 5,
      {MakeTab(kOtherSpace, "a", 5, "Paper", "https://paper.example/"),
       MakeTab(kOtherSpace, "b", 5, "Notes", "https://notes.example/")})});
  EXPECT_EQ(TabRows(Provide(env, &result, CommandBarScope::kAllSpaces, "")).size(),
            2u);
  EXPECT_EQ(
      TabRows(Provide(env, &result, CommandBarScope::kAllSpaces, "pap")).size(),
      1u);
  EXPECT_EQ(TabRows(Provide(env, &result, CommandBarScope::kAllSpaces,
                            "research"))
                .size(),
            2u);
  EXPECT_TRUE(
      TabRows(Provide(env, &result, CommandBarScope::kAllSpaces, "zzz"))
          .empty());
}

TEST(CloudTabProviderTest, StaleRuntimeGenerationListingForOwnSpaceIsRejected) {
  FakeCommandBarEnvironment env;
  env.Pair(2);  // The binding is at generation 2.
  // A listing requested for generation 1, before the re-bind, with titles that
  // must never be shown.
  const CloudTabsResult result = Ok({MakeListing(
      kOwnSpace, "Own", 1,
      {MakeTab(kOwnSpace, "p1", 1, "Previous generation title",
               "https://old.example/")})});
  const std::vector<CommandBarRow> rows =
      Provide(env, &result, CommandBarScope::kCurrentSpace);
  ASSERT_EQ(rows.size(), 1u);
  EXPECT_EQ(rows[0].item.kind, CommandBarItemKind::kStatus);
  EXPECT_FALSE(rows[0].item.enabled);
  EXPECT_EQ(rows[0].item.disabled_reason,
            CommandBarDisabledReason::kRuntimeReplaced);
  EXPECT_FALSE(AnyRowMentions(rows, "Previous generation title"));
  EXPECT_FALSE(AnyRowMentions(rows, "old.example"));

  // A newer binding is rejected the same way (the listing is the stale side).
  FakeCommandBarEnvironment newer;
  newer.Pair(3);
  EXPECT_EQ(Provide(newer, &result, CommandBarScope::kCurrentSpace)[0]
                .item.disabled_reason,
            CommandBarDisabledReason::kRuntimeReplaced);
}

TEST(CloudTabProviderTest, StaleRuntimeGenerationReportedOnceAndNotForMatch) {
  FakeCommandBarEnvironment env;
  env.Pair(2);
  const CloudTabsResult stale = Ok({
      MakeListing(kOwnSpace, "Own", 1, {}),
      MakeListing(kOwnSpace, "Own", 1, {}),
  });
  EXPECT_EQ(StatusRows(Provide(env, &stale, CommandBarScope::kCurrentSpace))
                .size(),
            1u);
  const CloudTabsResult matching = Ok({MakeListing(kOwnSpace, "Own", 2, {})});
  EXPECT_TRUE(
      Provide(env, &matching, CommandBarScope::kCurrentSpace).empty());
}

TEST(CloudTabProviderTest, TabsWithStaleGenerationWrongSpaceOrClosedAreDropped) {
  FakeCommandBarEnvironment env;
  env.Pair(2);
  CloudTab closed = MakeTab(kOtherSpace, "closed", 5, "Closed", "https://c/");
  closed.open = false;
  const CloudTabsResult result = Ok({MakeListing(
      kOtherSpace, "Cloud", 5,
      {MakeTab(kOtherSpace, "good", 5, "Good", "https://good/"),
       // Generation behind the requested one.
       MakeTab(kOtherSpace, "old", 4, "Old generation", "https://old/"),
       // Generation ahead of the requested one.
       MakeTab(kOtherSpace, "new", 6, "Future generation", "https://new/"),
       // A page of another Space smuggled into this Space's listing.
       MakeTab("cloud-other", "alien", 5, "Alien", "https://alien/"),
       closed})});
  const std::vector<CommandBarRow> rows =
      Provide(env, &result, CommandBarScope::kAllSpaces);
  ASSERT_EQ(TabRows(rows).size(), 1u);
  EXPECT_EQ(TabRows(rows)[0]->cloud.page_id, "good");
  for (std::string_view hidden :
       {"Old generation", "Future generation", "Alien", "Closed"}) {
    EXPECT_FALSE(AnyRowMentions(rows, hidden)) << hidden;
  }
}

TEST(CloudTabProviderTest, StoppedRuntimeIsAStatusRowNotATabRow) {
  FakeCommandBarEnvironment env;
  env.Pair(2);
  // Even a source that (wrongly) lists tabs for a stopped runtime shows none.
  const CloudTabsResult result = Ok({MakeListing(
      kOtherSpace, "Research", 5,
      {MakeTab(kOtherSpace, "p", 5, "Ghost tab", "https://ghost/")},
      CloudRuntimeState::kStopped)});
  const std::vector<CommandBarRow> rows =
      Provide(env, &result, CommandBarScope::kAllSpaces);
  EXPECT_TRUE(TabRows(rows).empty());
  ASSERT_EQ(StatusRows(rows).size(), 1u);
  EXPECT_EQ(StatusRows(rows)[0]->item.disabled_reason,
            CommandBarDisabledReason::kCloudRuntimeStopped);
  EXPECT_EQ(StatusRows(rows)[0]->item.title, "Research: runtime stopped");
  EXPECT_FALSE(AnyRowMentions(rows, "Ghost tab"));
}

TEST(CloudTabProviderTest, OwnSpaceStoppedAndFailedRuntimeStatusRows) {
  FakeCommandBarEnvironment env;
  env.Pair(2);
  const CloudTabsResult stopped = Ok({MakeListing(
      kOwnSpace, "Own", 2, {}, CloudRuntimeState::kStopped)});
  const CloudTabsResult failed = Ok({MakeListing(
      kOwnSpace, "Own", 2, {}, CloudRuntimeState::kFailed)});
  const auto stopped_rows =
      Provide(env, &stopped, CommandBarScope::kCurrentSpace);
  const auto failed_rows =
      Provide(env, &failed, CommandBarScope::kCurrentSpace);
  ASSERT_EQ(stopped_rows.size(), 1u);
  ASSERT_EQ(failed_rows.size(), 1u);
  EXPECT_EQ(stopped_rows[0].item.disabled_reason,
            CommandBarDisabledReason::kCloudRuntimeStopped);
  EXPECT_EQ(failed_rows[0].item.disabled_reason,
            CommandBarDisabledReason::kCloudRuntimeFailed);
  EXPECT_NE(stopped_rows[0].item.title, failed_rows[0].item.title);
}

TEST(CloudTabProviderTest,
     ViewerReconnectingAndExpiredAreDistinctFromRuntimeStopped) {
  FakeCommandBarEnvironment env;
  env.Pair(2);
  const CloudTabsResult up = Ok({MakeListing(
      kOtherSpace, "Research", 5,
      {MakeTab(kOtherSpace, "stream", 5, "Streaming", "https://s/",
               CloudViewerState::kStreaming),
       MakeTab(kOtherSpace, "reconn", 5, "Reconnecting", "https://r/",
               CloudViewerState::kReconnecting),
       MakeTab(kOtherSpace, "expired", 5, "Expired", "https://e/",
               CloudViewerState::kExpired)})});
  const std::vector<CommandBarRow> rows =
      Provide(env, &up, CommandBarScope::kAllSpaces);
  const std::vector<const CommandBarRow*> tabs = TabRows(rows);
  ASSERT_EQ(tabs.size(), 3u);
  EXPECT_TRUE(StatusRows(rows).empty());

  const CommandBarRow* streaming = nullptr;
  const CommandBarRow* reconnecting = nullptr;
  const CommandBarRow* expired = nullptr;
  for (const CommandBarRow* row : tabs) {
    if (row->cloud.page_id == "stream") streaming = row;
    if (row->cloud.page_id == "reconn") reconnecting = row;
    if (row->cloud.page_id == "expired") expired = row;
  }
  ASSERT_TRUE(streaming && reconnecting && expired);

  EXPECT_TRUE(streaming->item.enabled);
  // The tab exists and its runtime is up; only the viewing session is not
  // usable. These stay tab rows with their own stable codes.
  EXPECT_FALSE(reconnecting->item.enabled);
  EXPECT_EQ(reconnecting->item.disabled_reason,
            CommandBarDisabledReason::kCloudViewerReconnecting);
  EXPECT_FALSE(expired->item.enabled);
  EXPECT_EQ(expired->item.disabled_reason,
            CommandBarDisabledReason::kCloudViewerExpired);

  // The same Space with a stopped runtime is a different state with a
  // different code, a different kind of row and different text.
  const CloudTabsResult stopped = Ok({MakeListing(
      kOtherSpace, "Research", 5, {}, CloudRuntimeState::kStopped)});
  const std::vector<CommandBarRow> stopped_rows =
      Provide(env, &stopped, CommandBarScope::kAllSpaces);
  ASSERT_EQ(stopped_rows.size(), 1u);
  const CommandBarRow& stopped_row = stopped_rows[0];
  EXPECT_EQ(stopped_row.item.kind, CommandBarItemKind::kStatus);
  EXPECT_EQ(stopped_row.item.disabled_reason,
            CommandBarDisabledReason::kCloudRuntimeStopped);

  const std::set<std::string_view> codes = {
      DisabledReasonCode(reconnecting->item.disabled_reason),
      DisabledReasonCode(expired->item.disabled_reason),
      DisabledReasonCode(stopped_row.item.disabled_reason)};
  EXPECT_EQ(codes.size(), 3u);
  EXPECT_EQ(DisabledReasonCode(reconnecting->item.disabled_reason),
            "CLOUD_VIEWER_RECONNECTING");
  EXPECT_EQ(DisabledReasonCode(expired->item.disabled_reason),
            "CLOUD_VIEWER_EXPIRED");
  EXPECT_EQ(DisabledReasonCode(stopped_row.item.disabled_reason),
            "CLOUD_RUNTIME_STOPPED");

  const std::set<std::string> subtitles = {
      reconnecting->item.subtitle, expired->item.subtitle,
      stopped_row.item.subtitle};
  EXPECT_EQ(subtitles.size(), 3u);
  const std::set<std::string> explanations = {
      reconnecting->item.disabled_explanation,
      expired->item.disabled_explanation,
      stopped_row.item.disabled_explanation};
  EXPECT_EQ(explanations.size(), 3u);
}

TEST(CloudTabProviderTest, ViewerStateOnAStoppedRuntimeDoesNotShowTabs) {
  FakeCommandBarEnvironment env;
  env.Pair(2);
  // The runtime state wins: a reconnecting viewer on a stopped runtime is a
  // stopped runtime, not a reconnecting tab.
  const CloudTabsResult result = Ok({MakeListing(
      kOtherSpace, "Research", 5,
      {MakeTab(kOtherSpace, "p", 5, "T", "https://t/",
               CloudViewerState::kReconnecting)},
      CloudRuntimeState::kStopped)});
  const std::vector<CommandBarRow> rows =
      Provide(env, &result, CommandBarScope::kAllSpaces);
  EXPECT_TRUE(TabRows(rows).empty());
  ASSERT_EQ(StatusRows(rows).size(), 1u);
  EXPECT_EQ(StatusRows(rows)[0]->item.disabled_reason,
            CommandBarDisabledReason::kCloudRuntimeStopped);
}

TEST(CloudTabProviderTest, RowsAreDisabledWhenNoActivationPathExists) {
  FakeCommandBarEnvironment env;
  env.Pair(2);
  env.can_open_cloud_viewer = false;
  const CloudTabsResult result = Ok({MakeListing(
      kOtherSpace, "Research", 5,
      {MakeTab(kOtherSpace, "p", 5, "Plain", "https://p/"),
       MakeTab(kOtherSpace, "e", 5, "Expired", "https://e/",
               CloudViewerState::kExpired)})});
  const std::vector<CommandBarRow> rows =
      Provide(env, &result, CommandBarScope::kAllSpaces);
  ASSERT_EQ(TabRows(rows).size(), 2u);
  for (const CommandBarRow* row : TabRows(rows)) {
    EXPECT_FALSE(row->item.enabled);
    // Precedence: the tab's own viewer state is more specific than the
    // build-wide "no activation path".
    EXPECT_EQ(row->item.disabled_reason,
              row->cloud.page_id == "e"
                  ? CommandBarDisabledReason::kCloudViewerExpired
                  : CommandBarDisabledReason::kCloudViewerUnavailable)
        << row->cloud.page_id;
  }
}

TEST(CloudTabProviderTest, NonOkStatusesBecomeOneStableStatusRow) {
  struct Case {
    CloudTabsStatus status;
    CommandBarDisabledReason reason;
    const char* code;
  };
  const Case cases[] = {
      {CloudTabsStatus::kProviderDisabled,
       CommandBarDisabledReason::kCloudTabsUnavailable,
       "CLOUD_TABS_UNAVAILABLE"},
      {CloudTabsStatus::kUnavailable,
       CommandBarDisabledReason::kCloudTabsUnavailable,
       "CLOUD_TABS_UNAVAILABLE"},
      {CloudTabsStatus::kNotSignedIn, CommandBarDisabledReason::kNotSignedIn,
       "NOT_SIGNED_IN"},
      {CloudTabsStatus::kSessionExpired,
       CommandBarDisabledReason::kSessionExpired, "SESSION_EXPIRED"},
      {CloudTabsStatus::kAgentHoldsLease,
       CommandBarDisabledReason::kPagesUnavailableAgentControl,
       "PAGES_UNAVAILABLE_AGENT_CONTROL"},
      {CloudTabsStatus::kRuntimeReplaced,
       CommandBarDisabledReason::kRuntimeReplaced, "RUNTIME_REPLACED"},
  };
  FakeCommandBarEnvironment env;
  env.Pair(2);
  for (const Case& test_case : cases) {
    SCOPED_TRACE(test_case.code);
    // Even if a failing source also carried listings, none are shown.
    CloudTabsResult result = Failed(test_case.status);
    result.spaces = {MakeListing(
        kOtherSpace, "Research", 5,
        {MakeTab(kOtherSpace, "p", 5, "Leaked", "https://leak/")})};
    const std::vector<CommandBarRow> rows =
        Provide(env, &result, CommandBarScope::kAllSpaces);
    ASSERT_EQ(rows.size(), 1u);
    EXPECT_EQ(rows[0].item.kind, CommandBarItemKind::kStatus);
    EXPECT_FALSE(rows[0].item.enabled);
    EXPECT_EQ(rows[0].item.location, CommandBarLocation::kCloud);
    EXPECT_EQ(rows[0].item.disabled_reason, test_case.reason);
    EXPECT_EQ(DisabledReasonCode(rows[0].item.disabled_reason),
              test_case.code);
    EXPECT_FALSE(AnyRowMentions(rows, "Leaked"));
  }
}

TEST(CloudTabProviderTest, TabRowsAreCappedAndStatusRowsFollowThem) {
  FakeCommandBarEnvironment env;
  env.Pair(2);
  std::vector<CloudTab> tabs;
  for (size_t i = 0; i < CloudTabProvider::kMaxRows + 10; ++i) {
    tabs.push_back(MakeTab(kOtherSpace, "p" + std::to_string(i), 5, "T",
                           "https://t/" + std::to_string(i)));
  }
  const CloudTabsResult result = Ok({
      MakeListing(kOtherSpace, "Research", 5, std::move(tabs)),
      MakeListing("cloud-stopped", "Idle", 3, {}, CloudRuntimeState::kStopped),
  });
  const std::vector<CommandBarRow> rows =
      Provide(env, &result, CommandBarScope::kAllSpaces);
  ASSERT_EQ(rows.size(), CloudTabProvider::kMaxRows + 1);
  EXPECT_EQ(rows.back().item.kind, CommandBarItemKind::kStatus);
}

TEST(DisabledCloudTabSourceTest, ReportsDisabledAndReadsNothing) {
  DisabledCloudTabSource source;
  int calls = 0;
  CloudTabsResult received;
  source.Start(CloudTabsRequest{.current_product_space_id = kOwnSpace,
                                .current_runtime_generation = 2},
               base::BindRepeating(
                   [](int* calls, CloudTabsResult* out, CloudTabsResult r) {
                     ++*calls;
                     *out = std::move(r);
                   },
                   &calls, &received));
  EXPECT_EQ(calls, 1);
  EXPECT_EQ(received.status, CloudTabsStatus::kProviderDisabled);
  EXPECT_TRUE(received.spaces.empty());
  source.Stop();
}

}  // namespace cloud_chrome::command_bar
