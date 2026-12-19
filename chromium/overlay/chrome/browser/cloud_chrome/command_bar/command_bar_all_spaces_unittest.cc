// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Service-level tests for the explicit "All Spaces" toggle: off by default on
// every open, other Spaces' tabs only after the toggle, activation through
// ActivateSpace plus in-place tab selection, and no way to move a tab between
// Spaces. Pure model tests against fakes: they are not native acceptance (see
// command_bar_browsertest.cc for the real-window counterparts).

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_item.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_service.h"
#include "chrome/browser/cloud_chrome/command_bar/fake_command_bar_environment.h"
#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::command_bar {

namespace {

using Holder = spaces::SpaceControlLeaseRegistry::Holder;

CommandBarEnvironment::OpenTab OwnTab(int32_t id,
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

std::vector<const CommandBarItem*> OtherSpaceRows(
    const CommandBarSnapshot& snapshot) {
  std::vector<const CommandBarItem*> rows;
  for (const CommandBarItem& item : snapshot.items) {
    if (item.kind == CommandBarItemKind::kOtherSpaceTab) {
      rows.push_back(&item);
    }
  }
  return rows;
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

const CommandBarItem* FindOtherSpaceRow(const CommandBarSnapshot& snapshot,
                                        std::string_view title) {
  for (const CommandBarItem* row : OtherSpaceRows(snapshot)) {
    if (row->title == title) {
      return row;
    }
  }
  return nullptr;
}

// True when any field a row carries mentions `needle`.
bool SnapshotMentions(const CommandBarSnapshot& snapshot,
                      std::string_view needle) {
  for (const CommandBarItem& item : snapshot.items) {
    for (const std::string* text :
         {&item.title, &item.subtitle, &item.url, &item.space_label,
          &item.disabled_explanation}) {
      if (text->find(needle) != std::string::npos) {
        return true;
      }
    }
  }
  return false;
}

class AllSpacesTest : public testing::Test {
 protected:
  AllSpacesTest() {
    auto environment = std::make_unique<FakeCommandBarEnvironment>(&host_);
    env_ = environment.get();
    env_->tabs = {OwnTab(1, "Docs", "https://docs.example/", 10),
                  OwnTab(2, "Mail", "https://mail.example/", 20)};
    env_->spaces = {{"space-a", "Work"},
                    {"space-b", "Personal"},
                    {"space-c", "Research"}};
    env_->other_space_tabs = {
        OtherTab("space-b", "Personal", 101, "Budget",
                 "https://budget.example/", 30),
        OtherTab("space-c", "Research", 201, "Roadmap",
                 "https://roadmap.example/", 40)};
    service_ = std::make_unique<CommandBarService>(std::move(environment));
    service_->SetHost(&host_);
    service_->AddObserver(&observer_);
  }

  ~AllSpacesTest() override { service_->RemoveObserver(&observer_); }

  const CommandBarSnapshot& Query(std::string_view text = "") {
    EXPECT_TRUE(service_->Query(service_->show_id(), ++query_id_, text));
    EXPECT_FALSE(observer_.snapshots.empty());
    return observer_.snapshots.back();
  }

  // Shows the bar, runs `text`, flips the toggle on and returns the snapshot
  // the toggle republished.
  const CommandBarSnapshot& ShowWithAllSpaces(std::string_view text = "") {
    EXPECT_TRUE(service_->Show());
    Query(text);
    EXPECT_EQ(service_->SetScope(service_->show_id(),
                                 CommandBarScope::kAllSpaces),
              CommandBarErrorCode::kOk);
    return observer_.snapshots.back();
  }

  // Nothing was activated, created or opened.
  void ExpectNoEffects() {
    EXPECT_TRUE(env_->activated_spaces.empty());
    EXPECT_TRUE(env_->activated_tabs.empty());
    EXPECT_TRUE(env_->activated_other_space_tabs.empty());
    EXPECT_EQ(env_->created_local_spaces, 0);
    EXPECT_TRUE(env_->opened_urls.empty());
  }

  FakeCommandBarHost host_;
  RecordingObserver observer_;
  std::unique_ptr<CommandBarService> service_;
  raw_ptr<FakeCommandBarEnvironment> env_ = nullptr;
  uint64_t query_id_ = 0;
};

}  // namespace

// ----------------------------------------------------------------- Default

TEST_F(AllSpacesTest, DefaultsToOffAndProducesNoOtherSpaceRows) {
  ASSERT_TRUE(service_->Show());
  EXPECT_EQ(service_->scope(), CommandBarScope::kCurrentSpace);
  for (std::string_view text : {"", "budget", "roadmap", "personal"}) {
    SCOPED_TRACE(std::string(text));
    const CommandBarSnapshot& snapshot = Query(text);
    EXPECT_EQ(snapshot.scope, CommandBarScope::kCurrentSpace);
    EXPECT_TRUE(OtherSpaceRows(snapshot).empty());
    EXPECT_FALSE(SnapshotMentions(snapshot, "Budget"));
    EXPECT_FALSE(SnapshotMentions(snapshot, "roadmap.example"));
  }
  // Other Spaces' tabs were not even loaded.
  EXPECT_EQ(env_->list_other_space_tabs_calls, 0);
  ExpectNoEffects();
}

TEST_F(AllSpacesTest, OffAgainOnEveryOpenAndNothingIsRemembered) {
  const CommandBarSnapshot& on = ShowWithAllSpaces();
  EXPECT_EQ(OtherSpaceRows(on).size(), 2u);

  // Closed by selection-free dismissal (Esc / blur path).
  service_->NotifyHostClosed();
  EXPECT_EQ(observer_.reset_count, 1);
  EXPECT_EQ(service_->scope(), CommandBarScope::kCurrentSpace);

  query_id_ = 0;
  ASSERT_TRUE(service_->Show());
  EXPECT_EQ(service_->scope(), CommandBarScope::kCurrentSpace);
  const int calls_before = env_->list_other_space_tabs_calls;
  const CommandBarSnapshot& reopened = Query();
  EXPECT_EQ(reopened.scope, CommandBarScope::kCurrentSpace);
  EXPECT_TRUE(OtherSpaceRows(reopened).empty());
  EXPECT_EQ(env_->list_other_space_tabs_calls, calls_before);

  // Same after an explicit Hide().
  ASSERT_EQ(service_->SetScope(service_->show_id(),
                               CommandBarScope::kAllSpaces),
            CommandBarErrorCode::kOk);
  service_->Hide();
  query_id_ = 0;
  ASSERT_TRUE(service_->Show());
  EXPECT_EQ(service_->scope(), CommandBarScope::kCurrentSpace);
  EXPECT_TRUE(OtherSpaceRows(Query()).empty());
}

// ---------------------------------------------------------------- Toggle on

TEST_F(AllSpacesTest, ToggleOnListsOtherSpacesTabsLabelledWithTheSpaceName) {
  const CommandBarSnapshot& snapshot = ShowWithAllSpaces();
  EXPECT_EQ(service_->scope(), CommandBarScope::kAllSpaces);
  EXPECT_EQ(snapshot.scope, CommandBarScope::kAllSpaces);
  EXPECT_EQ(snapshot.query_id, query_id_) << "same query, republished";

  const CommandBarItem* budget = FindOtherSpaceRow(snapshot, "Budget");
  const CommandBarItem* roadmap = FindOtherSpaceRow(snapshot, "Roadmap");
  ASSERT_NE(budget, nullptr);
  ASSERT_NE(roadmap, nullptr);
  EXPECT_EQ(budget->space_label, "Personal");
  EXPECT_EQ(roadmap->space_label, "Research");
  EXPECT_EQ(budget->subtitle, "https://budget.example/");
  EXPECT_TRUE(budget->enabled);
  EXPECT_TRUE(budget->url.empty()) << "no favicon lookup for other Spaces";
  EXPECT_EQ(budget->location, CommandBarLocation::kLocal);

  // The current Space's own tabs are still listed first, and unlabelled.
  ASSERT_GE(snapshot.items.size(), 4u);
  EXPECT_EQ(snapshot.items[0].kind, CommandBarItemKind::kOpenTab);
  EXPECT_TRUE(snapshot.items[0].space_label.empty());
  EXPECT_EQ(snapshot.items[1].kind, CommandBarItemKind::kOpenTab);
  EXPECT_EQ(snapshot.items[2].kind, CommandBarItemKind::kOtherSpaceTab);
  ExpectNoEffects();
}

TEST_F(AllSpacesTest, ToggleBeforeTheFirstQueryAppliesToTheFirstQuery) {
  ASSERT_TRUE(service_->Show());
  EXPECT_EQ(service_->SetScope(service_->show_id(),
                               CommandBarScope::kAllSpaces),
            CommandBarErrorCode::kOk);
  EXPECT_TRUE(observer_.snapshots.empty()) << "nothing to republish yet";
  EXPECT_EQ(OtherSpaceRows(Query()).size(), 2u);
}

TEST_F(AllSpacesTest, QueryFiltersOtherSpacesRowsByTitleUrlAndSpaceName) {
  ShowWithAllSpaces();
  EXPECT_EQ(OtherSpaceRows(Query("road")).size(), 1u);
  EXPECT_EQ(OtherSpaceRows(Query("budget.example")).size(), 1u);
  const CommandBarSnapshot& by_space = Query("personal");
  ASSERT_EQ(OtherSpaceRows(by_space).size(), 1u);
  EXPECT_EQ(OtherSpaceRows(by_space)[0]->title, "Budget");
  EXPECT_TRUE(OtherSpaceRows(Query("zzz")).empty());
}

TEST_F(AllSpacesTest, ToggleOffRemovesRowsAndInvalidatesTheirTokens) {
  const CommandBarSnapshot on = ShowWithAllSpaces();
  const std::string budget_token = FindOtherSpaceRow(on, "Budget")->id;

  EXPECT_EQ(service_->SetScope(service_->show_id(),
                               CommandBarScope::kCurrentSpace),
            CommandBarErrorCode::kOk);
  EXPECT_EQ(service_->scope(), CommandBarScope::kCurrentSpace);
  const CommandBarSnapshot& off = observer_.snapshots.back();
  EXPECT_EQ(off.scope, CommandBarScope::kCurrentSpace);
  EXPECT_TRUE(OtherSpaceRows(off).empty());
  EXPECT_FALSE(SnapshotMentions(off, "Budget"));

  // The token of a row that is no longer offered resolves to nothing.
  EXPECT_EQ(service_->Execute(service_->show_id(), budget_token).error,
            CommandBarErrorCode::kInvalidItem);
  ExpectNoEffects();
}

TEST_F(AllSpacesTest, RepeatingTheCurrentScopeChangesNothing) {
  ShowWithAllSpaces();
  const size_t published = observer_.snapshots.size();
  EXPECT_EQ(service_->SetScope(service_->show_id(),
                               CommandBarScope::kAllSpaces),
            CommandBarErrorCode::kOk);
  EXPECT_EQ(observer_.snapshots.size(), published);
}

// -------------------------------------------------------------- Rejections

TEST_F(AllSpacesTest, ToggleFromStaleOrAbsentShowIsRejected) {
  EXPECT_EQ(service_->SetScope(service_->show_id(),
                               CommandBarScope::kAllSpaces),
            CommandBarErrorCode::kScopeUnavailable)
      << "bar is not showing";
  ASSERT_TRUE(service_->Show());
  const uint64_t show_id = service_->show_id();
  EXPECT_EQ(service_->SetScope(show_id + 1, CommandBarScope::kAllSpaces),
            CommandBarErrorCode::kScopeUnavailable);
  EXPECT_EQ(service_->SetScope(show_id - 1, CommandBarScope::kAllSpaces),
            CommandBarErrorCode::kScopeUnavailable);
  EXPECT_EQ(service_->scope(), CommandBarScope::kCurrentSpace);

  // A toggle request from a finished show cannot raise the next show's scope.
  service_->Hide();
  ASSERT_TRUE(service_->Show());
  EXPECT_EQ(service_->SetScope(show_id, CommandBarScope::kAllSpaces),
            CommandBarErrorCode::kScopeUnavailable);
  EXPECT_EQ(service_->scope(), CommandBarScope::kCurrentSpace);
  EXPECT_TRUE(OtherSpaceRows(Query()).empty());
}

TEST_F(AllSpacesTest, ToggleIsRefusedWhenTheEnvironmentForbidsIt) {
  // Stands in for an off-the-record window (which never gets a bar at all).
  env_->can_list_all_spaces = false;
  ASSERT_TRUE(service_->Show());
  EXPECT_EQ(service_->SetScope(service_->show_id(),
                               CommandBarScope::kAllSpaces),
            CommandBarErrorCode::kScopeUnavailable);
  EXPECT_EQ(service_->scope(), CommandBarScope::kCurrentSpace);
  EXPECT_TRUE(OtherSpaceRows(Query()).empty());
  EXPECT_EQ(env_->list_other_space_tabs_calls, 0);
}

TEST_F(AllSpacesTest, ToggleOnAWindowThatLeftItsSpaceIsRefused) {
  ASSERT_TRUE(service_->Show());
  env_->current_space = std::nullopt;
  EXPECT_EQ(service_->SetScope(service_->show_id(),
                               CommandBarScope::kAllSpaces),
            CommandBarErrorCode::kWindowGone);
  EXPECT_EQ(service_->scope(), CommandBarScope::kCurrentSpace);
}

// -------------------------------------------------------------- Activation

TEST_F(AllSpacesTest, SelectingAnotherSpacesTabActivatesTheSpaceThenTheTab) {
  const CommandBarSnapshot snapshot = ShowWithAllSpaces();
  const CommandBarItem* budget = FindOtherSpaceRow(snapshot, "Budget");
  ASSERT_NE(budget, nullptr);

  const CommandBarService::ExecuteResult result =
      service_->Execute(snapshot.show_id, budget->id);
  EXPECT_EQ(result.error, CommandBarErrorCode::kOk);

  // SpaceBrowserService::ActivateSpace for the target, then the tab in that
  // Space's own window, in that order, and nothing else.
  ASSERT_EQ(env_->activated_spaces.size(), 1u);
  EXPECT_EQ(env_->activated_spaces[0], "space-b");
  ASSERT_EQ(env_->activated_other_space_tabs.size(), 1u);
  EXPECT_EQ(env_->activated_other_space_tabs[0].space_id, "space-b");
  EXPECT_EQ(env_->activated_other_space_tabs[0].tab_id, 101);
  EXPECT_TRUE(env_->activated_tabs.empty()) << "not a current-Space switch";
  EXPECT_EQ(env_->created_local_spaces, 0);
  EXPECT_TRUE(env_->opened_urls.empty());

  // Explicit selection closes the bar first, then activates; the toggle does
  // not survive the selection.
  EXPECT_FALSE(env_->host_showing_at_last_effect);
  EXPECT_FALSE(service_->IsShowing());
  EXPECT_EQ(service_->scope(), CommandBarScope::kCurrentSpace);
  EXPECT_EQ(observer_.reset_count, 1);
}

TEST_F(AllSpacesTest, ASpentTokenCannotActivateTwice) {
  const CommandBarSnapshot snapshot = ShowWithAllSpaces();
  const std::string token = FindOtherSpaceRow(snapshot, "Budget")->id;
  ASSERT_EQ(service_->Execute(snapshot.show_id, token).error,
            CommandBarErrorCode::kOk);
  EXPECT_EQ(service_->Execute(snapshot.show_id, token).error,
            CommandBarErrorCode::kInvalidItem);
  EXPECT_EQ(env_->activated_other_space_tabs.size(), 1u);
}

TEST_F(AllSpacesTest, ThePageCannotNameATargetOnlyTokensResolve) {
  const CommandBarSnapshot snapshot = ShowWithAllSpaces();
  // Ids and handles the page could guess are not tokens.
  for (std::string_view forged :
       {"space-b", "101", "space-b:101", "space-b|101", ""}) {
    SCOPED_TRACE(std::string(forged));
    EXPECT_EQ(service_->Execute(snapshot.show_id, forged).error,
              CommandBarErrorCode::kInvalidItem);
  }
  ExpectNoEffects();
}

TEST_F(AllSpacesTest, TokenIsUnusableAfterTheScopeChanged) {
  const CommandBarSnapshot on = ShowWithAllSpaces();
  const std::string stale = FindOtherSpaceRow(on, "Budget")->id;
  // Force the token table to still hold the row while the scope is current,
  // the state a racing change could produce; execute-time checks refuse it.
  service_->SetScopeForTesting(CommandBarScope::kCurrentSpace);
  EXPECT_EQ(service_->Execute(on.show_id, stale).error,
            CommandBarErrorCode::kInvalidItem);
  ExpectNoEffects();
  EXPECT_TRUE(service_->IsShowing());
}

TEST_F(AllSpacesTest, TabClosedBetweenRenderAndEnterIsATargetGone) {
  const CommandBarSnapshot snapshot = ShowWithAllSpaces();
  const std::string token = FindOtherSpaceRow(snapshot, "Budget")->id;
  std::erase_if(env_->other_space_tabs,
                [](const auto& tab) { return tab.tab_id == 101; });

  EXPECT_EQ(service_->Execute(snapshot.show_id, token).error,
            CommandBarErrorCode::kTargetGone);
  ExpectNoEffects();
  // The bar stays up and the list refreshed without the dead row.
  EXPECT_TRUE(service_->IsShowing());
  EXPECT_EQ(FindOtherSpaceRow(observer_.snapshots.back(), "Budget"), nullptr);
  EXPECT_NE(FindOtherSpaceRow(observer_.snapshots.back(), "Roadmap"), nullptr);
}

TEST_F(AllSpacesTest, SpaceRemovedBetweenRenderAndEnterIsATargetGone) {
  const CommandBarSnapshot snapshot = ShowWithAllSpaces();
  const std::string token = FindOtherSpaceRow(snapshot, "Budget")->id;
  env_->RemoveSpace("space-b");

  EXPECT_EQ(service_->Execute(snapshot.show_id, token).error,
            CommandBarErrorCode::kTargetGone);
  ExpectNoEffects();
  EXPECT_TRUE(service_->IsShowing());
}

TEST_F(AllSpacesTest, ActivationFailureAfterTheBarClosedIsATargetGone) {
  const CommandBarSnapshot snapshot = ShowWithAllSpaces();
  const std::string token = FindOtherSpaceRow(snapshot, "Budget")->id;
  env_->activate_other_space_tab_succeeds = false;

  EXPECT_EQ(service_->Execute(snapshot.show_id, token).error,
            CommandBarErrorCode::kTargetGone);
  EXPECT_TRUE(env_->activated_other_space_tabs.empty());
  EXPECT_FALSE(service_->IsShowing());
}

TEST_F(AllSpacesTest, BarWindowUnregisteredBetweenRenderAndEnterIsWindowGone) {
  const CommandBarSnapshot snapshot = ShowWithAllSpaces();
  const std::string token = FindOtherSpaceRow(snapshot, "Budget")->id;
  env_->current_space = std::nullopt;

  EXPECT_EQ(service_->Execute(snapshot.show_id, token).error,
            CommandBarErrorCode::kWindowGone);
  ExpectNoEffects();
}

// ------------------------------------ The TARGET Space's lease gates activation
//
// Decided by the user (open item 16): cross-Space activation consults the
// TARGET Space's lease, not sidebar parity. The current Space's lease plays no
// part. The "Switch to Space" row (ActivateSpace itself) is unchanged and keeps
// sidebar parity.

TEST_F(AllSpacesTest, CurrentSpacesLeaseDoesNotGateActivatingAnotherSpacesTab) {
  env_->Pair(1);
  env_->SetLease(Holder::kAgent, 1, TestTime(5000));  // Current Space: agent.
  const CommandBarSnapshot snapshot = ShowWithAllSpaces();
  const CommandBarItem* budget = FindOtherSpaceRow(snapshot, "Budget");
  ASSERT_NE(budget, nullptr);
  EXPECT_TRUE(budget->enabled) << "the target (space-b) has no lease";
  EXPECT_EQ(service_->Execute(snapshot.show_id, budget->id).error,
            CommandBarErrorCode::kOk);
  EXPECT_EQ(env_->activated_other_space_tabs.size(), 1u);
}

TEST_F(AllSpacesTest, AnAgentOwnedTargetSpaceRowIsDisabledAndRefusedAtEnter) {
  env_->PairSpace("space-b", 3);
  env_->SetSpaceLease("space-b", Holder::kAgent, 3, TestTime(5000));
  const CommandBarSnapshot snapshot = ShowWithAllSpaces();
  ASSERT_EQ(OtherSpaceRows(snapshot).size(), 2u) << "disabled, never hidden";

  const CommandBarItem* budget = FindOtherSpaceRow(snapshot, "Budget");
  ASSERT_NE(budget, nullptr);
  EXPECT_FALSE(budget->enabled);
  EXPECT_EQ(budget->disabled_reason, CommandBarDisabledReason::kAgentOwnsSpace);
  EXPECT_EQ(DisabledReasonCode(budget->disabled_reason), "AGENT_OWNS_SPACE");
  EXPECT_FALSE(budget->disabled_explanation.empty());

  // The other target (space-c, no lease) is unaffected.
  const CommandBarItem* roadmap = FindOtherSpaceRow(snapshot, "Roadmap");
  ASSERT_NE(roadmap, nullptr);
  EXPECT_TRUE(roadmap->enabled);

  const CommandBarService::ExecuteResult result =
      service_->Execute(snapshot.show_id, budget->id);
  EXPECT_EQ(result.error, CommandBarErrorCode::kRowDisabled);
  EXPECT_EQ(result.disabled_reason, CommandBarDisabledReason::kAgentOwnsSpace);
  EXPECT_TRUE(service_->IsShowing()) << "the bar stays open and explains";
  ExpectNoEffects();
}

TEST_F(AllSpacesTest, AStaleTargetSpaceRowIsDisabledAndRefusedAtEnter) {
  env_->PairSpace("space-b", 3);
  env_->SetSpaceLease("space-b", Holder::kHuman, 3, TestTime(500));  // Expired.
  const CommandBarSnapshot snapshot = ShowWithAllSpaces();
  const CommandBarItem* budget = FindOtherSpaceRow(snapshot, "Budget");
  ASSERT_NE(budget, nullptr);
  EXPECT_FALSE(budget->enabled);
  EXPECT_EQ(budget->disabled_reason, CommandBarDisabledReason::kLeaseExpired);
  EXPECT_EQ(DisabledReasonCode(budget->disabled_reason), "LEASE_EXPIRED");

  const CommandBarService::ExecuteResult result =
      service_->Execute(snapshot.show_id, budget->id);
  EXPECT_EQ(result.error, CommandBarErrorCode::kRowDisabled);
  EXPECT_EQ(result.disabled_reason, CommandBarDisabledReason::kLeaseExpired);
  ExpectNoEffects();
}

TEST_F(AllSpacesTest, AReplacedTargetRuntimeRowIsDisabled) {
  env_->PairSpace("space-b", 4);
  env_->SetSpaceLease("space-b", Holder::kHuman, 3, TestTime(5000));
  const CommandBarSnapshot snapshot = ShowWithAllSpaces();
  const CommandBarItem* budget = FindOtherSpaceRow(snapshot, "Budget");
  ASSERT_NE(budget, nullptr);
  EXPECT_FALSE(budget->enabled);
  EXPECT_EQ(budget->disabled_reason, CommandBarDisabledReason::kRuntimeReplaced);
  EXPECT_EQ(service_->Execute(snapshot.show_id, budget->id).error,
            CommandBarErrorCode::kRowDisabled);
  ExpectNoEffects();
}

TEST_F(AllSpacesTest, TargetsWithAHumanLeaseOrNoOwnerStayActivatable) {
  env_->PairSpace("space-b", 3);
  env_->SetSpaceLease("space-b", Holder::kHuman, 3, TestTime(5000));
  env_->PairSpace("space-c", 7);  // Paired, no lease: the restart state.
  const CommandBarSnapshot snapshot = ShowWithAllSpaces();
  for (const CommandBarItem* row : OtherSpaceRows(snapshot)) {
    EXPECT_TRUE(row->enabled) << row->title;
    EXPECT_EQ(row->disabled_reason, CommandBarDisabledReason::kNone);
  }
}

// The row was rendered enabled; the target's lease flips to an agent before
// Enter. The effect re-evaluates on fresh facts and refuses, with no
// ActivateSpace, and the rows are rebuilt to show why.
TEST_F(AllSpacesTest, TargetLeaseFlippingToAnAgentBetweenRenderAndEnterRefuses) {
  const CommandBarSnapshot& first = ShowWithAllSpaces();
  const CommandBarItem* budget = FindOtherSpaceRow(first, "Budget");
  ASSERT_NE(budget, nullptr);
  ASSERT_TRUE(budget->enabled);
  const std::string token = budget->id;
  const uint64_t show_id = first.show_id;

  env_->PairSpace("space-b", 3);
  env_->SetSpaceLease("space-b", Holder::kAgent, 3, TestTime(5000));
  const size_t published = observer_.snapshots.size();

  const CommandBarService::ExecuteResult result =
      service_->Execute(show_id, token);
  EXPECT_EQ(result.error, CommandBarErrorCode::kRowDisabled);
  EXPECT_EQ(result.disabled_reason, CommandBarDisabledReason::kAgentOwnsSpace);
  EXPECT_TRUE(service_->IsShowing());
  EXPECT_EQ(service_->scope(), CommandBarScope::kAllSpaces);
  ExpectNoEffects();

  // The rows were republished with the row now disabled.
  ASSERT_GT(observer_.snapshots.size(), published);
  const CommandBarItem* refreshed =
      FindOtherSpaceRow(observer_.snapshots.back(), "Budget");
  ASSERT_NE(refreshed, nullptr);
  EXPECT_FALSE(refreshed->enabled);
  EXPECT_EQ(refreshed->disabled_reason,
            CommandBarDisabledReason::kAgentOwnsSpace);
}

TEST_F(AllSpacesTest, TargetLeaseLapsingBetweenRenderAndEnterRefuses) {
  env_->PairSpace("space-b", 3);
  env_->SetSpaceLease("space-b", Holder::kHuman, 3, TestTime(1500));
  const CommandBarSnapshot& first = ShowWithAllSpaces();
  const CommandBarItem* budget = FindOtherSpaceRow(first, "Budget");
  ASSERT_NE(budget, nullptr);
  ASSERT_TRUE(budget->enabled);

  env_->facts.now = TestTime(1500);  // The lease expires exactly now.
  const CommandBarService::ExecuteResult result =
      service_->Execute(first.show_id, budget->id);
  EXPECT_EQ(result.error, CommandBarErrorCode::kRowDisabled);
  EXPECT_EQ(result.disabled_reason, CommandBarDisabledReason::kLeaseExpired);
  ExpectNoEffects();
}

// A target that is gone is TARGET_GONE (checked first), not a lease reason.
TEST_F(AllSpacesTest, AGoneTargetIsTargetGoneNotALeaseDenial) {
  env_->PairSpace("space-b", 3);
  env_->SetSpaceLease("space-b", Holder::kAgent, 3, TestTime(5000));
  const CommandBarSnapshot& first = ShowWithAllSpaces();
  const CommandBarItem* roadmap = FindOtherSpaceRow(first, "Roadmap");
  ASSERT_NE(roadmap, nullptr);
  env_->RemoveSpace("space-c");
  EXPECT_EQ(service_->Execute(first.show_id, roadmap->id).error,
            CommandBarErrorCode::kTargetGone);
  ExpectNoEffects();
}

// Unchanged parity: the "Switch to Space" row is ActivateSpace itself, like a
// sidebar click, and is not gated on the target's lease.
TEST_F(AllSpacesTest, SwitchToSpaceRowKeepsSidebarParityForAnAgentOwnedTarget) {
  env_->PairSpace("space-b", 3);
  env_->SetSpaceLease("space-b", Holder::kAgent, 3, TestTime(5000));
  ASSERT_TRUE(service_->Show());
  const CommandBarSnapshot& snapshot = Query("Personal");
  const CommandBarItem* row =
      FindKind(snapshot, CommandBarItemKind::kSpaceSwitch);
  ASSERT_NE(row, nullptr);
  EXPECT_TRUE(row->enabled);
  EXPECT_EQ(service_->Execute(snapshot.show_id, row->id).error,
            CommandBarErrorCode::kOk);
  EXPECT_EQ(env_->activated_spaces, (std::vector<std::string>{"space-b"}));
}

// ------------------------------------------------- Focus and isolation rules

// The only things that republish rows on their own are the two asynchronous
// deliveries the service is told about: late suggestions and a late cloud
// result. They must never activate, open or focus anything.
TEST_F(AllSpacesTest, LateDeliveriesNeverActivateAnythingOrMoveFocus) {
  env_->cloud_rows_enabled = true;
  env_->Pair(1);
  ShowWithAllSpaces("budget");
  const int focus_before = host_.focus_count;
  const int shows_before = host_.show_count;
  const size_t published = observer_.snapshots.size();

  ASSERT_TRUE(env_->source);
  env_->source->Deliver({MakeSuggestion("https://budget.example/q", "budget q")});
  env_->cloud_source->Deliver(CloudTabsResult{});
  env_->source->Deliver({MakeSuggestion("https://budget.example/r", "budget r")});
  EXPECT_EQ(observer_.snapshots.size(), published + 3)
      << "each delivery republished the rows";

  // Nothing was activated, opened or focused, and the bar is still the same
  // show with the toggle still on.
  ExpectNoEffects();
  EXPECT_EQ(host_.focus_count, focus_before);
  EXPECT_EQ(host_.show_count, shows_before);
  EXPECT_TRUE(service_->IsShowing());
  EXPECT_EQ(service_->scope(), CommandBarScope::kAllSpaces);
}

// CommandBarEnvironment has no change notification, so a tab opening in
// another Space or a lease flip is NOT observed while the bar is open: nothing
// is republished, and the new state is read on the next query. This pins that
// limit (rows can be stale until the next keystroke); it is not live update.
TEST_F(AllSpacesTest, ChangesInOtherSpacesAreOnlyReadOnTheNextQuery) {
  ShowWithAllSpaces("budget");
  const size_t published = observer_.snapshots.size();
  const int focus_before = host_.focus_count;
  EXPECT_EQ(FindOtherSpaceRow(observer_.snapshots.back(), "Budget draft"),
            nullptr);

  env_->other_space_tabs.push_back(OtherTab(
      "space-c", "Research", 202, "Budget draft", "https://d.example/", 50));
  env_->SetLease(Holder::kAgent, 1, TestTime(5000));
  EXPECT_EQ(observer_.snapshots.size(), published)
      << "the model reacts to changes it is never told about";
  EXPECT_EQ(FindOtherSpaceRow(observer_.snapshots.back(), "Budget draft"),
            nullptr);

  // The next query reads the current state, still without any effect.
  EXPECT_NE(FindOtherSpaceRow(Query("budget"), "Budget draft"), nullptr);
  ExpectNoEffects();
  EXPECT_EQ(host_.focus_count, focus_before);
}

TEST_F(AllSpacesTest, TogglingIsPurePresentationAndMovesNoFocus) {
  ASSERT_TRUE(service_->Show());
  Query();
  const int focus_before = host_.focus_count;
  const int hide_before = host_.hide_count;
  ASSERT_EQ(service_->SetScope(service_->show_id(),
                               CommandBarScope::kAllSpaces),
            CommandBarErrorCode::kOk);
  ASSERT_EQ(service_->SetScope(service_->show_id(),
                               CommandBarScope::kCurrentSpace),
            CommandBarErrorCode::kOk);
  ExpectNoEffects();
  EXPECT_EQ(host_.focus_count, focus_before);
  EXPECT_EQ(host_.hide_count, hide_before);
  EXPECT_TRUE(service_->IsShowing());
}

TEST_F(AllSpacesTest, SelectingNeverMovesOrInsertsATabAcrossSpaces) {
  // The environment seam has exactly one cross-Space operation, activation of
  // a tab in place. The fake has no move or insert, so the tab lists of every
  // Space must be identical after the selection.
  const std::vector<CommandBarEnvironment::OpenTab> own_before = env_->tabs;
  const std::vector<CommandBarEnvironment::OtherSpaceTab> other_before =
      env_->other_space_tabs;

  const CommandBarSnapshot snapshot = ShowWithAllSpaces();
  ASSERT_EQ(service_
                ->Execute(snapshot.show_id,
                          FindOtherSpaceRow(snapshot, "Budget")->id)
                .error,
            CommandBarErrorCode::kOk);

  ASSERT_EQ(env_->tabs.size(), own_before.size());
  for (size_t i = 0; i < own_before.size(); ++i) {
    EXPECT_EQ(env_->tabs[i].tab_id, own_before[i].tab_id);
  }
  ASSERT_EQ(env_->other_space_tabs.size(), other_before.size());
  for (size_t i = 0; i < other_before.size(); ++i) {
    EXPECT_EQ(env_->other_space_tabs[i].space_id, other_before[i].space_id);
    EXPECT_EQ(env_->other_space_tabs[i].tab_id, other_before[i].tab_id);
  }
  // A handle is meaningful only with its Space: the current Space's tab id is
  // not an other-Space tab, and another Space's id is not the current one's.
  EXPECT_FALSE(env_->HasOtherSpaceTab("space-a", 1));
  EXPECT_FALSE(env_->HasOtherSpaceTab("space-c", 101));
  EXPECT_TRUE(env_->HasOtherSpaceTab("space-b", 101));
}

TEST_F(AllSpacesTest, CloudSourceIsReplacedWhenTheScopeChanges) {
  env_->cloud_rows_enabled = true;
  env_->Pair(1);
  ASSERT_TRUE(service_->Show());
  ASSERT_TRUE(env_->cloud_source);
  EXPECT_EQ(env_->cloud_source->requests[0].scope,
            CommandBarScope::kCurrentSpace);
  const CloudTabSource::ResultCallback first_callback =
      env_->last_cloud_callback;
  Query();

  ASSERT_EQ(service_->SetScope(service_->show_id(),
                               CommandBarScope::kAllSpaces),
            CommandBarErrorCode::kOk);
  EXPECT_EQ(env_->cloud_sources_created, 2);
  EXPECT_EQ(env_->cloud_sources_destroyed, 1);
  ASSERT_TRUE(env_->cloud_source);
  ASSERT_EQ(env_->cloud_source->requests.size(), 1u);
  EXPECT_EQ(env_->cloud_source->requests[0].scope, CommandBarScope::kAllSpaces);

  // The replaced source's late result is dropped: no snapshot is published.
  const size_t published = observer_.snapshots.size();
  first_callback.Run(CloudTabsResult{});
  EXPECT_EQ(observer_.snapshots.size(), published);

  // Off again: another fresh source with the current scope, so the other
  // Spaces' cloud data of the toggled-on period is not kept.
  ASSERT_EQ(service_->SetScope(service_->show_id(),
                               CommandBarScope::kCurrentSpace),
            CommandBarErrorCode::kOk);
  EXPECT_EQ(env_->cloud_sources_created, 3);
  EXPECT_EQ(env_->cloud_source->requests[0].scope,
            CommandBarScope::kCurrentSpace);
}

}  // namespace cloud_chrome::command_bar
