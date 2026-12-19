// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Tests for the "Other devices" section of the command bar: the rows made from
// the synced snapshot of the account's other devices, "Open here", and
// "Move to Cloud Space" through the existing Move flow. The snapshot, the
// Move source and the window are all fakes.

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_item.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_move.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_service.h"
#include "chrome/browser/cloud_chrome/command_bar/fake_command_bar_environment.h"
#include "chrome/browser/cloud_chrome/command_bar/remote_device_tab_provider.h"
#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::command_bar {

namespace {

using Holder = spaces::SpaceControlLeaseRegistry::Holder;

constexpr char kLocalUrl[] = "https://local.example/page";

CommandBarEnvironment::RemoteDeviceTab Remote(std::string device,
                                              std::string space,
                                              std::string title,
                                              std::string url) {
  return CommandBarEnvironment::RemoteDeviceTab{.device_name = std::move(device),
                                                .space_name = std::move(space),
                                                .title = std::move(title),
                                                .url = std::move(url)};
}

std::vector<const CommandBarItem*> OfKind(const CommandBarSnapshot& snapshot,
                                          CommandBarItemKind kind) {
  std::vector<const CommandBarItem*> found;
  for (const CommandBarItem& item : snapshot.items) {
    if (item.kind == kind) {
      found.push_back(&item);
    }
  }
  return found;
}

const CommandBarItem* FindKindTitle(const CommandBarSnapshot& snapshot,
                                    CommandBarItemKind kind,
                                    std::string_view title) {
  for (const CommandBarItem& item : snapshot.items) {
    if (item.kind == kind && item.title == title) {
      return &item;
    }
  }
  return nullptr;
}

MoveDestination Destination(std::string id, std::string name) {
  MoveDestination destination;
  destination.space_id = std::move(id);
  destination.name = std::move(name);
  destination.runtime_generation = 5;
  destination.lease_holder = MoveLeaseHolder::kHuman;
  destination.lease_held_by_you = true;
  destination.lease_epoch = 3;
  destination.lease_runtime_generation = 5;
  destination.lease_expires_at = TestTime(2000);
  return destination;
}

class RemoteDeviceTabTest : public testing::Test {
 protected:
  RemoteDeviceTabTest() {
    auto environment = std::make_unique<FakeCommandBarEnvironment>(&host_);
    env_ = environment.get();
    env_->tabs = {CommandBarEnvironment::OpenTab{.tab_id = 7,
                                                 .title = "Local",
                                                 .url = kLocalUrl,
                                                 .last_active = TestTime(10),
                                                 .active = true}};
    env_->current_tab = env_->tabs[0];
    env_->spaces = {{"space-a", "Work"}};
    env_->remote_tabs = {
        Remote("Desktop", "Research", "Rust book", "https://doc.rust-lang.org/book/"),
        Remote("Desktop", "Research", "Bug tracker", "https://bugs.example/42"),
        Remote("Phone", "Home", "Recipe", "https://food.example/soup"),
    };
    service_ = std::make_unique<CommandBarService>(std::move(environment));
    service_->SetHost(&host_);
    service_->AddObserver(&observer_);
  }

  ~RemoteDeviceTabTest() override { service_->RemoveObserver(&observer_); }

  void EnableMove() {
    env_->move_rows_enabled = true;
    env_->Pair(2);
    env_->SetLease(Holder::kHuman, 2, TestTime(2000));
    env_->facts.now = TestTime(1000);
  }

  void Show() { ASSERT_TRUE(service_->Show()); }

  const CommandBarSnapshot& Query(std::string_view text = "") {
    EXPECT_TRUE(service_->Query(service_->show_id(), ++query_id_, text));
    EXPECT_FALSE(observer_.snapshots.empty());
    return observer_.snapshots.back();
  }

  const CommandBarSnapshot& Latest() const { return observer_.snapshots.back(); }

  CommandBarService::ExecuteResult Execute(const CommandBarItem* item) {
    EXPECT_NE(item, nullptr);
    return service_->Execute(service_->show_id(), item ? item->id : "");
  }

