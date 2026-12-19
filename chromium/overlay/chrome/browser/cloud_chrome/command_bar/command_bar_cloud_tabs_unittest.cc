// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Service-level tests for the read-only cloud tab rows: scope, fencing,
// distinct viewer/runtime states, activation, and the lifetime of the source
// and its results. All cloud data here comes from FakeCloudTabSource, which is
// test data only; no production code path builds fake cloud tabs.

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_cloud_tabs.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_item.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_service.h"
#include "chrome/browser/cloud_chrome/command_bar/fake_command_bar_environment.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::command_bar {

namespace {

constexpr char kOtherSpace[] = "cloud-9";

CloudTab MakeTab(std::string page_id,
                 uint64_t generation,
                 std::string title,
                 std::string url,
                 CloudViewerState viewer = CloudViewerState::kStreaming,
                 std::string space_id = kOtherSpace) {
  CloudTab tab;
  tab.space_id = std::move(space_id);
  tab.page_id = std::move(page_id);
  tab.runtime_generation = generation;
  tab.document_generation = 4;
  tab.title = std::move(title);
  tab.url = std::move(url);
  tab.viewer_state = viewer;
  return tab;
}

CloudTabsResult OtherSpaceResult(
    uint64_t generation,
    std::vector<CloudTab> tabs,
    CloudRuntimeState runtime = CloudRuntimeState::kActive) {
  CloudSpaceListing listing;
  listing.space_id = kOtherSpace;
  listing.space_name = "Research";
  listing.requested_runtime_generation = generation;
  listing.runtime_state = runtime;
  listing.tabs = std::move(tabs);
  CloudTabsResult result;
  result.status = CloudTabsStatus::kOk;
  result.spaces.push_back(std::move(listing));
  return result;
}

const CommandBarItem* FindByTitle(const CommandBarSnapshot& snapshot,
                                  std::string_view title) {
  for (const CommandBarItem& item : snapshot.items) {
    if (item.title == title) {
      return &item;
    }
  }
  return nullptr;
}

std::vector<const CommandBarItem*> OfKind(const CommandBarSnapshot& snapshot,
                                          CommandBarItemKind kind) {
  std::vector<const CommandBarItem*> out;
  for (const CommandBarItem& item : snapshot.items) {
    if (item.kind == kind) {
      out.push_back(&item);
    }
  }
  return out;
}

bool SnapshotMentions(const CommandBarSnapshot& snapshot,
                      std::string_view needle) {
  for (const CommandBarItem& item : snapshot.items) {
    for (const std::string* field :
         {&item.title, &item.subtitle, &item.space_id, &item.url,
          &item.disabled_explanation}) {
      if (field->find(needle) != std::string::npos) {
        return true;
      }
    }
  }
  return false;
}

class CommandBarCloudTabsTest : public testing::Test {
 protected:
  CommandBarCloudTabsTest() {
    auto environment = std::make_unique<FakeCommandBarEnvironment>(&host_);
    env_ = environment.get();
    env_->tabs = {CommandBarEnvironment::OpenTab{
        .tab_id = 1,
        .title = "Docs",
        .url = "https://docs.example/",
        .last_active = TestTime(10)}};
    env_->spaces = {{"space-a", "Work"}, {"space-b", "Personal"}};
    env_->cloud_rows_enabled = true;
    env_->Pair(2);
    service_ = std::make_unique<CommandBarService>(std::move(environment));
    service_->SetHost(&host_);
    service_->AddObserver(&observer_);
  }

  ~CommandBarCloudTabsTest() override { service_->RemoveObserver(&observer_); }

  void Show() { ASSERT_TRUE(service_->Show()); }

  const CommandBarSnapshot& Query(std::string_view text = "") {
    EXPECT_TRUE(service_->Query(service_->show_id(), ++query_id_, text));
    EXPECT_FALSE(observer_.snapshots.empty());
    return observer_.snapshots.back();
  }

  // Shows the bar in the All Spaces scope (test-only override) with `result`
  // delivered, and returns the snapshot of an empty query.
  const CommandBarSnapshot& ShowAllSpaces(CloudTabsResult result) {
    Show();
    service_->SetScopeForTesting(CommandBarScope::kAllSpaces);
    env_->cloud_source->Deliver(std::move(result));
    return Query();
  }

  FakeCommandBarHost host_;
  RecordingObserver observer_;
  std::unique_ptr<CommandBarService> service_;
  raw_ptr<FakeCommandBarEnvironment> env_ = nullptr;
  uint64_t query_id_ = 0;
};

}  // namespace

