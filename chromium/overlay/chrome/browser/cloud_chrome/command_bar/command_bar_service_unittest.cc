// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/command_bar_service.h"

#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_item.h"
#include "chrome/browser/cloud_chrome/command_bar/fake_command_bar_environment.h"
#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "url/gurl.h"

namespace cloud_chrome::command_bar {

namespace {

using Holder = spaces::SpaceControlLeaseRegistry::Holder;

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

const CommandBarItem* FindKind(const CommandBarSnapshot& snapshot,
                               CommandBarItemKind kind) {
  for (const CommandBarItem& item : snapshot.items) {
    if (item.kind == kind) {
      return &item;
    }
  }
  return nullptr;
}

const CommandBarItem* FindTitle(const CommandBarSnapshot& snapshot,
                                std::string_view title) {
  for (const CommandBarItem& item : snapshot.items) {
    if (item.title == title) {
      return &item;
    }
  }
  return nullptr;
}

class CommandBarServiceTest : public testing::Test {
 protected:
  ScopedChromeUiScheme chrome_ui_scheme_;
  CommandBarServiceTest() {
    auto environment = std::make_unique<FakeCommandBarEnvironment>(&host_);
    env_ = environment.get();
    env_->tabs = {Tab(1, "Docs", "https://docs.example/", 10),
                  Tab(2, "Mail", "https://mail.example/", 20)};
    env_->spaces = {{"space-a", "Work"}, {"space-b", "Personal"}};
    service_ = std::make_unique<CommandBarService>(std::move(environment));
    service_->SetHost(&host_);
    service_->AddObserver(&observer_);
  }

  ~CommandBarServiceTest() override { service_->RemoveObserver(&observer_); }

  // Shows the bar and runs `text`; returns the published snapshot.
  CommandBarSnapshot ShowAndQuery(std::string_view text = "") {
    EXPECT_TRUE(service_->Show());
    EXPECT_TRUE(service_->Query(service_->show_id(), ++query_id_, text));
    EXPECT_FALSE(observer_.snapshots.empty());
    return observer_.snapshots.back();
  }