  FakeCommandBarHost host_;
  RecordingObserver observer_;
  std::unique_ptr<CommandBarService> service_;
  raw_ptr<FakeCommandBarEnvironment> env_ = nullptr;
  uint64_t query_id_ = 0;
};

TEST_F(RemoteDeviceTabTest, NoSectionWithoutSyncedTabs) {
  env_->remote_tabs.clear();
  Show();
  const CommandBarSnapshot& snapshot = Query();
  EXPECT_TRUE(OfKind(snapshot, CommandBarItemKind::kRemoteTab).empty());
  EXPECT_TRUE(OfKind(snapshot, CommandBarItemKind::kRemoteTabMove).empty());
}

TEST_F(RemoteDeviceTabTest, ListsOtherDevicesTabsWithDeviceAndSpace) {
  Show();
  const CommandBarSnapshot& snapshot = Query();
  const auto rows = OfKind(snapshot, CommandBarItemKind::kRemoteTab);
  ASSERT_EQ(3u, rows.size());
  EXPECT_EQ("Rust book", rows[0]->title);
  EXPECT_EQ("Desktop · Research", rows[0]->subtitle);
  EXPECT_EQ(RemoteDeviceTabProvider::kSectionLabel, rows[0]->space_label);
  EXPECT_EQ(CommandBarLocation::kLocal, rows[0]->location);
  EXPECT_TRUE(rows[0]->enabled);
  // The page gets no address to look a favicon up with, and no Space id of
  // another device.
  EXPECT_TRUE(rows[0]->url.empty());
  EXPECT_EQ("Phone · Home", rows[2]->subtitle);
}

TEST_F(RemoteDeviceTabTest, NoMoveRowsWhenMoveIsOffOrTheSpaceIsUnpaired) {
  Show();
  EXPECT_TRUE(
      OfKind(Query(), CommandBarItemKind::kRemoteTabMove).empty());

  EnableMove();
  env_->facts.binding.reset();
  env_->facts.lease.reset();
  service_->Hide();
  Show();
  const CommandBarSnapshot& unpaired = Query();
  EXPECT_EQ(3u, OfKind(unpaired, CommandBarItemKind::kRemoteTab).size());
  EXPECT_TRUE(OfKind(unpaired, CommandBarItemKind::kRemoteTabMove).empty());
}

TEST_F(RemoteDeviceTabTest, MoveRowFollowsEachTabWhenMoveIsOn) {
  EnableMove();
  Show();
  const CommandBarSnapshot& snapshot = Query();
  const auto moves = OfKind(snapshot, CommandBarItemKind::kRemoteTabMove);
  ASSERT_EQ(3u, moves.size());
  EXPECT_TRUE(moves[0]->enabled);
  EXPECT_EQ("Rust book", moves[0]->title);
  // "Open here" comes right before its "Move to Cloud Space".
  for (size_t i = 0; i + 1 < snapshot.items.size(); ++i) {
    if (snapshot.items[i].kind == CommandBarItemKind::kRemoteTab) {
      ASSERT_EQ(CommandBarItemKind::kRemoteTabMove, snapshot.items[i + 1].kind);
      EXPECT_EQ(snapshot.items[i].title, snapshot.items[i + 1].title);
    }
  }
}

TEST_F(RemoteDeviceTabTest, QueryMatchesTitleAddressDeviceAndSpace) {
  Show();
  EXPECT_EQ(1u, OfKind(Query("rust"), CommandBarItemKind::kRemoteTab).size());
  EXPECT_EQ(1u, OfKind(Query("soup"), CommandBarItemKind::kRemoteTab).size());
  EXPECT_EQ(2u, OfKind(Query("desktop"), CommandBarItemKind::kRemoteTab).size());
  EXPECT_EQ(1u, OfKind(Query("home"), CommandBarItemKind::kRemoteTab).size());
  EXPECT_TRUE(OfKind(Query("nothing-like-it"), CommandBarItemKind::kRemoteTab)
                  .empty());
}

TEST_F(RemoteDeviceTabTest, TheSectionStaysShortUntilTheUserTypes) {
  env_->remote_tabs.clear();
  for (int i = 0; i < 20; ++i) {
    env_->remote_tabs.push_back(Remote(
        "Desktop", "Work", "Page " + std::to_string(i),
        "https://e.example/" + std::to_string(i)));
  }
  Show();
  EXPECT_EQ(RemoteDeviceTabProvider::kMaxTabsEmptyQuery,
            OfKind(Query(), CommandBarItemKind::kRemoteTab).size());
  EXPECT_EQ(RemoteDeviceTabProvider::kMaxTabsQuery,
            OfKind(Query("page"), CommandBarItemKind::kRemoteTab).size());
}

TEST_F(RemoteDeviceTabTest, AddressesTheBarMayNotOpenAreNeverListed) {
  env_->remote_tabs = {
      Remote("Desktop", "Work", "Settings", "chrome://settings/"),
      Remote("Desktop", "Work", "Local file", "file:///etc/hosts"),
      Remote("Desktop", "Work", "Creds", "https://user:pw@example.com/"),
      Remote("Desktop", "Work", "Fine", "https://fine.example/"),
  };
  Show();
  const auto rows = OfKind(Query(), CommandBarItemKind::kRemoteTab);
  ASSERT_EQ(1u, rows.size());
  EXPECT_EQ("Fine", rows[0]->title);
}

TEST_F(RemoteDeviceTabTest, OpenHereOpensTheAddressInANewTabAfterClosingTheBar) {
  Show();
  const CommandBarItem* row = FindKindTitle(
      Query(), CommandBarItemKind::kRemoteTab, "Bug tracker");
  ASSERT_NE(nullptr, row);
  const auto result = Execute(row);
  EXPECT_EQ(CommandBarErrorCode::kOk, result.error);
  ASSERT_EQ(1u, env_->opened_urls.size());
  EXPECT_EQ("https://bugs.example/42", env_->opened_urls[0].url);
  // Closed first, so the new tab takes focus from a closed bar.
  EXPECT_FALSE(env_->host_showing_at_last_effect);
  EXPECT_FALSE(service_->IsShowing());
}

TEST_F(RemoteDeviceTabTest, OpenHereRefusesATabThatLeftTheSnapshot) {
  Show();
  const CommandBarItem* row = FindKindTitle(
      Query(), CommandBarItemKind::kRemoteTab, "Bug tracker");
  ASSERT_NE(nullptr, row);
  env_->remote_tabs.erase(env_->remote_tabs.begin() + 1);
  EXPECT_EQ(CommandBarErrorCode::kTargetGone, Execute(row).error);
  EXPECT_TRUE(env_->opened_urls.empty());
  EXPECT_TRUE(service_->IsShowing());
}

TEST_F(RemoteDeviceTabTest, OpenHereIsPausedWhileAnAgentOwnsTheSpace) {
  EnableMove();
  env_->SetLease(Holder::kAgent, 2, TestTime(2000));
  Show();
  const CommandBarSnapshot& snapshot = Query();
  const CommandBarItem* row =
      FindKindTitle(snapshot, CommandBarItemKind::kRemoteTab, "Bug tracker");
  ASSERT_NE(nullptr, row);
  EXPECT_FALSE(row->enabled);
  EXPECT_EQ("AGENT_OWNS_SPACE", std::string(DisabledReasonCode(row->disabled_reason)));
  EXPECT_EQ(CommandBarErrorCode::kRowDisabled, Execute(row).error);
  EXPECT_TRUE(env_->opened_urls.empty());
}

TEST_F(RemoteDeviceTabTest, APageCannotForgeATarget) {
  Show();
  Query();
  EXPECT_EQ(CommandBarErrorCode::kInvalidItem,
            service_->Execute(service_->show_id(), "https://evil.example/").error);
  EXPECT_TRUE(env_->opened_urls.empty());
}

TEST_F(RemoteDeviceTabTest, MoveOpensTheTabHereThenShowsThePickerForIt) {
  EnableMove();
  env_->open_url_activates_new_tab = true;
  Show();
  const CommandBarItem* row = FindKindTitle(
      Query(), CommandBarItemKind::kRemoteTabMove, "Bug tracker");
  ASSERT_NE(nullptr, row);
  ASSERT_TRUE(row->enabled);
  EXPECT_EQ(CommandBarErrorCode::kOk, Execute(row).error);

  ASSERT_EQ(1u, env_->opened_urls.size());
  EXPECT_EQ("https://bugs.example/42", env_->opened_urls[0].url);
  // The bar stays open for the picker, and holds focus.
  EXPECT_TRUE(service_->IsShowing());
  EXPECT_TRUE(host_.showing);
  EXPECT_GE(host_.focus_count, 1);
  EXPECT_EQ(CommandBarMode::kMoveToCloud, Latest().mode);
  ASSERT_NE(nullptr, env_->move_source);
  ASSERT_EQ(1u, env_->move_source->list_requests.size());

  // Choosing a destination moves the tab that was just opened.
  MoveDestinationsResult listing;
  listing.status = MoveDestinationsStatus::kOk;
  listing.destinations = {Destination("cloud-1", "Cloud One")};
  env_->move_source->DeliverDestinations(std::move(listing));
  const CommandBarItem* destination =
      FindKindTitle(Latest(), CommandBarItemKind::kMoveDestination, "Cloud One");
  ASSERT_NE(nullptr, destination);
  ASSERT_TRUE(destination->enabled);
  EXPECT_EQ(CommandBarErrorCode::kOk, Execute(destination).error);
  ASSERT_EQ(1u, env_->move_source->started.size());
  EXPECT_EQ("https://bugs.example/42", env_->move_source->started[0].source.url);
  EXPECT_EQ("cloud-1", env_->move_source->started[0].destination_space_id);
}

TEST_F(RemoteDeviceTabTest, MoveNeverMovesAnOlderTabWhenTheNewOneIsNotActive) {
  EnableMove();
  // The window keeps showing the old tab: nothing the user had open moves.
  env_->open_url_activates_new_tab = false;
  Show();
  const CommandBarItem* row = FindKindTitle(
      Query(), CommandBarItemKind::kRemoteTabMove, "Bug tracker");
  ASSERT_NE(nullptr, row);
  EXPECT_EQ(CommandBarErrorCode::kTargetGone, Execute(row).error);
  EXPECT_EQ(CommandBarMode::kList, Latest().mode);
  EXPECT_TRUE(env_->move_source->list_requests.empty());
}

TEST_F(RemoteDeviceTabTest, MoveIsDisabledAndOpensNothingWithoutAMoveTransport) {
  EnableMove();
  env_->move_source_available = false;
  env_->open_url_activates_new_tab = true;
  Show();
  const CommandBarItem* row = FindKindTitle(
      Query(), CommandBarItemKind::kRemoteTabMove, "Bug tracker");
  ASSERT_NE(nullptr, row);
  EXPECT_FALSE(row->enabled);
  EXPECT_EQ("MOVE_UNAVAILABLE", std::string(DisabledReasonCode(row->disabled_reason)));
  EXPECT_EQ(CommandBarErrorCode::kRowDisabled, Execute(row).error);
  EXPECT_TRUE(env_->opened_urls.empty());
}

TEST_F(RemoteDeviceTabTest, MoveFollowsTheStrongLeaseCheck) {
  EnableMove();
  env_->open_url_activates_new_tab = true;
  env_->SetLease(Holder::kHuman, 2, TestTime(500));  // Expired at now = 1000.
  Show();
  const CommandBarItem* row = FindKindTitle(
      Query(), CommandBarItemKind::kRemoteTabMove, "Bug tracker");
  ASSERT_NE(nullptr, row);
  EXPECT_FALSE(row->enabled);
  EXPECT_EQ(CommandBarErrorCode::kRowDisabled, Execute(row).error);
  EXPECT_TRUE(env_->opened_urls.empty());
}

}  // namespace

}  // namespace cloud_chrome::command_bar