TEST_F(CommandBarCloudTabsTest, FlagOffCreatesNoSourceAndNoCloudRows) {
  env_->cloud_rows_enabled = false;
  Show();
  EXPECT_EQ(env_->cloud_sources_created, 0);
  const CommandBarSnapshot& snapshot = Query();
  EXPECT_TRUE(OfKind(snapshot, CommandBarItemKind::kCloudTab).empty());
  for (const CommandBarItem& item : snapshot.items) {
    EXPECT_FALSE(item.location == CommandBarLocation::kCloud &&
                 item.kind == CommandBarItemKind::kStatus);
  }
}

TEST_F(CommandBarCloudTabsTest, SourceRequestNamesOnlyTheWindowsOwnSpace) {
  Show();
  ASSERT_TRUE(env_->cloud_source);
  ASSERT_EQ(env_->cloud_source->requests.size(), 1u);
  const CloudTabsRequest& request = env_->cloud_source->requests[0];
  EXPECT_EQ(request.current_product_space_id, "product-1");
  EXPECT_EQ(request.current_runtime_generation, 2u);
  EXPECT_EQ(request.scope, CommandBarScope::kCurrentSpace);
}

TEST_F(CommandBarCloudTabsTest, UnpairedSpaceSendsAnEmptyRequest) {
  env_->facts.binding.reset();
  Show();
  ASSERT_TRUE(env_->cloud_source);
  EXPECT_TRUE(env_->cloud_source->requests[0].current_product_space_id.empty());
  EXPECT_EQ(env_->cloud_source->requests[0].current_runtime_generation, 0u);
}

TEST_F(CommandBarCloudTabsTest, OtherSpaceCloudTabsAreHiddenByDefault) {
  Show();
  env_->cloud_source->Deliver(OtherSpaceResult(
      5, {MakeTab("p1", 5, "Quarterly plan", "https://plan.example/")}));
  const CommandBarSnapshot& snapshot = Query();
  EXPECT_EQ(snapshot.scope, CommandBarScope::kCurrentSpace);
  EXPECT_TRUE(OfKind(snapshot, CommandBarItemKind::kCloudTab).empty());
  for (std::string_view secret :
       {"Quarterly plan", "plan.example", "Research", "cloud-9"}) {
    EXPECT_FALSE(SnapshotMentions(snapshot, secret)) << secret;
  }

  // Only the explicit toggle raises the scope, so a late result cannot change
  // it either.
  env_->cloud_source->Deliver(OtherSpaceResult(
      5, {MakeTab("p1", 5, "Quarterly plan", "https://plan.example/")}));
  EXPECT_FALSE(SnapshotMentions(observer_.snapshots.back(), "Quarterly plan"));
  EXPECT_EQ(service_->scope(), CommandBarScope::kCurrentSpace);
}

TEST_F(CommandBarCloudTabsTest, OtherSpaceCloudTabsAppearOnlyInAllSpacesScope) {
  const CommandBarSnapshot& snapshot = ShowAllSpaces(OtherSpaceResult(
      5, {MakeTab("p1", 5, "Quarterly plan", "https://plan.example/")}));
  const auto cloud_rows = OfKind(snapshot, CommandBarItemKind::kCloudTab);
  ASSERT_EQ(cloud_rows.size(), 1u);
  EXPECT_EQ(cloud_rows[0]->title, "Quarterly plan");
  EXPECT_EQ(cloud_rows[0]->location, CommandBarLocation::kCloud);

  // A second show starts back at the current Space with nothing remembered.
  service_->Hide();
  Show();
  const CommandBarSnapshot& reopened = Query();
  EXPECT_EQ(reopened.scope, CommandBarScope::kCurrentSpace);
  EXPECT_FALSE(SnapshotMentions(reopened, "Quarterly plan"));
}

TEST_F(CommandBarCloudTabsTest, RowOrderTabsThenCloudTabsThenActionsThenStatus) {
  CloudTabsResult result = OtherSpaceResult(
      5, {MakeTab("p1", 5, "Quarterly plan", "https://plan.example/")});
  CloudSpaceListing stopped;
  stopped.space_id = "cloud-idle";
  stopped.space_name = "Idle";
  stopped.requested_runtime_generation = 1;
  stopped.runtime_state = CloudRuntimeState::kStopped;
  result.spaces.push_back(stopped);
  const CommandBarSnapshot& snapshot = ShowAllSpaces(std::move(result));

  ASSERT_GE(snapshot.items.size(), 4u);
  EXPECT_EQ(snapshot.items.front().kind, CommandBarItemKind::kOpenTab);
  EXPECT_EQ(snapshot.items[1].kind, CommandBarItemKind::kCloudTab);
  // The cloud status row never steals the first rows.
  EXPECT_EQ(snapshot.items.back().kind, CommandBarItemKind::kStatus);
  EXPECT_EQ(snapshot.items.back().disabled_reason,
            CommandBarDisabledReason::kCloudRuntimeStopped);
}