  FakeCommandBarHost host_;
  RecordingObserver observer_;
  std::unique_ptr<CommandBarService> service_;
  // Owned by `service_`; declared after it so the pointer is released before
  // the service (and the environment it owns) is destroyed.
  raw_ptr<FakeCommandBarEnvironment> env_ = nullptr;
  uint64_t query_id_ = 0;
};

}  // namespace

// ---------------------------------------------------------------- Lifecycle

TEST_F(CommandBarServiceTest, ShowRequiresAHost) {
  service_->SetHost(nullptr);
  EXPECT_FALSE(service_->Show());
  EXPECT_FALSE(service_->IsShowing());
}

TEST_F(CommandBarServiceTest, UnregisteredWindowKeepsStockNewTab) {
  env_->current_space = std::nullopt;
  EXPECT_FALSE(service_->Show());
  EXPECT_FALSE(service_->IsShowing());
  EXPECT_EQ(host_.show_count, 0);
}

TEST_F(CommandBarServiceTest, ShowIsIdempotentAndFocusesTheOpenBar) {
  EXPECT_TRUE(service_->Show());
  const uint64_t show_id = service_->show_id();
  EXPECT_TRUE(service_->Show());  // Key repeat.
  EXPECT_EQ(host_.show_count, 1);
  EXPECT_EQ(host_.focus_count, 1);
  EXPECT_EQ(service_->show_id(), show_id) << "no new show was started";
}

TEST_F(CommandBarServiceTest, ShowPublishesNothingUntilFirstQuery) {
  EXPECT_TRUE(service_->Show());
  EXPECT_TRUE(observer_.snapshots.empty());
}

TEST_F(CommandBarServiceTest, HideResetsStateAndNotifiesBeforeClosing) {
  ShowAndQuery("");
  const uint64_t shown_id = service_->show_id();
  service_->Hide();
  EXPECT_FALSE(service_->IsShowing());
  EXPECT_EQ(observer_.reset_count, 1);
  EXPECT_EQ(host_.hide_count, 1);
  EXPECT_GT(service_->show_id(), shown_id);
  EXPECT_EQ(service_->scope(), CommandBarScope::kCurrentSpace);

  service_->Hide();  // Idempotent.
  EXPECT_EQ(observer_.reset_count, 1);
  EXPECT_EQ(host_.hide_count, 1);
}

TEST_F(CommandBarServiceTest, HostInitiatedCloseDoesNotCloseHostAgain) {
  ShowAndQuery("");
  service_->NotifyHostClosed();
  EXPECT_FALSE(service_->IsShowing());
  EXPECT_EQ(observer_.reset_count, 1);
  EXPECT_EQ(host_.hide_count, 0);
}

TEST_F(CommandBarServiceTest, ReopenStartsFromACleanSlate) {
  ShowAndQuery("docs");
  const uint64_t first_show = service_->show_id();
  service_->Hide();
  const size_t published = observer_.snapshots.size();

  ASSERT_TRUE(service_->Show());
  EXPECT_GT(service_->show_id(), first_show);
  EXPECT_EQ(service_->scope(), CommandBarScope::kCurrentSpace);
  // Blank until the first snapshot of the new show: nothing was republished.
  EXPECT_EQ(observer_.snapshots.size(), published);
  // The query counter restarted, so a first query id of 1 is accepted again,
  // and the previous show's text is not remembered.
  ASSERT_TRUE(service_->Query(service_->show_id(), 1, ""));
  EXPECT_NE(FindTitle(observer_.snapshots.back(), "Mail"), nullptr);
}

// ------------------------------------------------------------------- Query

TEST_F(CommandBarServiceTest, SnapshotEchoesShowAndQueryIds) {
  const CommandBarSnapshot snapshot = ShowAndQuery("");
  EXPECT_EQ(snapshot.show_id, service_->show_id());
  EXPECT_EQ(snapshot.query_id, query_id_);
  EXPECT_EQ(snapshot.scope, CommandBarScope::kCurrentSpace);
}

TEST_F(CommandBarServiceTest, RouteBindsExactAddressAndProfile) {
  env_->current_tab = env_->tabs.front();
  env_->route_key = "profile-b";
  const auto snapshot = ShowAndQuery("https://docs.example/p?q=1#heading");
  const auto* row = FindTitle(snapshot, "Open in Personal");
  ASSERT_TRUE(row);
  EXPECT_EQ(row->route_key, "profile-b");
  EXPECT_EQ(service_->Execute(service_->show_id(), row->id).error,
            CommandBarErrorCode::kOk);
  EXPECT_EQ(env_->routed_url, "https://docs.example/p?q=1#heading");
}

TEST_F(CommandBarServiceTest, RouteFailsClosedOnRebind) {
  env_->current_tab = env_->tabs.front();
  env_->route_key = "profile-b";
  const auto snapshot = ShowAndQuery("https://docs.example/");
  const auto* row = FindTitle(snapshot, "Open in Personal");
  ASSERT_TRUE(row);
  env_->route_key = "changed";
  EXPECT_EQ(service_->Execute(service_->show_id(), row->id).error,
            CommandBarErrorCode::kBlockedUrl);
  EXPECT_TRUE(env_->routed_url.empty());
}

TEST_F(CommandBarServiceTest, NoRouteForPrivilegedAddress) {
  env_->current_tab = env_->tabs.front();
  env_->route_key = "profile-b";
  const auto snapshot = ShowAndQuery("chrome://settings/");
  EXPECT_FALSE(FindTitle(snapshot, "Open in Personal"));
}

TEST_F(CommandBarServiceTest, EmptyQueryListsTabsByRecencyThenActions) {
  const CommandBarSnapshot snapshot = ShowAndQuery("");
  ASSERT_GE(snapshot.items.size(), 4u);
  EXPECT_EQ(snapshot.items[0].kind, CommandBarItemKind::kOpenTab);
  EXPECT_EQ(snapshot.items[0].title, "Mail");
  EXPECT_EQ(snapshot.items[1].kind, CommandBarItemKind::kOpenTab);
  EXPECT_EQ(snapshot.items[1].title, "Docs");
  EXPECT_NE(snapshot.items[2].kind, CommandBarItemKind::kOpenTab);
  EXPECT_NE(FindKind(snapshot, CommandBarItemKind::kSpaceNewLocal), nullptr);
  EXPECT_NE(FindKind(snapshot, CommandBarItemKind::kSpaceSwitch), nullptr);
  EXPECT_NE(FindKind(snapshot, CommandBarItemKind::kSignIn), nullptr);
}

TEST_F(CommandBarServiceTest, ItemIdsAreUniqueAndOpaque) {
  const CommandBarSnapshot snapshot = ShowAndQuery("");
  std::set<std::string> ids;
  for (const CommandBarItem& item : snapshot.items) {
    EXPECT_FALSE(item.id.empty());
    ids.insert(item.id);
  }
  EXPECT_EQ(ids.size(), snapshot.items.size());
}

TEST_F(CommandBarServiceTest, OnlyTheCurrentSpacesTabsAreListed) {
  // The environment contract returns the current Space's tabs only; the
  // service adds nothing from other Spaces, only their names as switch rows.
  const CommandBarSnapshot snapshot = ShowAndQuery("");
  for (const CommandBarItem& item : snapshot.items) {
    if (item.kind == CommandBarItemKind::kOpenTab) {
      EXPECT_EQ(item.space_id, "space-a");
    }
    if (item.kind == CommandBarItemKind::kSpaceSwitch) {
      EXPECT_TRUE(item.url.empty());
    }
  }
}

TEST_F(CommandBarServiceTest, QueryFromStaleOrWrongShowIsDropped) {
  ASSERT_TRUE(service_->Show());
  const uint64_t show_id = service_->show_id();
  EXPECT_FALSE(service_->Query(show_id + 1, 1, ""));
  EXPECT_FALSE(service_->Query(show_id - 1, 1, ""));
  EXPECT_TRUE(observer_.snapshots.empty());

  service_->Hide();
  EXPECT_FALSE(service_->Query(show_id, 1, "")) << "bar is not showing";
  EXPECT_FALSE(service_->Query(service_->show_id(), 1, ""))
      << "bar is not showing";
  EXPECT_TRUE(observer_.snapshots.empty());
}

TEST_F(CommandBarServiceTest, QueryNotNewerThanLastAcceptedIsDropped) {
  ASSERT_TRUE(service_->Show());
  const uint64_t show_id = service_->show_id();
  EXPECT_TRUE(service_->Query(show_id, 5, "docs"));
  EXPECT_FALSE(service_->Query(show_id, 5, "mail"));
  EXPECT_FALSE(service_->Query(show_id, 4, "mail"));
  EXPECT_EQ(observer_.snapshots.size(), 1u);
  EXPECT_TRUE(service_->Query(show_id, 6, "mail"));
  EXPECT_EQ(observer_.snapshots.size(), 2u);
}

TEST_F(CommandBarServiceTest, QueryOnAWindowThatLeftItsSpaceOffersNothing) {
  ASSERT_TRUE(service_->Show());
  env_->current_space = std::nullopt;
  ASSERT_TRUE(service_->Query(service_->show_id(), 1, ""));
  EXPECT_TRUE(observer_.snapshots.back().items.empty());
}

// ------------------------------------------------------------------- Scope

TEST_F(CommandBarServiceTest, ScopeIsCurrentSpaceUntilTheToggleIsUsed) {
  // The All Spaces toggle itself is covered in command_bar_all_spaces_unittest.
  ASSERT_TRUE(service_->Show());
  const uint64_t show_id = service_->show_id();
  EXPECT_EQ(service_->scope(), CommandBarScope::kCurrentSpace);
  // Asking for the scope it already has is a no-op.
  EXPECT_EQ(service_->SetScope(show_id, CommandBarScope::kCurrentSpace),
            CommandBarErrorCode::kOk);
  EXPECT_EQ(service_->scope(), CommandBarScope::kCurrentSpace);
}

TEST_F(CommandBarServiceTest, ScopeChangeFromStaleOrAbsentShowIsRejected) {
  EXPECT_EQ(service_->SetScope(service_->show_id(),
                               CommandBarScope::kCurrentSpace),
            CommandBarErrorCode::kScopeUnavailable)
      << "bar is not showing";
  ASSERT_TRUE(service_->Show());
  EXPECT_EQ(service_->SetScope(service_->show_id() + 1,
                               CommandBarScope::kCurrentSpace),
            CommandBarErrorCode::kScopeUnavailable);
}

// ------------------------------------------------------- Execute: switching

TEST_F(CommandBarServiceTest, SwitchToTabClosesTheBarThenActivates) {
  const CommandBarSnapshot snapshot = ShowAndQuery("");
  const CommandBarItem* docs = FindTitle(snapshot, "Docs");
  ASSERT_NE(docs, nullptr);

  const CommandBarService::ExecuteResult result =
      service_->Execute(snapshot.show_id, docs->id);
  EXPECT_EQ(result.error, CommandBarErrorCode::kOk);
  EXPECT_EQ(env_->activated_tabs, (std::vector<int32_t>{1}));
  EXPECT_FALSE(env_->host_showing_at_last_effect)
      << "the bar must be closed before the tab is activated";
  EXPECT_FALSE(service_->IsShowing());
}

TEST_F(CommandBarServiceTest, SwitchToSpaceClosesTheBarThenActivates) {
  const CommandBarSnapshot snapshot = ShowAndQuery("");
  const CommandBarItem* personal = FindTitle(snapshot, "Personal");
  ASSERT_NE(personal, nullptr);
  ASSERT_EQ(personal->kind, CommandBarItemKind::kSpaceSwitch);

  EXPECT_EQ(service_->Execute(snapshot.show_id, personal->id).error,
            CommandBarErrorCode::kOk);
  EXPECT_EQ(env_->activated_spaces, (std::vector<std::string>{"space-b"}));
  EXPECT_FALSE(env_->host_showing_at_last_effect);
  EXPECT_FALSE(service_->IsShowing());
}

TEST_F(CommandBarServiceTest, SwitchToASpaceThatIsGoneReportsTargetGone) {
  const CommandBarSnapshot snapshot = ShowAndQuery("");
  const CommandBarItem* personal = FindTitle(snapshot, "Personal");
  ASSERT_NE(personal, nullptr);

  // The Space service refuses (the Space was removed after HasSpace, or the
  // service is gone): the page must not be told OK.
  env_->activate_space_succeeds = false;
  const CommandBarService::ExecuteResult result =
      service_->Execute(snapshot.show_id, personal->id);
  EXPECT_EQ(result.error, CommandBarErrorCode::kTargetGone);
  EXPECT_TRUE(env_->activated_spaces.empty());
  EXPECT_FALSE(service_->IsShowing())
      << "activation follows the close, as for every other effect";
}

TEST_F(CommandBarServiceTest, SwitchToARemovedSpaceIsRefusedBeforeClosing) {
  const CommandBarSnapshot snapshot = ShowAndQuery("");
  const CommandBarItem* personal = FindTitle(snapshot, "Personal");
  ASSERT_NE(personal, nullptr);
  env_->spaces = {{"space-a", "Work"}};  // Removed since the render.

  EXPECT_EQ(service_->Execute(snapshot.show_id, personal->id).error,
            CommandBarErrorCode::kTargetGone);
  EXPECT_TRUE(env_->activated_spaces.empty());
  EXPECT_TRUE(service_->IsShowing()) << "nothing was activated; stay open";
}

// ----------------------------------------------- Host that shows nothing

// Reproduces the stuck bar: a host that cannot present (its window is gone, or
// the previous bubble is still closing) used to leave the service believing a
// bar was open, which swallowed Cmd+T for the rest of the window's life.
TEST_F(CommandBarServiceTest, AHostThatCannotShowLeavesNoBarOpen) {
  host_.can_show = false;
  EXPECT_FALSE(service_->Show()) << "the caller must keep the stock new tab";
  EXPECT_FALSE(service_->IsShowing());
  EXPECT_EQ(host_.show_attempts, 1);
  EXPECT_EQ(host_.show_count, 0);
  // Its sources were rolled back with it.
  EXPECT_EQ(env_->sources_created, env_->sources_destroyed);
  EXPECT_EQ(env_->source, nullptr);
}

TEST_F(CommandBarServiceTest, ARefusedShowDoesNotBlockTheNextOne) {
  host_.can_show = false;
  EXPECT_FALSE(service_->Show());
  host_.can_show = true;
  EXPECT_TRUE(service_->Show());
  EXPECT_TRUE(service_->IsShowing());
  EXPECT_EQ(host_.show_count, 1);
  // The key-repeat path still focuses the real bar.
  EXPECT_TRUE(service_->Show());
  EXPECT_EQ(host_.focus_count, 1);
}

TEST_F(CommandBarServiceTest, ARefusedShowCancelsLateWorkOfItsAttempt) {
  host_.can_show = false;
  const uint64_t before = service_->show_id();
  EXPECT_FALSE(service_->Show());
  EXPECT_GT(service_->show_id(), before)
      << "the failed attempt's show id is retired";
  // A query for the attempt that never appeared is refused.
  EXPECT_FALSE(service_->Query(service_->show_id() - 1, 1, "x"));
  EXPECT_FALSE(service_->Query(service_->show_id(), 1, "x"));
  EXPECT_TRUE(observer_.snapshots.empty());
}

// If the host loses its bar without ever telling the service, the next command
// must start a new show instead of focusing a bar nobody can see.
TEST_F(CommandBarServiceTest, ABarTheHostNoLongerHasIsReplacedNotFocused) {
  ASSERT_TRUE(service_->Show());
  const uint64_t first = service_->show_id();
  host_.showing = false;  // Gone without NotifyHostClosed().
  EXPECT_TRUE(service_->Show());
  EXPECT_EQ(host_.focus_count, 0) << "focused a bar that was not there";
  EXPECT_EQ(host_.show_count, 2);
  EXPECT_GT(service_->show_id(), first);
  EXPECT_TRUE(service_->IsShowing());
}

TEST_F(CommandBarServiceTest, NewLocalSpaceClosesTheBarThenCreates) {
  const CommandBarSnapshot snapshot = ShowAndQuery("");
  const CommandBarItem* row =
      FindKind(snapshot, CommandBarItemKind::kSpaceNewLocal);
  ASSERT_NE(row, nullptr);

  EXPECT_EQ(service_->Execute(snapshot.show_id, row->id).error,
            CommandBarErrorCode::kOk);
  EXPECT_EQ(env_->created_local_spaces, 1);
  EXPECT_FALSE(env_->host_showing_at_last_effect);
}

TEST_F(CommandBarServiceTest, NewLocalSpaceRevalidatesAtExecuteTime) {
  const CommandBarSnapshot snapshot = ShowAndQuery("");
  const CommandBarItem* row =
      FindKind(snapshot, CommandBarItemKind::kSpaceNewLocal);
  ASSERT_NE(row, nullptr);
  env_->can_create_local_space = false;

  EXPECT_EQ(service_->Execute(snapshot.show_id, row->id).error,
            CommandBarErrorCode::kRowDisabled);
  EXPECT_EQ(env_->created_local_spaces, 0);
  EXPECT_TRUE(service_->IsShowing());
}

// ------------------------------------------- Execute: stale selection paths

TEST_F(CommandBarServiceTest, ClosedTabIsTargetGoneAndTheListRefreshes) {
  const CommandBarSnapshot snapshot = ShowAndQuery("");
  const CommandBarItem* docs = FindTitle(snapshot, "Docs");
  ASSERT_NE(docs, nullptr);
  const std::string docs_id = docs->id;
  env_->RemoveTab(1);  // Closed between render and Enter.

  const size_t published = observer_.snapshots.size();
  EXPECT_EQ(service_->Execute(snapshot.show_id, docs_id).error,
            CommandBarErrorCode::kTargetGone);
  EXPECT_TRUE(env_->activated_tabs.empty());
  EXPECT_TRUE(service_->IsShowing()) << "the bar stays open";

  // A refreshed snapshot without the closed tab is published under the same
  // query id so the page re-renders.
  ASSERT_EQ(observer_.snapshots.size(), published + 1);
  const CommandBarSnapshot& refreshed = observer_.snapshots.back();
  EXPECT_EQ(refreshed.query_id, snapshot.query_id);
  EXPECT_EQ(FindTitle(refreshed, "Docs"), nullptr);
  EXPECT_NE(FindTitle(refreshed, "Mail"), nullptr);

  // The superseded token no longer resolves.
  EXPECT_EQ(service_->Execute(snapshot.show_id, docs_id).error,
            CommandBarErrorCode::kInvalidItem);
}

TEST_F(CommandBarServiceTest, RemovedSpaceIsTargetGoneAndNothingIsActivated) {
  const CommandBarSnapshot snapshot = ShowAndQuery("");
  const CommandBarItem* personal = FindTitle(snapshot, "Personal");
  ASSERT_NE(personal, nullptr);
  const std::string id = personal->id;
  env_->RemoveSpace("space-b");  // Unknown Space by the time of Enter.

  EXPECT_EQ(service_->Execute(snapshot.show_id, id).error,
            CommandBarErrorCode::kTargetGone);
  EXPECT_TRUE(env_->activated_spaces.empty());
  EXPECT_TRUE(service_->IsShowing());
  EXPECT_EQ(FindTitle(observer_.snapshots.back(), "Personal"), nullptr);
}

TEST_F(CommandBarServiceTest, SupersededSnapshotTokenIsInvalid) {
  ASSERT_TRUE(service_->Show());
  const uint64_t show_id = service_->show_id();
  ASSERT_TRUE(service_->Query(show_id, 1, ""));
  const std::string old_id = observer_.snapshots.back().items.front().id;
  ASSERT_TRUE(service_->Query(show_id, 2, "mail"));

  EXPECT_EQ(service_->Execute(show_id, old_id).error,
            CommandBarErrorCode::kInvalidItem);
  EXPECT_TRUE(env_->activated_tabs.empty());
}

TEST_F(CommandBarServiceTest, PreviousShowTokenIsInvalid) {
  const CommandBarSnapshot first = ShowAndQuery("");
  const std::string old_id = first.items.front().id;
  service_->Hide();
  ASSERT_TRUE(service_->Show());
  ASSERT_TRUE(service_->Query(service_->show_id(), 1, ""));

  // With the old show id, and with the new show id.
  EXPECT_EQ(service_->Execute(first.show_id, old_id).error,
            CommandBarErrorCode::kInvalidItem);
  EXPECT_EQ(service_->Execute(service_->show_id(), old_id).error,
            CommandBarErrorCode::kInvalidItem);
  EXPECT_TRUE(env_->activated_tabs.empty());
}

TEST_F(CommandBarServiceTest, ForgedAndMisdirectedTokensAreInvalid) {
  const CommandBarSnapshot snapshot = ShowAndQuery("");
  const std::string real_id = snapshot.items.front().id;

  EXPECT_EQ(service_->Execute(snapshot.show_id, "forged").error,
            CommandBarErrorCode::kInvalidItem);
  EXPECT_EQ(service_->Execute(snapshot.show_id, "").error,
            CommandBarErrorCode::kInvalidItem);
  EXPECT_EQ(service_->Execute(snapshot.show_id + 1, real_id).error,
            CommandBarErrorCode::kInvalidItem);

  // A token from another bar (another window's service) does not resolve here.
  FakeCommandBarHost other_host;
  auto other_env = std::make_unique<FakeCommandBarEnvironment>(&other_host);
  other_env->tabs = env_->tabs;
  other_env->spaces = env_->spaces;
  CommandBarService other(std::move(other_env));
  other.SetHost(&other_host);
  RecordingObserver other_observer;
  other.AddObserver(&other_observer);
  ASSERT_TRUE(other.Show());
  ASSERT_TRUE(other.Query(other.show_id(), 1, ""));
  const std::string other_id = other_observer.snapshots.back().items.front().id;
  EXPECT_EQ(service_->Execute(snapshot.show_id, other_id).error,
            CommandBarErrorCode::kInvalidItem);
  other.RemoveObserver(&other_observer);

  EXPECT_TRUE(env_->activated_tabs.empty());
  EXPECT_TRUE(service_->IsShowing());
}

TEST_F(CommandBarServiceTest, ExecuteWhileNotShowingIsInvalid) {
  const CommandBarSnapshot snapshot = ShowAndQuery("");
  const std::string id = snapshot.items.front().id;
  service_->Hide();
  EXPECT_EQ(service_->Execute(snapshot.show_id, id).error,
            CommandBarErrorCode::kInvalidItem);
  EXPECT_TRUE(env_->activated_tabs.empty());
}

TEST_F(CommandBarServiceTest, WindowLeavingItsSpaceBeforeEnterIsWindowGone) {
  const CommandBarSnapshot snapshot = ShowAndQuery("");
  const CommandBarItem* docs = FindTitle(snapshot, "Docs");
  ASSERT_NE(docs, nullptr);
  env_->current_space = std::nullopt;  // Window unregistered / destroyed.

  EXPECT_EQ(service_->Execute(snapshot.show_id, docs->id).error,
            CommandBarErrorCode::kWindowGone);
  EXPECT_TRUE(env_->activated_tabs.empty());
  EXPECT_FALSE(service_->IsShowing()) << "WINDOW_GONE closes the bar";
}

TEST_F(CommandBarServiceTest, TabRowIsNotExecutedForADifferentSpace) {
  const CommandBarSnapshot snapshot = ShowAndQuery("");
  const CommandBarItem* docs = FindTitle(snapshot, "Docs");
  ASSERT_NE(docs, nullptr);
  env_->current_space = "space-b";  // Window now resolves to another Space.

  EXPECT_EQ(service_->Execute(snapshot.show_id, docs->id).error,
            CommandBarErrorCode::kWindowGone);
  EXPECT_TRUE(env_->activated_tabs.empty());
}

TEST_F(CommandBarServiceTest, WindowGoneBeforeSwitchToSpaceIsWindowGone) {
  const CommandBarSnapshot snapshot = ShowAndQuery("");
  const CommandBarItem* personal = FindTitle(snapshot, "Personal");
  ASSERT_NE(personal, nullptr);
  env_->current_space = std::nullopt;

  EXPECT_EQ(service_->Execute(snapshot.show_id, personal->id).error,
            CommandBarErrorCode::kWindowGone);
  EXPECT_TRUE(env_->activated_spaces.empty());
}

// ------------------------------------------------ Lease-aware row behavior

// [P1] An agent-owned Space opens the bar in an explained state rather than
// falling back to a blank tab; tab and Space switching remain available.
TEST_F(CommandBarServiceTest, AgentOwnedSpaceShowsAnExplainedState) {
  env_->Pair(2);
  env_->SetLease(Holder::kAgent, 2, TestTime(2000));
  const CommandBarSnapshot snapshot = ShowAndQuery("");

  const CommandBarItem& last = snapshot.items.back();
  EXPECT_EQ(last.kind, CommandBarItemKind::kStatus)
      << "status rows go last and never take the first-row selection";
  EXPECT_FALSE(last.enabled);
  EXPECT_EQ(last.disabled_reason, CommandBarDisabledReason::kAgentOwnsSpace);
  EXPECT_FALSE(last.disabled_explanation.empty());

  const CommandBarItem* takeover =
      FindKind(snapshot, CommandBarItemKind::kSpaceTakeover);
  ASSERT_NE(takeover, nullptr);
  EXPECT_FALSE(takeover->enabled);
  EXPECT_EQ(takeover->disabled_reason,
            CommandBarDisabledReason::kTakeoverUnavailable);

  const CommandBarItem* docs = FindTitle(snapshot, "Docs");
  ASSERT_NE(docs, nullptr);
  EXPECT_TRUE(docs->enabled);
  EXPECT_EQ(service_->Execute(snapshot.show_id, docs->id).error,
            CommandBarErrorCode::kOk);
  EXPECT_EQ(env_->activated_tabs, (std::vector<int32_t>{1}));
}

TEST_F(CommandBarServiceTest, StatusRowIsNotExecutable) {
  env_->Pair(2);
  env_->SetLease(Holder::kAgent, 2, TestTime(2000));
  const CommandBarSnapshot snapshot = ShowAndQuery("");
  const CommandBarItem& status = snapshot.items.back();
  ASSERT_EQ(status.kind, CommandBarItemKind::kStatus);

  const CommandBarService::ExecuteResult result =
      service_->Execute(snapshot.show_id, status.id);
  EXPECT_EQ(result.error, CommandBarErrorCode::kRowDisabled);
  EXPECT_EQ(result.disabled_reason, CommandBarDisabledReason::kAgentOwnsSpace);
  EXPECT_TRUE(service_->IsShowing());
}

// [P1] Decided by the user: an expired lease (SpaceInputGate's kLeaseStale) on
// a paired Space blocks the bar's human effects. The bar still opens, in an
// explained state; tab and Space switching stay available.
TEST_F(CommandBarServiceTest, ExpiredLeaseShowsAnExplainedBlockedState) {
  for (Holder holder : {Holder::kAgent, Holder::kHuman}) {
    SCOPED_TRACE(static_cast<int>(holder));
    env_->Pair(2);
    env_->SetLease(holder, 2, TestTime(500));  // Expired at now=1000.
    const CommandBarSnapshot snapshot = ShowAndQuery("");
    const CommandBarItem& last = snapshot.items.back();
    EXPECT_EQ(last.kind, CommandBarItemKind::kStatus);
    EXPECT_FALSE(last.enabled);
    EXPECT_EQ(last.disabled_reason, CommandBarDisabledReason::kLeaseExpired);
    EXPECT_EQ(DisabledReasonCode(last.disabled_reason), "LEASE_EXPIRED");
    EXPECT_FALSE(last.disabled_explanation.empty());

    // Not an agent lease to take over: the row is the disabled Take over row
    // with its own explanation.
    const CommandBarItem* takeover =
        FindKind(snapshot, CommandBarItemKind::kSpaceTakeover);
    ASSERT_NE(takeover, nullptr);
    EXPECT_FALSE(takeover->enabled);
    EXPECT_EQ(takeover->subtitle, "This Space's control lease expired");

    // Tab switching is parity with the sidebar and stays available.
    const CommandBarItem* docs = FindTitle(snapshot, "Docs");
    ASSERT_NE(docs, nullptr);
    EXPECT_TRUE(docs->enabled);

    // Status rows are never executable.
    EXPECT_EQ(service_->Execute(snapshot.show_id, last.id).error,
              CommandBarErrorCode::kRowDisabled);
    service_->Hide();
  }
}

TEST_F(CommandBarServiceTest, PairedSpaceWithNoLeaseIsFullyUsable) {
  env_->Pair(2);  // The state of a paired Space after a restart.
  const CommandBarSnapshot snapshot = ShowAndQuery("");
  EXPECT_EQ(FindKind(snapshot, CommandBarItemKind::kStatus), nullptr);
  EXPECT_NE(FindKind(snapshot, CommandBarItemKind::kOpenTab), nullptr);
}

TEST_F(CommandBarServiceTest, ReplacedRuntimeShowsAnExplainedState) {
  env_->Pair(2);
  env_->SetLease(Holder::kHuman, 1, TestTime(2000));  // Re-bound to 2.
  const CommandBarSnapshot snapshot = ShowAndQuery("");
  const CommandBarItem* status =
      FindKind(snapshot, CommandBarItemKind::kStatus);
  ASSERT_NE(status, nullptr);
  EXPECT_EQ(status->disabled_reason,
            CommandBarDisabledReason::kRuntimeReplaced);
  // Not an agent lease at the binding's generation: no Hand back either.
  EXPECT_EQ(FindKind(snapshot, CommandBarItemKind::kSpaceHandback), nullptr);
}

TEST_F(CommandBarServiceTest, NeverPairedSpaceHasNoControlOrStatusRows) {
  const CommandBarSnapshot snapshot = ShowAndQuery("");
  EXPECT_EQ(FindKind(snapshot, CommandBarItemKind::kStatus), nullptr);
  EXPECT_EQ(FindKind(snapshot, CommandBarItemKind::kSpaceTakeover), nullptr);
  EXPECT_EQ(FindKind(snapshot, CommandBarItemKind::kSpaceHandback), nullptr);
}

// ---------------------------------------- Execute: disabled placeholder rows

TEST_F(CommandBarServiceTest, TakeoverAndHandbackRowsHaveNoEffect) {
  for (Holder holder : {Holder::kAgent, Holder::kHuman}) {
    env_->Pair(2);
    env_->SetLease(holder, 2, TestTime(2000));
    const CommandBarSnapshot snapshot = ShowAndQuery("");
    const CommandBarItem* control = FindTitle(
        snapshot, holder == Holder::kAgent ? "Take over this Space"
                                           : "Hand back this Space");
    ASSERT_NE(control, nullptr);

    const CommandBarService::ExecuteResult result =
        service_->Execute(snapshot.show_id, control->id);
    EXPECT_EQ(result.error, CommandBarErrorCode::kRowDisabled);
    EXPECT_EQ(result.disabled_reason,
              CommandBarDisabledReason::kTakeoverUnavailable);
    EXPECT_TRUE(service_->IsShowing());
    service_->Hide();
  }
  EXPECT_TRUE(env_->activated_tabs.empty());
  EXPECT_TRUE(env_->activated_spaces.empty());
  EXPECT_EQ(env_->created_local_spaces, 0);
}

TEST_F(CommandBarServiceTest, SignInRowHasNoEffect) {
  const CommandBarSnapshot snapshot = ShowAndQuery("");
  const CommandBarItem* sign_in =
      FindKind(snapshot, CommandBarItemKind::kSignIn);
  ASSERT_NE(sign_in, nullptr);

  const CommandBarService::ExecuteResult result =
      service_->Execute(snapshot.show_id, sign_in->id);
  EXPECT_EQ(result.error, CommandBarErrorCode::kRowDisabled);
  EXPECT_EQ(result.disabled_reason,
            CommandBarDisabledReason::kSignInUnavailable);
  EXPECT_TRUE(service_->IsShowing());
}

// The rendered `enabled` flag is a hint, never an authorization: a row that
// was rendered disabled stays disabled even if the world changes so that the
// action would now be allowed.
TEST_F(CommandBarServiceTest, RowRenderedDisabledStaysDisabled) {
  env_->Pair(2);
  env_->SetLease(Holder::kAgent, 2, TestTime(2000));
  const CommandBarSnapshot snapshot = ShowAndQuery("");
  const CommandBarItem* takeover =
      FindKind(snapshot, CommandBarItemKind::kSpaceTakeover);
  ASSERT_NE(takeover, nullptr);
  env_->facts.lease.reset();  // The agent hands back after render.

  EXPECT_EQ(service_->Execute(snapshot.show_id, takeover->id).error,
            CommandBarErrorCode::kRowDisabled);
}

// ------------------------------------------------------------- Suggestions

class CommandBarSuggestionsServiceTest : public CommandBarServiceTest {
 protected:
  // Shows, runs `text`, delivers `results` and returns the latest snapshot.
  CommandBarSnapshot QueryWith(
      std::string_view text,
      std::vector<CommandBarSuggestion> results) {
    CommandBarSnapshot plain = ShowAndQuery(text);
    EXPECT_NE(env_->source, nullptr);
    env_->source->Deliver(std::move(results));
    return observer_.snapshots.back();
  }
};

TEST_F(CommandBarSuggestionsServiceTest, SourceLivesExactlyOneShow) {
  EXPECT_EQ(env_->sources_created, 0);
  ASSERT_TRUE(service_->Show());
  EXPECT_EQ(env_->sources_created, 1);
  EXPECT_EQ(env_->sources_destroyed, 0);
  service_->Hide();
  EXPECT_EQ(env_->sources_destroyed, 1) << "no controller outlives the bar";
  ASSERT_TRUE(service_->Show());
  EXPECT_EQ(env_->sources_created, 2) << "a reopen gets a fresh source";
}

TEST_F(CommandBarSuggestionsServiceTest, HostInitiatedCloseAlsoDropsTheSource) {
  ASSERT_TRUE(service_->Show());
  service_->NotifyHostClosed();
  EXPECT_EQ(env_->sources_destroyed, 1);
}

TEST_F(CommandBarSuggestionsServiceTest, EmptyQueryNeverStartsAutocomplete) {
  ShowAndQuery("");
  EXPECT_TRUE(env_->source->started_texts.empty()) << "no zero-suggest";
  ShowAndQuery("   ");
  EXPECT_TRUE(env_->source->started_texts.empty());
}

TEST_F(CommandBarSuggestionsServiceTest, TypedQueryStartsAutocomplete) {
  ShowAndQuery("exam");
  EXPECT_EQ(env_->source->started_texts, (std::vector<std::string>{"exam"}));
}

TEST_F(CommandBarSuggestionsServiceTest, SuggestionsRankAfterTabsAndActions) {
  env_->tabs.push_back(Tab(3, "Example tab", "https://tab.example/", 5));
  const CommandBarSnapshot with = QueryWith(
      "example",
      {MakeSuggestion("https://example.com/", "example.com", "Example Domain"),
       MakeSuggestion("https://www.google.com/search?q=example", "example",
                      "Google Search", /*is_search=*/true)});
  ASSERT_GE(with.items.size(), 3u);
  EXPECT_EQ(with.items[0].kind, CommandBarItemKind::kOpenTab);
  // The last rows are the suggestions, in autocomplete order.
  const size_t n = with.items.size();
  EXPECT_EQ(with.items[n - 2].kind, CommandBarItemKind::kSuggestionUrl);
  EXPECT_EQ(with.items[n - 2].title, "Example Domain");
  EXPECT_EQ(with.items[n - 2].url, "https://example.com/");
  EXPECT_EQ(with.items[n - 1].kind, CommandBarItemKind::kSuggestionSearch);
  EXPECT_EQ(with.items[n - 1].title, "example");
  EXPECT_TRUE(with.items[n - 1].url.empty())
      << "the search destination is never sent to the page";
}

TEST_F(CommandBarSuggestionsServiceTest, SynchronousCallbackInsideStartWorks) {
  ASSERT_TRUE(service_->Show());
  env_->source->sync_results = {
      MakeSuggestion("https://sync.example/", "sync.example")};
  ASSERT_TRUE(service_->Query(service_->show_id(), 1, "sync"));
  // First the plain snapshot, then the one carrying the suggestion.
  ASSERT_EQ(observer_.snapshots.size(), 2u);
  EXPECT_EQ(FindKind(observer_.snapshots[0], CommandBarItemKind::kSuggestionUrl),
            nullptr);
  EXPECT_NE(FindKind(observer_.snapshots[1], CommandBarItemKind::kSuggestionUrl),
            nullptr);
}

TEST_F(CommandBarSuggestionsServiceTest, OpeningASuggestionClosesThenNavigates) {
  const CommandBarSnapshot snapshot = QueryWith(
      "exam", {MakeSuggestion("https://example.com/", "example.com", "Example")});
  const CommandBarItem* row =
      FindKind(snapshot, CommandBarItemKind::kSuggestionUrl);
  ASSERT_NE(row, nullptr);
  ASSERT_TRUE(row->enabled);

  EXPECT_EQ(service_->Execute(snapshot.show_id, row->id).error,
            CommandBarErrorCode::kOk);
  ASSERT_EQ(env_->opened_urls.size(), 1u);
  EXPECT_EQ(env_->opened_urls[0].url, "https://example.com/");
  EXPECT_EQ(env_->opened_urls[0].transition, 1u)
      << "the match's transition reaches the navigation";
  EXPECT_FALSE(env_->host_showing_at_last_effect);
  EXPECT_FALSE(service_->IsShowing());
}

TEST_F(CommandBarSuggestionsServiceTest, SearchSuggestionOpensItsDestination) {
  const CommandBarSnapshot snapshot = QueryWith(
      "kittens",
      {MakeSuggestion("https://search.example/?q=kittens", "kittens", "Search",
                      /*is_search=*/true)});
  const CommandBarItem* row =
      FindKind(snapshot, CommandBarItemKind::kSuggestionSearch);
  ASSERT_NE(row, nullptr);
  EXPECT_EQ(service_->Execute(snapshot.show_id, row->id).error,
            CommandBarErrorCode::kOk);
  ASSERT_EQ(env_->opened_urls.size(), 1u);
  EXPECT_EQ(env_->opened_urls[0].url, "https://search.example/?q=kittens");
}

TEST_F(CommandBarSuggestionsServiceTest, UnsafeDestinationsNeverBecomeRows) {
  const CommandBarSnapshot snapshot = QueryWith(
      "x", {MakeSuggestion("javascript:alert(1)", "javascript:alert(1)"),
            MakeSuggestion("file:///etc/passwd", "file"),
            MakeSuggestion("data:text/html,hi", "data"),
            MakeSuggestion("view-source:https://example.com/", "vs"),
            MakeSuggestion("chrome://settings/", "settings"),
            MakeSuggestion("chrome-untrusted://x/", "untrusted"),
            MakeSuggestion("about:blank", "blank"),
            MakeSuggestion("https://user:pw@example.com/", "creds"),
            MakeSuggestion("", "empty")});
  EXPECT_EQ(FindKind(snapshot, CommandBarItemKind::kSuggestionUrl), nullptr);
  EXPECT_EQ(FindKind(snapshot, CommandBarItemKind::kSuggestionSearch), nullptr);
}

// The allowlist applies at render and again at execute. Rows are filtered when
// built, so the second check is only reachable by rewriting the recorded
// destination, which is what the test seam does.
TEST_F(CommandBarSuggestionsServiceTest, AnUnsafeDestinationIsRefusedAtExecute) {
  const CommandBarSnapshot snapshot =
      QueryWith("x", {MakeSuggestion("https://ok.example/", "ok", "Ok")});
  const CommandBarItem* row = FindTitle(snapshot, "Ok");
  ASSERT_NE(row, nullptr);
  ASSERT_TRUE(row->enabled);

  for (const char* unsafe :
       {"javascript:alert(1)", "file:///etc/passwd", "data:text/html,hi",
        "chrome://settings/", "https://user:pw@example.com/", ""}) {
    service_->OverrideTargetUrlForTesting(row->id, unsafe);
    const CommandBarService::ExecuteResult result =
        service_->Execute(snapshot.show_id, row->id);
    EXPECT_EQ(result.error, CommandBarErrorCode::kBlockedUrl) << unsafe;
    EXPECT_TRUE(env_->opened_urls.empty()) << unsafe << " was navigated to";
    EXPECT_TRUE(service_->IsShowing()) << "a refused row leaves the bar open";
  }

  // The same row with its real destination still opens.
  service_->OverrideTargetUrlForTesting(row->id, "https://ok.example/");
  EXPECT_EQ(service_->Execute(snapshot.show_id, row->id).error,
            CommandBarErrorCode::kOk);
  ASSERT_EQ(env_->opened_urls.size(), 1u);
  EXPECT_EQ(env_->opened_urls[0].url, "https://ok.example/");
}

// A typed chrome:// address opens that page, and only that page: the row is
// the autocomplete's what-you-typed match and its destination equals the text.
TEST_F(CommandBarSuggestionsServiceTest, TypedInternalPageOpensWhenItIsWhatWasTyped) {
  const CommandBarSnapshot snapshot = QueryWith(
      "chrome://settings",
      {MakeSuggestion("chrome://settings/", "chrome://settings"),
       MakeSuggestion("https://search.example/?q=chrome%3A%2F%2Fsettings",
                      "chrome://settings", "Search", /*is_search=*/true)});
  const CommandBarItem* row =
      FindKind(snapshot, CommandBarItemKind::kSuggestionUrl);
  ASSERT_NE(row, nullptr) << "the typed page is offered, not only a search";
  EXPECT_EQ(row->url, "chrome://settings/");
  ASSERT_TRUE(row->enabled);
  EXPECT_EQ(service_->Execute(snapshot.show_id, row->id).error,
            CommandBarErrorCode::kOk);
  ASSERT_EQ(env_->opened_urls.size(), 1u);
  EXPECT_EQ(env_->opened_urls[0].url, "chrome://settings/");
}

TEST_F(CommandBarSuggestionsServiceTest, TypedDangerousPagesAreNeverOffered) {
  for (const char* typed :
       {"chrome://crash", "chrome://kill", "chrome://hang", "chrome://gpucrash",
        "chrome://gpuhang", "chrome://inducebrowsercrashforrealz",
        "chrome://quit", "chrome://restart", "chrome://dino",
        "chrome://settings./", "chrome://user@settings/",
        "chrome://settings:80/", "chrome-untrusted://terminal/",
        "javascript:alert(1)", "view-source:https://example.com/",
        "file:///etc/passwd", "data:text/html,hi"}) {
    const GURL gurl(typed);
    const CommandBarSnapshot snapshot =
        QueryWith(typed, {MakeSuggestion(gurl.spec(), typed)});
    EXPECT_EQ(FindKind(snapshot, CommandBarItemKind::kSuggestionUrl), nullptr)
        << typed;
    EXPECT_TRUE(env_->opened_urls.empty()) << typed;
    service_->Hide();
  }
}

TEST_F(CommandBarSuggestionsServiceTest, ACompletionOfWhatWasTypedIsNotOffered) {
  // The Builtin provider completes "chrome://sett" to several pages; none of
  // them is what the person typed.
  const CommandBarSnapshot snapshot = QueryWith(
      "chrome://sett",
      {MakeSuggestion("chrome://settings/", "chrome://settings"),
       MakeSuggestion("chrome://settings/syncSetup", "chrome://settings/sync")});
  EXPECT_EQ(FindKind(snapshot, CommandBarItemKind::kSuggestionUrl), nullptr);
}

// The execute-time check does not trust the recorded flag or the recorded
// destination: the destination must be allowlisted AND equal the current query.
TEST_F(CommandBarSuggestionsServiceTest, AnInternalDestinationIsRefusedAtExecuteUnlessTyped) {
  const CommandBarSnapshot snapshot = QueryWith(
      "chrome://settings",
      {MakeSuggestion("chrome://settings/", "chrome://settings")});
  const CommandBarItem* row =
      FindKind(snapshot, CommandBarItemKind::kSuggestionUrl);
  ASSERT_NE(row, nullptr);

  // Rewritten to a page that was not typed (allowlisted or not).
  for (const char* other : {"chrome://crash/", "chrome://kill/",
                            "chrome://inducebrowsercrashforrealz/",
                            "chrome://history/", "chrome://settings/clearBrowserData",
                            "javascript:alert(1)", "file:///etc/passwd"}) {
    service_->OverrideTargetUrlForTesting(row->id, other);
    EXPECT_EQ(service_->Execute(snapshot.show_id, row->id).error,
              CommandBarErrorCode::kBlockedUrl)
        << other;
    EXPECT_TRUE(env_->opened_urls.empty()) << other << " was navigated to";
    EXPECT_TRUE(service_->IsShowing());
  }
  // The flag cleared: an internal page needs it.
  service_->OverrideTargetUrlForTesting(row->id, "chrome://settings/");
  service_->OverrideTargetTypedDestinationForTesting(row->id, false);
  EXPECT_EQ(service_->Execute(snapshot.show_id, row->id).error,
            CommandBarErrorCode::kBlockedUrl);
  EXPECT_TRUE(env_->opened_urls.empty());
}

TEST_F(CommandBarSuggestionsServiceTest, AWebRowCannotBeTurnedIntoAnInternalPage) {
  const CommandBarSnapshot snapshot =
      QueryWith("x", {MakeSuggestion("https://ok.example/", "ok", "Ok")});
  const CommandBarItem* row = FindTitle(snapshot, "Ok");
  ASSERT_NE(row, nullptr);
  // Even with the flag forced on, the query is "x", not the address.
  service_->OverrideTargetUrlForTesting(row->id, "chrome://settings/");
  service_->OverrideTargetTypedDestinationForTesting(row->id, true);
  EXPECT_EQ(service_->Execute(snapshot.show_id, row->id).error,
            CommandBarErrorCode::kBlockedUrl);
  EXPECT_TRUE(env_->opened_urls.empty());
}

// The navigation sink refuses on its own too.
TEST_F(CommandBarSuggestionsServiceTest, TheSinkRefusesInternalPagesUnlessTyped) {
  EXPECT_FALSE(env_->OpenUrlInNewTab("chrome://settings/", 1,
                                     /*typed_internal_page=*/false));
  EXPECT_FALSE(env_->OpenUrlInNewTab("chrome://crash/", 1,
                                     /*typed_internal_page=*/true));
  EXPECT_FALSE(env_->OpenUrlInNewTab("javascript:alert(1)", 1, true));
  EXPECT_TRUE(env_->opened_urls.empty());
  EXPECT_TRUE(env_->OpenUrlInNewTab("chrome://settings/", 1,
                                    /*typed_internal_page=*/true));
  EXPECT_TRUE(env_->OpenUrlInNewTab("https://example.com/", 1,
                                    /*typed_internal_page=*/false));
}

TEST_F(CommandBarSuggestionsServiceTest, PostAndKeywordMatchesAreDropped) {
  CommandBarSuggestion post = MakeSuggestion("https://post.example/", "post");
  post.has_post_content = true;
  CommandBarSuggestion keyword =
      MakeSuggestion("https://keyword.example/", "keyword");
  keyword.from_keyword = true;
  const CommandBarSnapshot snapshot = QueryWith(
      "x", {post, keyword, MakeSuggestion("https://ok.example/", "ok")});
  EXPECT_EQ(FindTitle(snapshot, "post"), nullptr);
  EXPECT_EQ(FindTitle(snapshot, "keyword"), nullptr);
  EXPECT_NE(FindTitle(snapshot, "ok"), nullptr);
}

TEST_F(CommandBarSuggestionsServiceTest, OpenTabAndRepeatedUrlsAreDeduplicated) {
  const CommandBarSnapshot snapshot = QueryWith(
      "docs",
      {MakeSuggestion("https://docs.example/", "docs.example", "Docs again"),
       MakeSuggestion("https://other.example/", "other.example", "Other"),
       MakeSuggestion("https://other.example/", "other.example", "Other 2")});
  EXPECT_EQ(FindTitle(snapshot, "Docs again"), nullptr)
      << "the open tab already has a row";
  EXPECT_NE(FindTitle(snapshot, "Other"), nullptr);
  EXPECT_EQ(FindTitle(snapshot, "Other 2"), nullptr);
}

TEST_F(CommandBarSuggestionsServiceTest, SuggestionRowsAreCapped) {
  std::vector<CommandBarSuggestion> many;
  for (int i = 0; i < 20; ++i) {
    many.push_back(MakeSuggestion("https://site" + std::to_string(i) + ".example/",
                                  "site" + std::to_string(i)));
  }
  const CommandBarSnapshot snapshot = QueryWith("site", std::move(many));
  size_t count = 0;
  for (const CommandBarItem& item : snapshot.items) {
    count += item.kind == CommandBarItemKind::kSuggestionUrl;
  }
  EXPECT_EQ(count, 6u);
}

// A late result for a superseded query must never repopulate the list or
// become executable.
TEST_F(CommandBarSuggestionsServiceTest, LateResultForOldQueryIsDropped) {
  ASSERT_TRUE(service_->Show());
  const uint64_t show_id = service_->show_id();
  ASSERT_TRUE(service_->Query(show_id, 1, "ex"));
  ASSERT_TRUE(service_->Query(show_id, 2, "exa"));
  const size_t published = observer_.snapshots.size();

  env_->source->DeliverFor(
      "ex", {MakeSuggestion("https://stale.example/", "stale", "Stale")});
  EXPECT_EQ(observer_.snapshots.size(), published) << "nothing republished";

  env_->source->DeliverFor(
      "exa", {MakeSuggestion("https://fresh.example/", "fresh", "Fresh")});
  EXPECT_EQ(observer_.snapshots.size(), published + 1);
  EXPECT_EQ(FindTitle(observer_.snapshots.back(), "Stale"), nullptr);
  EXPECT_NE(FindTitle(observer_.snapshots.back(), "Fresh"), nullptr);
}

// The two tests below replay a callback the way a real late autocomplete
// result would arrive: the source of a finished show is gone, but a task that
// was already posted still holds its callback.
TEST_F(CommandBarSuggestionsServiceTest, ResultAfterTheBarClosedIsDropped) {
  ASSERT_TRUE(service_->Show());
  ASSERT_TRUE(service_->Query(service_->show_id(), 1, "ex"));
  ASSERT_NE(env_->source, nullptr);
  const FakeCommandBarSuggestionSource::ResultsCallback late =
      env_->last_suggestion_callback;
  ASSERT_FALSE(late.is_null());
  service_->Hide();
  const size_t published = observer_.snapshots.size();
  EXPECT_EQ(env_->source, nullptr) << "source destroyed with the show";

  late.Run({MakeSuggestion("https://late.example/", "late", "Late")});
  EXPECT_EQ(observer_.snapshots.size(), published)
      << "a result for a closed bar published rows";
}

TEST_F(CommandBarSuggestionsServiceTest, ResultFromAnEarlierShowIsDropped) {
  ASSERT_TRUE(service_->Show());
  ASSERT_TRUE(service_->Query(service_->show_id(), 1, "ex"));
  const FakeCommandBarSuggestionSource::ResultsCallback old_show =
      env_->last_suggestion_callback;
  ASSERT_FALSE(old_show.is_null());
  service_->Hide();
  ASSERT_TRUE(service_->Show());
  // The new show reaches the same query id as the old one, so only the show id
  // tells the two apart.
  ASSERT_TRUE(service_->Query(service_->show_id(), 1, "ex"));
  const size_t published = observer_.snapshots.size();

  old_show.Run({MakeSuggestion("https://old.example/", "old", "Old show")});
  EXPECT_EQ(observer_.snapshots.size(), published)
      << "an earlier show's result republished rows";
  EXPECT_EQ(FindTitle(observer_.snapshots.back(), "Old show"), nullptr);

  // The new show's own source still works.
  env_->source->Deliver({MakeSuggestion("https://ok.example/", "ok")});
  EXPECT_EQ(observer_.snapshots.size(), published + 1);
}

// Late suggestions rebuild the list; a token the page already holds for a row
// that still exists keeps working, so Enter during the update is not lost.
TEST_F(CommandBarSuggestionsServiceTest, RefreshKeepsTokensOfSurvivingRows) {
  ASSERT_TRUE(service_->Show());
  ASSERT_TRUE(service_->Query(service_->show_id(), 1, "docs"));
  const CommandBarItem* docs = FindTitle(observer_.snapshots.back(), "Docs");
  ASSERT_NE(docs, nullptr);
  const std::string docs_id = docs->id;
  const uint64_t show_id = service_->show_id();

  env_->source->Deliver({MakeSuggestion("https://x.example/", "x", "X")});
  const CommandBarItem* refreshed = FindTitle(observer_.snapshots.back(), "Docs");
  ASSERT_NE(refreshed, nullptr);
  EXPECT_EQ(refreshed->id, docs_id);
  EXPECT_EQ(service_->Execute(show_id, docs_id).error, CommandBarErrorCode::kOk);
  EXPECT_EQ(env_->activated_tabs, (std::vector<int32_t>{1}));
}

TEST_F(CommandBarSuggestionsServiceTest, NewQueryAlwaysGetsFreshTokens) {
  ASSERT_TRUE(service_->Show());
  ASSERT_TRUE(service_->Query(service_->show_id(), 1, "docs"));
  const std::string old_id = FindTitle(observer_.snapshots.back(), "Docs")->id;
  ASSERT_TRUE(service_->Query(service_->show_id(), 2, "docs"));
  EXPECT_NE(FindTitle(observer_.snapshots.back(), "Docs")->id, old_id);
  EXPECT_EQ(service_->Execute(service_->show_id(), old_id).error,
            CommandBarErrorCode::kInvalidItem);
}

TEST_F(CommandBarSuggestionsServiceTest, UnavailableSuggestionsLeaveOtherRowsAlone) {
  env_->suggestions_available = false;
  const CommandBarSnapshot snapshot = ShowAndQuery("docs");
  EXPECT_EQ(env_->source, nullptr);
  EXPECT_NE(FindTitle(snapshot, "Docs"), nullptr);
}

// [P1] Rejection paths for the human effect.
TEST_F(CommandBarSuggestionsServiceTest, AgentOwnedSpaceDisablesSuggestions) {
  env_->Pair(2);
  env_->SetLease(Holder::kAgent, 2, TestTime(2000));
  const CommandBarSnapshot snapshot = QueryWith(
      "ex", {MakeSuggestion("https://example.com/", "example.com", "Example")});
  const CommandBarItem* row =
      FindKind(snapshot, CommandBarItemKind::kSuggestionUrl);
  ASSERT_NE(row, nullptr);
  EXPECT_FALSE(row->enabled);
  EXPECT_EQ(row->disabled_reason, CommandBarDisabledReason::kAgentOwnsSpace);
  EXPECT_FALSE(row->disabled_explanation.empty());

  const CommandBarService::ExecuteResult result =
      service_->Execute(snapshot.show_id, row->id);
  EXPECT_EQ(result.error, CommandBarErrorCode::kRowDisabled);
  EXPECT_EQ(result.disabled_reason, CommandBarDisabledReason::kAgentOwnsSpace);
  EXPECT_TRUE(env_->opened_urls.empty());
  EXPECT_TRUE(service_->IsShowing());
}

TEST_F(CommandBarSuggestionsServiceTest, StaleRuntimeGenerationDisablesSuggestions) {
  env_->Pair(2);
  env_->SetLease(Holder::kHuman, 1, TestTime(2000));
  const CommandBarSnapshot snapshot = QueryWith(
      "ex", {MakeSuggestion("https://example.com/", "example.com")});
  const CommandBarItem* row =
      FindKind(snapshot, CommandBarItemKind::kSuggestionUrl);
  ASSERT_NE(row, nullptr);
  EXPECT_EQ(row->disabled_reason, CommandBarDisabledReason::kRuntimeReplaced);
  EXPECT_EQ(service_->Execute(snapshot.show_id, row->id).error,
            CommandBarErrorCode::kRowDisabled);
  EXPECT_TRUE(env_->opened_urls.empty());
}

// [P1] Decided by the user: a lapsed lease on a paired Space blocks the
// human effect, at render and at Enter.
TEST_F(CommandBarSuggestionsServiceTest, ExpiredLeaseDisablesSuggestions) {
  env_->Pair(2);
  env_->SetLease(Holder::kHuman, 2, TestTime(500));  // Expired at now=1000.
  const CommandBarSnapshot snapshot = QueryWith(
      "ex", {MakeSuggestion("https://example.com/", "example.com")});
  const CommandBarItem* row =
      FindKind(snapshot, CommandBarItemKind::kSuggestionUrl);
  ASSERT_NE(row, nullptr);
  EXPECT_FALSE(row->enabled);
  EXPECT_EQ(row->disabled_reason, CommandBarDisabledReason::kLeaseExpired);
  EXPECT_FALSE(row->disabled_explanation.empty());

  const CommandBarService::ExecuteResult result =
      service_->Execute(snapshot.show_id, row->id);
  EXPECT_EQ(result.error, CommandBarErrorCode::kRowDisabled);
  EXPECT_EQ(result.disabled_reason, CommandBarDisabledReason::kLeaseExpired);
  EXPECT_TRUE(env_->opened_urls.empty());
  EXPECT_TRUE(service_->IsShowing());
}

// The lease lapses between render and Enter: the row was rendered enabled, but
// the effect re-evaluates policy on fresh facts and refuses.
TEST_F(CommandBarSuggestionsServiceTest, LeaseLapsingBetweenRenderAndEnterRejects) {
  env_->Pair(2);
  env_->SetLease(Holder::kHuman, 2, TestTime(1500));  // Live at now=1000.
  const CommandBarSnapshot snapshot = QueryWith(
      "ex", {MakeSuggestion("https://example.com/", "example.com")});
  const CommandBarItem* row =
      FindKind(snapshot, CommandBarItemKind::kSuggestionUrl);
  ASSERT_NE(row, nullptr);
  ASSERT_TRUE(row->enabled);
  env_->facts.now = TestTime(1500);  // The lease expires exactly now.

  const CommandBarService::ExecuteResult result =
      service_->Execute(snapshot.show_id, row->id);
  EXPECT_EQ(result.error, CommandBarErrorCode::kRowDisabled);
  EXPECT_EQ(result.disabled_reason, CommandBarDisabledReason::kLeaseExpired);
  EXPECT_TRUE(env_->opened_urls.empty());
}

TEST_F(CommandBarSuggestionsServiceTest, PairedSpaceWithoutLeaseOpensSuggestions) {
  env_->Pair(2);  // The restart scenario: binding, no lease.
  const CommandBarSnapshot snapshot = QueryWith(
      "ex", {MakeSuggestion("https://example.com/", "example.com")});
  const CommandBarItem* row =
      FindKind(snapshot, CommandBarItemKind::kSuggestionUrl);
  ASSERT_NE(row, nullptr);
  EXPECT_TRUE(row->enabled);
  EXPECT_EQ(service_->Execute(snapshot.show_id, row->id).error,
            CommandBarErrorCode::kOk);
  EXPECT_EQ(env_->opened_urls.size(), 1u);
}

// The lease flips to an agent between render and Enter: the row was rendered
// enabled, but the effect re-evaluates policy on fresh facts.
TEST_F(CommandBarSuggestionsServiceTest, LeaseFlipBetweenRenderAndEnterRejects) {
  env_->Pair(2);
  const CommandBarSnapshot snapshot = QueryWith(
      "ex", {MakeSuggestion("https://example.com/", "example.com")});
  const CommandBarItem* row =
      FindKind(snapshot, CommandBarItemKind::kSuggestionUrl);
  ASSERT_NE(row, nullptr);
  ASSERT_TRUE(row->enabled);
  env_->SetLease(Holder::kAgent, 2, TestTime(2000));

  const CommandBarService::ExecuteResult result =
      service_->Execute(snapshot.show_id, row->id);
  EXPECT_EQ(result.error, CommandBarErrorCode::kRowDisabled);
  EXPECT_EQ(result.disabled_reason, CommandBarDisabledReason::kAgentOwnsSpace);
  EXPECT_TRUE(env_->opened_urls.empty());
  EXPECT_TRUE(service_->IsShowing());
}

TEST_F(CommandBarSuggestionsServiceTest, WindowGoneBeforeEnterOpensNothing) {
  const CommandBarSnapshot snapshot = QueryWith(
      "ex", {MakeSuggestion("https://example.com/", "example.com")});
  const CommandBarItem* row =
      FindKind(snapshot, CommandBarItemKind::kSuggestionUrl);
  ASSERT_NE(row, nullptr);
  env_->current_space = std::nullopt;

  EXPECT_EQ(service_->Execute(snapshot.show_id, row->id).error,
            CommandBarErrorCode::kWindowGone);
  EXPECT_TRUE(env_->opened_urls.empty());
}

TEST_F(CommandBarSuggestionsServiceTest, WindowMovedToAnotherSpaceOpensNothing) {
  const CommandBarSnapshot snapshot = QueryWith(
      "ex", {MakeSuggestion("https://example.com/", "example.com")});
  const CommandBarItem* row =
      FindKind(snapshot, CommandBarItemKind::kSuggestionUrl);
  ASSERT_NE(row, nullptr);
  env_->current_space = "space-b";

  EXPECT_EQ(service_->Execute(snapshot.show_id, row->id).error,
            CommandBarErrorCode::kWindowGone);
  EXPECT_TRUE(env_->opened_urls.empty());
}

TEST_F(CommandBarSuggestionsServiceTest, FailedNavigationIsReported) {
  const CommandBarSnapshot snapshot = QueryWith(
      "ex", {MakeSuggestion("https://example.com/", "example.com")});
  const CommandBarItem* row =
      FindKind(snapshot, CommandBarItemKind::kSuggestionUrl);
  ASSERT_NE(row, nullptr);
  env_->open_url_succeeds = false;
  EXPECT_EQ(service_->Execute(snapshot.show_id, row->id).error,
            CommandBarErrorCode::kWindowGone);
}

TEST_F(CommandBarSuggestionsServiceTest, ForgedTokenCannotOpenAnUrl) {
  QueryWith("ex", {MakeSuggestion("https://example.com/", "example.com")});
  EXPECT_EQ(service_->Execute(service_->show_id(), "https://evil.example/").error,
            CommandBarErrorCode::kInvalidItem);
  EXPECT_TRUE(env_->opened_urls.empty());
}


}  // namespace cloud_chrome::command_bar