TEST_F(CommandBarCloudTabsTest,
       ViewerReconnectingAndExpiredAreDistinctFromRuntimeStopped) {
  CloudTabsResult result = OtherSpaceResult(
      5, {MakeTab("r", 5, "Reconnecting tab", "https://r/",
                  CloudViewerState::kReconnecting),
          MakeTab("e", 5, "Expired tab", "https://e/",
                  CloudViewerState::kExpired)});
  CloudSpaceListing stopped;
  stopped.space_id = "cloud-idle";
  stopped.space_name = "Idle";
  stopped.requested_runtime_generation = 1;
  stopped.runtime_state = CloudRuntimeState::kStopped;
  result.spaces.push_back(stopped);
  const CommandBarSnapshot& snapshot = ShowAllSpaces(std::move(result));

  const CommandBarItem* reconnecting = FindByTitle(snapshot, "Reconnecting tab");
  const CommandBarItem* expired = FindByTitle(snapshot, "Expired tab");
  const CommandBarItem* runtime = FindByTitle(snapshot, "Idle: runtime stopped");
  ASSERT_TRUE(reconnecting && expired && runtime);
  EXPECT_EQ(DisabledReasonCode(reconnecting->disabled_reason),
            "CLOUD_VIEWER_RECONNECTING");
  EXPECT_EQ(DisabledReasonCode(expired->disabled_reason),
            "CLOUD_VIEWER_EXPIRED");
  EXPECT_EQ(DisabledReasonCode(runtime->disabled_reason),
            "CLOUD_RUNTIME_STOPPED");
  EXPECT_EQ(reconnecting->kind, CommandBarItemKind::kCloudTab);
  EXPECT_EQ(expired->kind, CommandBarItemKind::kCloudTab);
  EXPECT_EQ(runtime->kind, CommandBarItemKind::kStatus);
  EXPECT_FALSE(reconnecting->enabled);
  EXPECT_FALSE(expired->enabled);
  EXPECT_FALSE(runtime->enabled);

  // Activating any of them is refused with its own reason and opens nothing.
  for (const CommandBarItem* item : {reconnecting, expired, runtime}) {
    const CommandBarService::ExecuteResult result_for_row =
        service_->Execute(service_->show_id(), item->id);
    EXPECT_EQ(result_for_row.error, CommandBarErrorCode::kRowDisabled);
    EXPECT_EQ(result_for_row.disabled_reason, item->disabled_reason);
  }
  EXPECT_TRUE(env_->opened_viewers.empty());
  EXPECT_TRUE(service_->IsShowing());
}

TEST_F(CommandBarCloudTabsTest, StaleRuntimeGenerationNeverShowsOrOpens) {
  // The window's own Space: a listing requested for generation 1 while the
  // binding is at 2 is the stale side.
  Show();
  CloudSpaceListing own;
  own.space_id = "product-1";
  own.space_name = "Own";
  own.requested_runtime_generation = 1;
  own.tabs = {MakeTab("p", 1, "Previous generation title", "https://old/",
                      CloudViewerState::kStreaming, "product-1")};
  CloudTabsResult stale;
  stale.status = CloudTabsStatus::kOk;
  stale.spaces.push_back(own);
  env_->cloud_source->Deliver(std::move(stale));
  const CommandBarSnapshot& snapshot = Query();
  EXPECT_FALSE(SnapshotMentions(snapshot, "Previous generation title"));
  const CommandBarItem* status = nullptr;
  for (const CommandBarItem& item : snapshot.items) {
    if (item.disabled_reason == CommandBarDisabledReason::kRuntimeReplaced) {
      status = &item;
    }
  }
  ASSERT_TRUE(status);
  EXPECT_EQ(status->kind, CommandBarItemKind::kStatus);
  EXPECT_EQ(service_->Execute(service_->show_id(), status->id).error,
            CommandBarErrorCode::kRowDisabled);
  EXPECT_TRUE(env_->opened_viewers.empty());
}

TEST_F(CommandBarCloudTabsTest, ListingReplacedByANewGenerationSupersedesTheRow) {
  const CommandBarSnapshot& first = ShowAllSpaces(OtherSpaceResult(
      5, {MakeTab("p1", 5, "Quarterly plan", "https://plan.example/")}));
  const CommandBarItem* row = FindByTitle(first, "Quarterly plan");
  ASSERT_TRUE(row);
  const std::string old_token = row->id;

  // The runtime was replaced: the same page id now lists at generation 6.
  env_->cloud_source->Deliver(OtherSpaceResult(
      6, {MakeTab("p1", 6, "Quarterly plan", "https://plan.example/")}));
  EXPECT_EQ(service_->Execute(service_->show_id(), old_token).error,
            CommandBarErrorCode::kInvalidItem);
  EXPECT_TRUE(env_->opened_viewers.empty());

  // The fresh row targets the new generation only.
  const CommandBarItem* fresh =
      FindByTitle(observer_.snapshots.back(), "Quarterly plan");
  ASSERT_TRUE(fresh);
  EXPECT_NE(fresh->id, old_token);
  EXPECT_EQ(service_->Execute(service_->show_id(), fresh->id).error,
            CommandBarErrorCode::kOk);
  ASSERT_EQ(env_->opened_viewers.size(), 1u);
  EXPECT_EQ(env_->opened_viewers[0].runtime_generation, 6u);
}

TEST_F(CommandBarCloudTabsTest, StaleTabsInAListingAreNeverRendered) {
  const CommandBarSnapshot& snapshot = ShowAllSpaces(OtherSpaceResult(
      5, {MakeTab("good", 5, "Current", "https://current/"),
          MakeTab("old", 4, "Previous generation", "https://previous/")}));
  EXPECT_TRUE(FindByTitle(snapshot, "Current"));
  EXPECT_FALSE(SnapshotMentions(snapshot, "Previous generation"));
}

TEST_F(CommandBarCloudTabsTest, ActivatingACloudRowClosesTheBarThenOpensTheViewer) {
  const CommandBarSnapshot& snapshot = ShowAllSpaces(OtherSpaceResult(
      5, {MakeTab("page-7", 5, "Quarterly plan", "https://plan.example/")}));
  const CommandBarItem* row = FindByTitle(snapshot, "Quarterly plan");
  ASSERT_TRUE(row);
  ASSERT_TRUE(row->enabled);

  const CommandBarService::ExecuteResult result =
      service_->Execute(service_->show_id(), row->id);
  EXPECT_EQ(result.error, CommandBarErrorCode::kOk);
  ASSERT_EQ(env_->opened_viewers.size(), 1u);
  EXPECT_EQ(env_->opened_viewers[0].space_id, kOtherSpace);
  EXPECT_EQ(env_->opened_viewers[0].page_id, "page-7");
  EXPECT_EQ(env_->opened_viewers[0].runtime_generation, 5u);
  EXPECT_EQ(env_->opened_viewers[0].document_generation, 4u);
  // The bar was already closed when the viewer opened, and activation touched
  // nothing of the window's own Space.
  EXPECT_FALSE(env_->host_showing_at_last_viewer_open);
  EXPECT_FALSE(service_->IsShowing());
  EXPECT_TRUE(env_->activated_tabs.empty());
  EXPECT_TRUE(env_->activated_spaces.empty());
  EXPECT_TRUE(env_->opened_urls.empty());
}

TEST_F(CommandBarCloudTabsTest, AnOpenedRowCannotBeReplayed) {
  const CommandBarSnapshot& snapshot = ShowAllSpaces(OtherSpaceResult(
      5, {MakeTab("p", 5, "Quarterly plan", "https://plan.example/")}));
  const std::string token = FindByTitle(snapshot, "Quarterly plan")->id;
  const uint64_t show = service_->show_id();
  EXPECT_EQ(service_->Execute(show, token).error, CommandBarErrorCode::kOk);
  EXPECT_EQ(service_->Execute(show, token).error,
            CommandBarErrorCode::kInvalidItem);
  EXPECT_EQ(env_->opened_viewers.size(), 1u);
}

TEST_F(CommandBarCloudTabsTest, NoActivationPathKeepsTheBarOpenAndOpensNothing) {
  env_->can_open_cloud_viewer = false;
  const CommandBarSnapshot& snapshot = ShowAllSpaces(OtherSpaceResult(
      5, {MakeTab("p", 5, "Quarterly plan", "https://plan.example/")}));
  const CommandBarItem* row = FindByTitle(snapshot, "Quarterly plan");
  ASSERT_TRUE(row);
  EXPECT_FALSE(row->enabled);
  EXPECT_EQ(row->disabled_reason,
            CommandBarDisabledReason::kCloudViewerUnavailable);
  const auto result = service_->Execute(service_->show_id(), row->id);
  EXPECT_EQ(result.error, CommandBarErrorCode::kRowDisabled);
  EXPECT_EQ(result.disabled_reason,
            CommandBarDisabledReason::kCloudViewerUnavailable);
  EXPECT_TRUE(service_->IsShowing());
  EXPECT_TRUE(env_->opened_viewers.empty());
}

TEST_F(CommandBarCloudTabsTest, ActivationPathLostAfterRenderIsRefusedAtExecute) {
  const CommandBarSnapshot& snapshot = ShowAllSpaces(OtherSpaceResult(
      5, {MakeTab("p", 5, "Quarterly plan", "https://plan.example/")}));
  const CommandBarItem* row = FindByTitle(snapshot, "Quarterly plan");
  ASSERT_TRUE(row && row->enabled);
  env_->can_open_cloud_viewer = false;  // Rendering was stale; the effect is not.
  const auto result = service_->Execute(service_->show_id(), row->id);
  EXPECT_EQ(result.error, CommandBarErrorCode::kRowDisabled);
  EXPECT_EQ(result.disabled_reason,
            CommandBarDisabledReason::kCloudViewerUnavailable);
  EXPECT_TRUE(service_->IsShowing());
  EXPECT_TRUE(env_->opened_viewers.empty());
}

TEST_F(CommandBarCloudTabsTest, ViewerTurningStaleBetweenRenderAndEnterIsRefused) {
  const CommandBarSnapshot& snapshot = ShowAllSpaces(OtherSpaceResult(
      5, {MakeTab("p", 5, "Quarterly plan", "https://plan.example/")}));
  const std::string token = FindByTitle(snapshot, "Quarterly plan")->id;

  // The viewer starts reconnecting; the token stays valid (same row) but the
  // fresh state denies it.
  env_->cloud_source->Deliver(OtherSpaceResult(
      5, {MakeTab("p", 5, "Quarterly plan", "https://plan.example/",
                  CloudViewerState::kReconnecting)}));
  auto result = service_->Execute(service_->show_id(), token);
  EXPECT_EQ(result.error, CommandBarErrorCode::kRowDisabled);
  EXPECT_EQ(result.disabled_reason,
            CommandBarDisabledReason::kCloudViewerReconnecting);

  // The runtime then stops: the page is no longer listed at all.
  env_->cloud_source->Deliver(
      OtherSpaceResult(5, {}, CloudRuntimeState::kStopped));
  result = service_->Execute(service_->show_id(), token);
  EXPECT_EQ(result.error, CommandBarErrorCode::kInvalidItem);
  EXPECT_TRUE(env_->opened_viewers.empty());
}

TEST_F(CommandBarCloudTabsTest, WindowUnregisteredBeforeEnterOpensNothing) {
  const CommandBarSnapshot& snapshot = ShowAllSpaces(OtherSpaceResult(
      5, {MakeTab("p", 5, "Quarterly plan", "https://plan.example/")}));
  const std::string token = FindByTitle(snapshot, "Quarterly plan")->id;
  env_->current_space.reset();
  EXPECT_EQ(service_->Execute(service_->show_id(), token).error,
            CommandBarErrorCode::kWindowGone);
  EXPECT_TRUE(env_->opened_viewers.empty());
  EXPECT_FALSE(service_->IsShowing());
}

TEST_F(CommandBarCloudTabsTest, ViewerOpenFailureAfterCloseIsReported) {
  env_->open_cloud_viewer_succeeds = false;
  const CommandBarSnapshot& snapshot = ShowAllSpaces(OtherSpaceResult(
      5, {MakeTab("p", 5, "Quarterly plan", "https://plan.example/")}));
  const std::string token = FindByTitle(snapshot, "Quarterly plan")->id;
  EXPECT_EQ(service_->Execute(service_->show_id(), token).error,
            CommandBarErrorCode::kTargetGone);
  EXPECT_TRUE(env_->opened_viewers.empty());
}

TEST_F(CommandBarCloudTabsTest, AgentOwnedSpaceDoesNotBlockReadOnlyViewing) {
  // Opening the viewer creates no input in the window's own Space, so the
  // human-effect policy (P1) does not apply to it.
  env_->SetLease(spaces::SpaceControlLeaseRegistry::Holder::kAgent, 2,
                 TestTime(5000));
  const CommandBarSnapshot& snapshot = ShowAllSpaces(OtherSpaceResult(
      5, {MakeTab("p", 5, "Quarterly plan", "https://plan.example/")}));
  const CommandBarItem* row = FindByTitle(snapshot, "Quarterly plan");
  ASSERT_TRUE(row && row->enabled);
  EXPECT_EQ(service_->Execute(service_->show_id(), row->id).error,
            CommandBarErrorCode::kOk);
  EXPECT_EQ(env_->opened_viewers.size(), 1u);
}

TEST_F(CommandBarCloudTabsTest, ForgedTokenCannotOpenAViewer) {
  ShowAllSpaces(OtherSpaceResult(
      5, {MakeTab("p", 5, "Quarterly plan", "https://plan.example/")}));
  EXPECT_EQ(service_->Execute(service_->show_id(), "cloud-9/p").error,
            CommandBarErrorCode::kInvalidItem);
  EXPECT_TRUE(env_->opened_viewers.empty());
}

TEST_F(CommandBarCloudTabsTest, SourceAndResultLiveForOneShowOnly) {
  Show();
  EXPECT_EQ(env_->cloud_sources_created, 1);
  FakeCloudTabSource* first = env_->cloud_source;
  ASSERT_TRUE(first);
  // Hold the delivery path of the first show's source.
  first->Deliver(OtherSpaceResult(
      5, {MakeTab("p", 5, "Quarterly plan", "https://plan.example/")}));

  service_->Hide();
  EXPECT_EQ(env_->cloud_sources_destroyed, 1);
  EXPECT_EQ(env_->cloud_source, nullptr);

  Show();
  EXPECT_EQ(env_->cloud_sources_created, 2);
  service_->SetScopeForTesting(CommandBarScope::kAllSpaces);
  // Nothing of the previous show survives until the new source answers.
  EXPECT_FALSE(SnapshotMentions(Query(), "Quarterly plan"));
}

TEST_F(CommandBarCloudTabsTest, LateResultOfAFinishedShowIsDropped) {
  Show();
  const CloudTabSource::ResultCallback old_show_callback =
      env_->last_cloud_callback;
  ASSERT_FALSE(old_show_callback.is_null());
  service_->Hide();

  Show();
  service_->SetScopeForTesting(CommandBarScope::kAllSpaces);
  Query();
  const size_t snapshots = observer_.snapshots.size();
  // The old show's callback fires late, in the middle of the new show.
  old_show_callback.Run(OtherSpaceResult(
      5, {MakeTab("p", 5, "Stale title", "https://stale/")}));
  EXPECT_EQ(observer_.snapshots.size(), snapshots);
  EXPECT_FALSE(SnapshotMentions(Query(), "Stale title"));
}

TEST_F(CommandBarCloudTabsTest, SynchronousResultBeforeTheFirstQueryIsKept) {
  CloudTabsResult disabled;
  disabled.status = CloudTabsStatus::kProviderDisabled;
  env_->cloud_sync_result = disabled;
  Show();
  // Nothing was published during Show(): the first query reads the result.
  EXPECT_TRUE(observer_.snapshots.empty());
  const CommandBarSnapshot& snapshot = Query();
  const CommandBarItem* status = nullptr;
  for (const CommandBarItem& item : snapshot.items) {
    if (item.disabled_reason ==
        CommandBarDisabledReason::kCloudTabsUnavailable) {
      status = &item;
    }
  }
  ASSERT_TRUE(status);
  EXPECT_EQ(status->kind, CommandBarItemKind::kStatus);
  EXPECT_EQ(status->location, CommandBarLocation::kCloud);
  // Informational: it is the last row and cannot be executed.
  EXPECT_EQ(&snapshot.items.back(), status);
  EXPECT_EQ(service_->Execute(service_->show_id(), status->id).error,
            CommandBarErrorCode::kRowDisabled);
}

TEST_F(CommandBarCloudTabsTest, DisabledProviderStaysSilentForAnUnpairedSpace) {
  env_->facts.binding.reset();
  CloudTabsResult disabled;
  disabled.status = CloudTabsStatus::kProviderDisabled;
  env_->cloud_sync_result = disabled;
  Show();
  const CommandBarSnapshot& snapshot = Query();
  EXPECT_FALSE(FindByTitle(snapshot, "Cloud tabs are not available yet"));
}

}  // namespace cloud_chrome::command_bar
