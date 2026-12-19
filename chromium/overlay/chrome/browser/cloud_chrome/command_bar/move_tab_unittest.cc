// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Tests for "Move this tab to a Cloud Space": the strong lease check, the
// destination rule, the transfer-phase mapping, the rows of the entry, picker
// and progress, and the service flow around a MoveTabSource. All destinations
// and progress here come from FakeMoveTabSource, which is test data only; no
// production code path builds fake Cloud Spaces or starts a fake move. None of
// this exercises a real product session or control plane.

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/memory/raw_ptr.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_item.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_lease_policy.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_move.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_service.h"
#include "chrome/browser/cloud_chrome/command_bar/fake_command_bar_environment.h"
#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::command_bar {

namespace {

using Holder = spaces::SpaceControlLeaseRegistry::Holder;

constexpr char kMoveTitle[] = "Move this tab to a Cloud Space";
constexpr char kTabUrl[] = "https://docs.example/page";

CommandBarLeaseFacts PairedFacts() {
  CommandBarLeaseFacts facts;
  facts.window_registered = true;
  facts.binding = CommandBarLeaseFacts::Binding{
      .product_space_id = "product-1",
      .profile_ref = "/profiles/space-a",
      .native_instance_id = "native-1",
      .runtime_generation = 2,
  };
  facts.now = TestTime(1000);
  return facts;
}

void SetLease(CommandBarLeaseFacts& facts,
              Holder holder,
              uint64_t generation,
              base::Time expires_at,
              std::string principal = "principal") {
  facts.lease = CommandBarLeaseFacts::Lease{
      .holder = holder,
      .principal_id = std::move(principal),
      .epoch = 7,
      .runtime_generation = generation,
      .expires_at = expires_at,
  };
}

CommandBarLeaseDecision Strong(const CommandBarLeaseFacts& facts) {
  return CommandBarLeasePolicy::Evaluate(facts,
                                         CommandBarAction::kMoveTabToCloud);
}

// A Cloud Space the signed-in user may move into: active, and the user holds a
// live human lease at its current generation.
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

MoveDestinationsResult Listing(std::vector<MoveDestination> destinations) {
  MoveDestinationsResult result;
  result.status = MoveDestinationsStatus::kOk;
  result.destinations = std::move(destinations);
  return result;
}

MoveTabProgress Progress(MoveTabState state,
                         MoveSourceState source = MoveSourceState::kOpen,
                         bool retryable = false,
                         bool finished = false) {
  MoveTabProgress progress;
  progress.state = state;
  progress.source_state = source;
  progress.retryable = retryable;
  progress.finished = finished;
  return progress;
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

const CommandBarItem* FindKind(const CommandBarSnapshot& snapshot,
                               CommandBarItemKind kind) {
  for (const CommandBarItem& item : snapshot.items) {
    if (item.kind == kind) {
      return &item;
    }
  }
  return nullptr;
}

const CommandBarItem* FindMoveState(const CommandBarSnapshot& snapshot,
                                    std::string_view state) {
  for (const CommandBarItem& item : snapshot.items) {
    if (item.move_state == state) {
      return &item;
    }
  }
  return nullptr;
}

size_t CountKind(const CommandBarSnapshot& snapshot, CommandBarItemKind kind) {
  size_t count = 0;
  for (const CommandBarItem& item : snapshot.items) {
    count += item.kind == kind ? 1 : 0;
  }
  return count;
}

bool Mentions(const CommandBarSnapshot& snapshot, std::string_view needle) {
  for (const CommandBarItem& item : snapshot.items) {
    for (const std::string* field :
         {&item.title, &item.subtitle, &item.disabled_explanation}) {
      if (field->find(needle) != std::string::npos) {
        return true;
      }
    }
  }
  return false;
}

}  // namespace

// ---------------------------------------------------------------- Pure model

TEST(MoveModelTest, TransferPhasesMapToTheShownStates) {
  // Pins the mapping from the outer contracts' TransferPhase so a phase change
  // there cannot silently change what the bar says.
  EXPECT_EQ(MoveTabStateFromTransferPhase("requested"), MoveTabState::kCreating);
  EXPECT_EQ(MoveTabStateFromTransferPhase("destination_allocating"),
            MoveTabState::kConnecting);
  EXPECT_EQ(MoveTabStateFromTransferPhase("opening"), MoveTabState::kOpening);
  EXPECT_EQ(MoveTabStateFromTransferPhase("ready"), MoveTabState::kReady);
  EXPECT_EQ(MoveTabStateFromTransferPhase("source_close_requested"),
            MoveTabState::kReady);
  EXPECT_EQ(MoveTabStateFromTransferPhase("completed"), MoveTabState::kReady);
  EXPECT_EQ(MoveTabStateFromTransferPhase("failed"), MoveTabState::kFailed);
  EXPECT_EQ(MoveTabStateFromTransferPhase("cancelled"),
            MoveTabState::kCancelled);
  EXPECT_FALSE(MoveTabStateFromTransferPhase("").has_value());
  EXPECT_FALSE(MoveTabStateFromTransferPhase("teleporting").has_value());
}

TEST(MoveModelTest, StateCodesAreStable) {
  EXPECT_EQ(MoveTabStateName(MoveTabState::kCreating), "creating");
  EXPECT_EQ(MoveTabStateName(MoveTabState::kConnecting), "connecting");
  EXPECT_EQ(MoveTabStateName(MoveTabState::kOpening), "opening");
  EXPECT_EQ(MoveTabStateName(MoveTabState::kReady), "ready");
  EXPECT_EQ(MoveTabStateName(MoveTabState::kFailed), "failed");
  EXPECT_EQ(MoveTabStateName(MoveTabState::kUncertain), "uncertain");
  EXPECT_EQ(MoveTabStateName(MoveTabState::kCancelled), "cancelled");
}

TEST(MoveModelTest, NewReasonCodesAreStable) {
  EXPECT_EQ(DisabledReasonCode(CommandBarDisabledReason::kNotPaired),
            "NOT_PAIRED");
  EXPECT_EQ(DisabledReasonCode(CommandBarDisabledReason::kLeaseExpired),
            "LEASE_EXPIRED");
  EXPECT_EQ(DisabledReasonCode(CommandBarDisabledReason::kMoveUnavailable),
            "MOVE_UNAVAILABLE");
  EXPECT_EQ(DisabledReasonCode(CommandBarDisabledReason::kMoveNoEligibleTab),
            "MOVE_NO_ELIGIBLE_TAB");
  EXPECT_EQ(
      DisabledReasonCode(CommandBarDisabledReason::kMoveDestinationsUnavailable),
      "MOVE_DESTINATIONS_UNAVAILABLE");
  EXPECT_EQ(DisabledReasonCode(CommandBarDisabledReason::kNoMoveDestination),
            "NO_MOVE_DESTINATION");
  EXPECT_EQ(
      DisabledReasonCode(CommandBarDisabledReason::kDestinationNotControlled),
      "DESTINATION_NOT_CONTROLLED");
  EXPECT_EQ(DisabledReasonCode(CommandBarDisabledReason::kMoveSourceChanged),
            "SOURCE_CHANGED");
  EXPECT_EQ(DisabledReasonCode(CommandBarDisabledReason::kMoveFailed),
            "MOVE_FAILED");
}

TEST(MoveModelTest, OnlyHttpAndHttpsPagesWithoutCredentialsAreMovable) {
  EXPECT_TRUE(IsMovableUrl("https://example.com/a"));
  EXPECT_TRUE(IsMovableUrl("http://example.com/"));
  EXPECT_FALSE(IsMovableUrl(""));
  EXPECT_FALSE(IsMovableUrl("about:blank"));
  EXPECT_FALSE(IsMovableUrl("chrome://settings"));
  EXPECT_FALSE(IsMovableUrl("file:///etc/hosts"));
  EXPECT_FALSE(IsMovableUrl("javascript:alert(1)"));
  EXPECT_FALSE(IsMovableUrl("https://user:pw@example.com/"));
}

TEST(MoveModelTest, DestinationRuleMatchesTheViewerMovePanel) {
  const base::Time now = TestTime(1000);
  EXPECT_EQ(EvaluateMoveDestination(Destination("d", "D"), now),
            CommandBarDisabledReason::kNone);

  MoveDestination stopped = Destination("d", "D");
  stopped.lifecycle = MoveDestinationLifecycle::kStopped;
  EXPECT_EQ(EvaluateMoveDestination(stopped, now),
            CommandBarDisabledReason::kCloudRuntimeStopped);

  MoveDestination failed = Destination("d", "D");
  failed.lifecycle = MoveDestinationLifecycle::kFailed;
  EXPECT_EQ(EvaluateMoveDestination(failed, now),
            CommandBarDisabledReason::kCloudRuntimeFailed);

  MoveDestination agent = Destination("d", "D");
  agent.lease_holder = MoveLeaseHolder::kAgent;
  EXPECT_EQ(EvaluateMoveDestination(agent, now),
            CommandBarDisabledReason::kDestinationNotControlled);

  MoveDestination none = Destination("d", "D");
  none.lease_holder = MoveLeaseHolder::kNone;
  EXPECT_EQ(EvaluateMoveDestination(none, now),
            CommandBarDisabledReason::kDestinationNotControlled);

  MoveDestination not_yours = Destination("d", "D");
  not_yours.lease_held_by_you = false;
  EXPECT_EQ(EvaluateMoveDestination(not_yours, now),
            CommandBarDisabledReason::kDestinationNotControlled);

  MoveDestination old_generation = Destination("d", "D");
  old_generation.lease_runtime_generation = 4;
  EXPECT_EQ(EvaluateMoveDestination(old_generation, now),
            CommandBarDisabledReason::kDestinationNotControlled);

  MoveDestination expired = Destination("d", "D");
  expired.lease_expires_at = TestTime(1000);  // expires_at <= now is expired.
  EXPECT_EQ(EvaluateMoveDestination(expired, now),
            CommandBarDisabledReason::kDestinationNotControlled);
}

TEST(MoveModelTest, SettledMoves) {
  EXPECT_TRUE(IsSettledMove(Progress(MoveTabState::kCancelled)));
  EXPECT_TRUE(IsSettledMove(Progress(MoveTabState::kFailed)));
  EXPECT_FALSE(IsSettledMove(
      Progress(MoveTabState::kFailed, MoveSourceState::kOpen, true)));
  EXPECT_FALSE(IsSettledMove(Progress(MoveTabState::kUncertain)));
  EXPECT_FALSE(IsSettledMove(Progress(MoveTabState::kReady)));
  EXPECT_TRUE(IsSettledMove(Progress(MoveTabState::kReady,
                                     MoveSourceState::kClosed, false, true)));
  EXPECT_FALSE(IsSettledMove(Progress(MoveTabState::kOpening)));
}

TEST(MoveModelTest, DisabledSourceReadsAndStartsNothing) {
  DisabledMoveTabSource source;
  EXPECT_FALSE(source.IsAvailable());

  MoveDestinationsResult listed;
  source.ListDestinations(
      MoveDestinationsRequest(),
      base::BindOnce([](MoveDestinationsResult* out,
                        MoveDestinationsResult result) { *out = result; },
                     &listed));
  EXPECT_EQ(listed.status, MoveDestinationsStatus::kProviderDisabled);
  EXPECT_TRUE(listed.destinations.empty());

  // If it is ever started it fails with the source tab open and says so.
  std::vector<MoveTabProgress> reports;
  source.Start(MoveTabRequest(),
               base::BindRepeating(
                   [](std::vector<MoveTabProgress>* out,
                      MoveTabProgress progress) { out->push_back(progress); },
                   &reports));
  ASSERT_EQ(reports.size(), 1u);
  EXPECT_EQ(reports[0].state, MoveTabState::kFailed);
  EXPECT_EQ(reports[0].source_state, MoveSourceState::kOpen);
  EXPECT_EQ(reports[0].failure, CommandBarDisabledReason::kMoveUnavailable);
}

// -------------------------------------------------------------- Strong check

TEST(MoveStrongCheckTest, LiveHumanLeaseAtTheBindingGenerationIsAllowed) {
  CommandBarLeaseFacts facts = PairedFacts();
  SetLease(facts, Holder::kHuman, 2, TestTime(2000));
  EXPECT_TRUE(Strong(facts).allowed);
}

TEST(MoveStrongCheckTest, UnregisteredWindowIsWindowGone) {
  CommandBarLeaseFacts facts = PairedFacts();
  SetLease(facts, Holder::kHuman, 2, TestTime(2000));
  facts.window_registered = false;
  const CommandBarLeaseDecision decision = Strong(facts);
  EXPECT_FALSE(decision.allowed);
  EXPECT_EQ(decision.error, CommandBarErrorCode::kWindowGone);
}

TEST(MoveStrongCheckTest, UnpairedSpaceIsNotPaired) {
  CommandBarLeaseFacts facts;
  facts.window_registered = true;
  facts.now = TestTime(1000);
  const CommandBarLeaseDecision decision = Strong(facts);
  EXPECT_FALSE(decision.allowed);
  EXPECT_EQ(decision.error, CommandBarErrorCode::kRowDisabled);
  EXPECT_EQ(decision.reason, CommandBarDisabledReason::kNotPaired);
}

TEST(MoveStrongCheckTest, NoUnownedOrExpiredLeaseIsRefusedUnlikeP1) {
  CommandBarLeaseFacts facts = PairedFacts();
  // Policy P1 lets a human effect through with no live owner...
  EXPECT_TRUE(CommandBarLeasePolicy::Evaluate(facts,
                                              CommandBarAction::kHumanEffect)
                  .allowed);
  // ...the strong check does not.
  CommandBarLeaseDecision decision = Strong(facts);
  EXPECT_FALSE(decision.allowed);
  EXPECT_EQ(decision.reason, CommandBarDisabledReason::kLeaseExpired);

  SetLease(facts, Holder::kUnowned, 2, TestTime(2000));
  decision = Strong(facts);
  EXPECT_FALSE(decision.allowed);
  EXPECT_EQ(decision.reason, CommandBarDisabledReason::kLeaseExpired);

  SetLease(facts, Holder::kHuman, 2, TestTime(1000));  // expires at now.
  decision = Strong(facts);
  EXPECT_FALSE(decision.allowed);
  EXPECT_EQ(decision.reason, CommandBarDisabledReason::kLeaseExpired);
}

TEST(MoveStrongCheckTest, GenerationMismatchIsRuntimeReplacedWhoeverHoldsIt) {
  for (Holder holder : {Holder::kHuman, Holder::kAgent}) {
    for (uint64_t generation : {uint64_t{1}, uint64_t{3}}) {
      CommandBarLeaseFacts facts = PairedFacts();
      SetLease(facts, holder, generation, TestTime(2000));
      const CommandBarLeaseDecision decision = Strong(facts);
      EXPECT_FALSE(decision.allowed);
      EXPECT_EQ(decision.reason, CommandBarDisabledReason::kRuntimeReplaced);
    }
  }
}

TEST(MoveStrongCheckTest, AgentLeaseIsRefused) {
  CommandBarLeaseFacts facts = PairedFacts();
  SetLease(facts, Holder::kAgent, 2, TestTime(2000));
  const CommandBarLeaseDecision decision = Strong(facts);
  EXPECT_FALSE(decision.allowed);
  EXPECT_EQ(decision.reason, CommandBarDisabledReason::kAgentOwnsSpace);
  EXPECT_TRUE(decision.can_offer_takeover);
}

TEST(MoveStrongCheckTest, LeaseWithNoPrincipalIsRefused) {
  CommandBarLeaseFacts facts = PairedFacts();
  SetLease(facts, Holder::kHuman, 2, TestTime(2000), /*principal=*/"");
  const CommandBarLeaseDecision decision = Strong(facts);
  EXPECT_FALSE(decision.allowed);
  EXPECT_EQ(decision.reason, CommandBarDisabledReason::kLeaseExpired);
}

TEST(MoveStrongCheckTest, MoveControlsNeedOnlyARegisteredWindow) {
  // Cancel and Back narrow or end a move; refusing them would trap the user.
  CommandBarLeaseFacts facts = PairedFacts();
  SetLease(facts, Holder::kAgent, 2, TestTime(2000));
  EXPECT_TRUE(CommandBarLeasePolicy::Evaluate(facts,
                                              CommandBarAction::kMoveControl)
                  .allowed);
  facts.window_registered = false;
  EXPECT_EQ(CommandBarLeasePolicy::Evaluate(facts,
                                            CommandBarAction::kMoveControl)
                .error,
            CommandBarErrorCode::kWindowGone);
}

// ------------------------------------------------------------------- Service

class MoveTabTest : public testing::Test {
 protected:
  MoveTabTest() {
    auto environment = std::make_unique<FakeCommandBarEnvironment>(&host_);
    env_ = environment.get();
    env_->tabs = {CommandBarEnvironment::OpenTab{
        .tab_id = 7,
        .title = "Docs",
        .url = kTabUrl,
        .last_active = TestTime(10),
        .active = true}};
    env_->current_tab = env_->tabs[0];
    env_->spaces = {{"space-a", "Work"}, {"space-b", "Personal"}};
    env_->move_rows_enabled = true;
    env_->Pair(2);
    env_->SetLease(Holder::kHuman, 2, TestTime(2000));
    service_ = std::make_unique<CommandBarService>(std::move(environment));
    service_->SetHost(&host_);
    service_->AddObserver(&observer_);
  }

  ~MoveTabTest() override { service_->RemoveObserver(&observer_); }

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

  // Shows the bar and opens the Move picker with `destinations` listed.
  void OpenPicker(std::vector<MoveDestination> destinations) {
    Show();
    const CommandBarSnapshot& list = Query();
    const CommandBarItem* entry = FindByTitle(list, kMoveTitle);
    ASSERT_NE(entry, nullptr);
    ASSERT_TRUE(entry->enabled);
    ASSERT_EQ(Execute(entry).error, CommandBarErrorCode::kOk);
    ASSERT_NE(env_->move_source, nullptr);
    env_->move_source->DeliverDestinations(Listing(std::move(destinations)));
  }

  // Chooses `title` in the picker and returns the result.
  CommandBarService::ExecuteResult Choose(std::string_view title) {
    return Execute(FindByTitle(Latest(), title));
  }

  FakeCommandBarHost host_;
  RecordingObserver observer_;
  std::unique_ptr<CommandBarService> service_;
  raw_ptr<FakeCommandBarEnvironment> env_ = nullptr;
  uint64_t query_id_ = 0;
};

// ------------------------------------------------------------ Entry row

TEST_F(MoveTabTest, NoMoveRowAtAllWhenMoveIsOff) {
  env_->move_rows_enabled = false;
  Show();
  EXPECT_EQ(env_->move_sources_created, 0);
  EXPECT_EQ(FindByTitle(Query(), kMoveTitle), nullptr);
  EXPECT_EQ(FindByTitle(Query("move"), kMoveTitle), nullptr);
}

TEST_F(MoveTabTest, NoMoveRowForAnUnpairedSpace) {
  env_->facts.binding.reset();
  env_->facts.lease.reset();
  Show();
  EXPECT_EQ(FindByTitle(Query(), kMoveTitle), nullptr);
}

TEST_F(MoveTabTest, EntryRowIsEnabledForAnEligibleTabAndLeaseAndStatesItsLimits) {
  Show();
  const CommandBarItem* entry = FindByTitle(Query(), kMoveTitle);
  ASSERT_NE(entry, nullptr);
  EXPECT_TRUE(entry->enabled);
  EXPECT_EQ(entry->kind, CommandBarItemKind::kSpaceMoveTab);
  EXPECT_EQ(entry->location, CommandBarLocation::kCloud);
  EXPECT_NE(entry->subtitle.find("Page state is not moved"),
            std::string::npos);
  // Nothing about Move reads anything from the source until the picker opens.
  EXPECT_TRUE(env_->move_source->list_requests.empty());
}

TEST_F(MoveTabTest, EntryRowMatchesItsQuery) {
  Show();
  EXPECT_NE(FindByTitle(Query("cloud space"), kMoveTitle), nullptr);
  EXPECT_NE(FindByTitle(Query("move"), kMoveTitle), nullptr);
  EXPECT_EQ(FindByTitle(Query("zzz"), kMoveTitle), nullptr);
}

TEST_F(MoveTabTest, EntryRowIsDisabledWhenNoMoveTransportExists) {
  env_->move_source_available = false;
  Show();
  const CommandBarItem* entry = FindByTitle(Query(), kMoveTitle);
  ASSERT_NE(entry, nullptr);
  EXPECT_FALSE(entry->enabled);
  EXPECT_EQ(entry->disabled_reason, CommandBarDisabledReason::kMoveUnavailable);
  EXPECT_FALSE(entry->disabled_explanation.empty());

  // Execute has no effect and says why; the bar stays in the list.
  const CommandBarService::ExecuteResult result = Execute(entry);
  EXPECT_EQ(result.error, CommandBarErrorCode::kRowDisabled);
  EXPECT_EQ(result.disabled_reason, CommandBarDisabledReason::kMoveUnavailable);
  EXPECT_TRUE(env_->move_source->list_requests.empty());
  EXPECT_EQ(Latest().mode, CommandBarMode::kList);
}

TEST_F(MoveTabTest, EntryRowIsDisabledForATabThatCannotMove) {
  for (const char* url : {"about:blank", "chrome://settings", "file:///etc",
                          ""}) {
    observer_.snapshots.clear();
    env_->current_tab->url = url;
    Show();
    const CommandBarItem* entry = FindByTitle(Query(), kMoveTitle);
    ASSERT_NE(entry, nullptr) << url;
    EXPECT_FALSE(entry->enabled) << url;
    EXPECT_EQ(entry->disabled_reason,
              CommandBarDisabledReason::kMoveNoEligibleTab)
        << url;
    service_->Hide();
    query_id_ = 0;
  }
}

TEST_F(MoveTabTest, EntryRowIsDisabledWithNoActiveTab) {
  env_->current_tab.reset();
  Show();
  const CommandBarItem* entry = FindByTitle(Query(), kMoveTitle);
  ASSERT_NE(entry, nullptr);
  EXPECT_FALSE(entry->enabled);
  EXPECT_EQ(entry->disabled_reason,
            CommandBarDisabledReason::kMoveNoEligibleTab);
}

TEST_F(MoveTabTest, EntryRowFollowsTheStrongCheck) {
  struct Case {
    Holder holder;
    uint64_t generation;
    int64_t expires;
    CommandBarDisabledReason reason;
  };
  const Case cases[] = {
      {Holder::kAgent, 2, 2000, CommandBarDisabledReason::kAgentOwnsSpace},
      {Holder::kHuman, 3, 2000, CommandBarDisabledReason::kRuntimeReplaced},
      {Holder::kHuman, 2, 900, CommandBarDisabledReason::kLeaseExpired},
      {Holder::kUnowned, 2, 2000, CommandBarDisabledReason::kLeaseExpired},
  };
  for (const Case& c : cases) {
    env_->SetLease(c.holder, c.generation, TestTime(c.expires));
    Show();
    const CommandBarItem* entry = FindByTitle(Query(), kMoveTitle);
    ASSERT_NE(entry, nullptr);
    EXPECT_FALSE(entry->enabled);
    EXPECT_EQ(entry->disabled_reason, c.reason);
    EXPECT_EQ(Execute(entry).error, CommandBarErrorCode::kRowDisabled);
    service_->Hide();
    query_id_ = 0;
  }
  // No lease at all.
  env_->facts.lease.reset();
  Show();
  const CommandBarItem* entry = FindByTitle(Query(), kMoveTitle);
  ASSERT_NE(entry, nullptr);
  EXPECT_FALSE(entry->enabled);
  EXPECT_EQ(entry->disabled_reason, CommandBarDisabledReason::kLeaseExpired);
}

TEST_F(MoveTabTest, ALeaseThatFlipsBetweenRenderAndClickIsRefusedAndRefreshed) {
  Show();
  const CommandBarItem* entry = FindByTitle(Query(), kMoveTitle);
  ASSERT_TRUE(entry->enabled);
  env_->SetLease(Holder::kAgent, 2, TestTime(2000));  // rendered stale
  const CommandBarService::ExecuteResult result = Execute(entry);
  EXPECT_EQ(result.error, CommandBarErrorCode::kRowDisabled);
  EXPECT_EQ(result.disabled_reason, CommandBarDisabledReason::kAgentOwnsSpace);
  EXPECT_TRUE(env_->move_source->list_requests.empty());
  // The rows now show the denial.
  const CommandBarItem* now = FindByTitle(Latest(), kMoveTitle);
  ASSERT_NE(now, nullptr);
  EXPECT_FALSE(now->enabled);
  EXPECT_EQ(now->disabled_reason, CommandBarDisabledReason::kAgentOwnsSpace);
}

TEST_F(MoveTabTest, ATabThatNavigatedBeforeTheClickIsNotOffered) {
  Show();
  const CommandBarItem* entry = FindByTitle(Query(), kMoveTitle);
  env_->current_tab->url = "chrome://history";
  const CommandBarService::ExecuteResult result = Execute(entry);
  EXPECT_EQ(result.error, CommandBarErrorCode::kRowDisabled);
  EXPECT_EQ(result.disabled_reason,
            CommandBarDisabledReason::kMoveNoEligibleTab);
  EXPECT_TRUE(env_->move_source->list_requests.empty());
}

// ----------------------------------------------------------------- Picker

TEST_F(MoveTabTest, SelectingTheRowOpensThePickerAndKeepsTheBarOpen) {
  Show();
  const CommandBarItem* entry = FindByTitle(Query("move"), kMoveTitle);
  ASSERT_NE(entry, nullptr);
  const std::string entry_id = entry->id;
  EXPECT_EQ(Execute(entry).error, CommandBarErrorCode::kOk);

  EXPECT_TRUE(service_->IsShowing());
  EXPECT_TRUE(host_.showing);
  EXPECT_EQ(host_.hide_count, 0);
  ASSERT_EQ(env_->move_source->list_requests.size(), 1u);
  EXPECT_EQ(env_->move_source->list_requests[0].source_product_space_id,
            "product-1");

  const CommandBarSnapshot& picker = Latest();
  EXPECT_EQ(picker.mode, CommandBarMode::kMoveToCloud);
  // The typed text "move" found the row; it does not filter the picker.
  EXPECT_NE(FindByTitle(picker, "Loading your Cloud Spaces..."), nullptr);
  EXPECT_NE(FindKind(picker, CommandBarItemKind::kMoveBack), nullptr);
  // The old entry token is superseded.
  EXPECT_EQ(service_->Execute(service_->show_id(), entry_id).error,
            CommandBarErrorCode::kInvalidItem);
}

TEST_F(MoveTabTest, ThePickerStatesTheLimitsOfAMove) {
  OpenPicker({Destination("cloud-1", "Research")});
  const CommandBarSnapshot& picker = Latest();
  EXPECT_TRUE(Mentions(picker, "Page state is not moved"));
  EXPECT_TRUE(Mentions(picker, "sign in"));
  EXPECT_TRUE(Mentions(picker, "closes only after the new page is ready"));
  EXPECT_TRUE(Mentions(picker, "Docs"));
}

TEST_F(MoveTabTest, ThePickerReplacesTheNormalRows) {
  env_->tabs.push_back(CommandBarEnvironment::OpenTab{
      .tab_id = 8, .title = "Other", .url = "https://other.example/"});
  OpenPicker({Destination("cloud-1", "Research")});
  const CommandBarSnapshot& picker = Latest();
  EXPECT_EQ(CountKind(picker, CommandBarItemKind::kOpenTab), 0u);
  EXPECT_EQ(CountKind(picker, CommandBarItemKind::kSpaceSwitch), 0u);
  EXPECT_EQ(CountKind(picker, CommandBarItemKind::kSpaceNewLocal), 0u);
  EXPECT_EQ(CountKind(picker, CommandBarItemKind::kSignIn), 0u);
  EXPECT_EQ(CountKind(picker, CommandBarItemKind::kSuggestionUrl), 0u);
  EXPECT_EQ(CountKind(picker, CommandBarItemKind::kOtherSpaceTab), 0u);
  EXPECT_EQ(CountKind(picker, CommandBarItemKind::kCloudTab), 0u);
  EXPECT_EQ(CountKind(picker, CommandBarItemKind::kMoveDestination), 1u);
}

TEST_F(MoveTabTest, TypingInThePickerFiltersDestinationsAndStartsNoSuggestions) {
  OpenPicker({Destination("cloud-1", "Research"),
              Destination("cloud-2", "Staging")});
  const CommandBarSnapshot& all = Query("");
  EXPECT_EQ(CountKind(all, CommandBarItemKind::kMoveDestination), 2u);
  const CommandBarSnapshot& filtered = Query("stag");
  EXPECT_EQ(CountKind(filtered, CommandBarItemKind::kMoveDestination), 1u);
  EXPECT_NE(FindByTitle(filtered, "Staging"), nullptr);
  // No autocomplete runs in the picker: typed text is not sent to a search
  // provider while choosing a destination.
  EXPECT_TRUE(env_->source->started_texts.empty());
  EXPECT_EQ(Latest().mode, CommandBarMode::kMoveToCloud);
}

TEST_F(MoveTabTest, OnlyServerListedCloudSpacesAppearAndTheOwnSpaceNever) {
  MoveDestination local = Destination("local-1", "A local Space");
  local.cloud = false;
  // product-1 is this window's own paired Space.
  MoveDestination own = Destination("product-1", "My own Space");
  OpenPicker({Destination("cloud-1", "Research"), local, own});
  const CommandBarSnapshot& picker = Latest();
  EXPECT_NE(FindByTitle(picker, "Research"), nullptr);
  EXPECT_EQ(FindByTitle(picker, "A local Space"), nullptr);
  EXPECT_EQ(FindByTitle(picker, "My own Space"), nullptr);
  EXPECT_EQ(CountKind(picker, CommandBarItemKind::kMoveDestination), 1u);
  // Another Space's tabs are never part of the picker.
  EXPECT_EQ(CountKind(picker, CommandBarItemKind::kOtherSpaceTab), 0u);
}

TEST_F(MoveTabTest, DestinationsTheUserCannotMoveIntoAreShownDisabledWithAReason) {
  MoveDestination stopped = Destination("cloud-2", "Stopped one");
  stopped.lifecycle = MoveDestinationLifecycle::kStopped;
  MoveDestination failed = Destination("cloud-3", "Failed one");
  failed.lifecycle = MoveDestinationLifecycle::kFailed;
  MoveDestination agent = Destination("cloud-4", "Agent one");
  agent.lease_holder = MoveLeaseHolder::kAgent;
  MoveDestination expired = Destination("cloud-5", "Expired one");
  expired.lease_expires_at = TestTime(500);
  OpenPicker({Destination("cloud-1", "Ready one"), stopped, failed, agent,
              expired});
  const CommandBarSnapshot& picker = Latest();
  EXPECT_TRUE(FindByTitle(picker, "Ready one")->enabled);
  EXPECT_EQ(FindByTitle(picker, "Stopped one")->disabled_reason,
            CommandBarDisabledReason::kCloudRuntimeStopped);
  EXPECT_EQ(FindByTitle(picker, "Failed one")->disabled_reason,
            CommandBarDisabledReason::kCloudRuntimeFailed);
  EXPECT_EQ(FindByTitle(picker, "Agent one")->disabled_reason,
            CommandBarDisabledReason::kDestinationNotControlled);
  EXPECT_EQ(FindByTitle(picker, "Expired one")->disabled_reason,
            CommandBarDisabledReason::kDestinationNotControlled);
  // A disabled destination never runs.
  const CommandBarService::ExecuteResult result =
      Execute(FindByTitle(picker, "Stopped one"));
  EXPECT_EQ(result.error, CommandBarErrorCode::kRowDisabled);
  EXPECT_EQ(result.disabled_reason,
            CommandBarDisabledReason::kCloudRuntimeStopped);
  EXPECT_TRUE(env_->move_source->started.empty());
}

TEST_F(MoveTabTest, ListingFailuresAreDistinctStatusRows) {
  struct Case {
    MoveDestinationsStatus status;
    CommandBarDisabledReason reason;
  };
  const Case cases[] = {
      {MoveDestinationsStatus::kNotSignedIn,
       CommandBarDisabledReason::kNotSignedIn},
      {MoveDestinationsStatus::kSessionExpired,
       CommandBarDisabledReason::kSessionExpired},
      {MoveDestinationsStatus::kProviderDisabled,
       CommandBarDisabledReason::kMoveUnavailable},
      {MoveDestinationsStatus::kUnavailable,
       CommandBarDisabledReason::kMoveDestinationsUnavailable},
  };
  for (const Case& c : cases) {
    Show();
    ASSERT_EQ(Execute(FindByTitle(Query(), kMoveTitle)).error,
              CommandBarErrorCode::kOk);
    MoveDestinationsResult result;
    result.status = c.status;
    // Even a non-empty list from a failed status is never rendered.
    result.destinations = {Destination("cloud-1", "Leaked")};
    env_->move_source->DeliverDestinations(std::move(result));
    const CommandBarSnapshot& picker = Latest();
    EXPECT_EQ(CountKind(picker, CommandBarItemKind::kMoveDestination), 0u);
    EXPECT_EQ(FindByTitle(picker, "Leaked"), nullptr);
    bool found = false;
    for (const CommandBarItem& item : picker.items) {
      found |= item.kind == CommandBarItemKind::kStatus &&
               item.disabled_reason == c.reason;
    }
    EXPECT_TRUE(found);
    // Choosing nothing is possible, and Back is always there.
    EXPECT_NE(FindKind(picker, CommandBarItemKind::kMoveBack), nullptr);
    service_->Hide();
    query_id_ = 0;
  }
}

TEST_F(MoveTabTest, NoAccessibleCloudSpaceSaysSo) {
  OpenPicker({});
  const CommandBarSnapshot& picker = Latest();
  bool found = false;
  for (const CommandBarItem& item : picker.items) {
    found |= item.disabled_reason == CommandBarDisabledReason::kNoMoveDestination;
  }
  EXPECT_TRUE(found);
}

TEST_F(MoveTabTest, BackReturnsToTheListAndSupersedesThePickerTokens) {
  OpenPicker({Destination("cloud-1", "Research")});
  const CommandBarItem* destination = FindByTitle(Latest(), "Research");
  const std::string destination_id = destination->id;
  const CommandBarItem* back = FindKind(Latest(), CommandBarItemKind::kMoveBack);
  ASSERT_NE(back, nullptr);
  EXPECT_EQ(Execute(back).error, CommandBarErrorCode::kOk);
  EXPECT_TRUE(service_->IsShowing());
  EXPECT_EQ(Latest().mode, CommandBarMode::kList);
  EXPECT_NE(FindByTitle(Latest(), kMoveTitle), nullptr);
  EXPECT_NE(FindKind(Latest(), CommandBarItemKind::kOpenTab), nullptr);
  EXPECT_GE(env_->move_source->stop_count, 1);
  EXPECT_EQ(service_->Execute(service_->show_id(), destination_id).error,
            CommandBarErrorCode::kInvalidItem);
  EXPECT_TRUE(env_->move_source->started.empty());
}

TEST_F(MoveTabTest, ALateListingAfterBackIsDropped) {
  Show();
  ASSERT_EQ(Execute(FindByTitle(Query(), kMoveTitle)).error,
            CommandBarErrorCode::kOk);
  ASSERT_EQ(Execute(FindKind(Latest(), CommandBarItemKind::kMoveBack)).error,
            CommandBarErrorCode::kOk);
  const size_t before = observer_.snapshots.size();
  env_->move_source->DeliverDestinations(
      Listing({Destination("cloud-1", "Research")}));
  // Nothing was published, and the list is still the list.
  EXPECT_EQ(observer_.snapshots.size(), before);
  EXPECT_EQ(FindByTitle(Latest(), "Research"), nullptr);
}

TEST_F(MoveTabTest, ASynchronousListingIsHandled) {
  Show();
  const CommandBarItem* entry = FindByTitle(Query(), kMoveTitle);
  env_->move_source->sync_destinations =
      Listing({Destination("cloud-1", "Research")});
  ASSERT_EQ(Execute(entry).error, CommandBarErrorCode::kOk);
  EXPECT_NE(FindByTitle(Latest(), "Research"), nullptr);
}

// ------------------------------------------------------------- Running

TEST_F(MoveTabTest, ChoosingADestinationStartsTheMoveWithEveryFence) {
  OpenPicker({Destination("cloud-1", "Research")});
  const CommandBarService::ExecuteResult result = Choose("Research");
  EXPECT_EQ(result.error, CommandBarErrorCode::kOk);

  // The bar stays open to show progress.
  EXPECT_TRUE(service_->IsShowing());
  EXPECT_EQ(host_.hide_count, 0);

  ASSERT_EQ(env_->move_source->started.size(), 1u);
  const MoveTabRequest& request = env_->move_source->started[0];
  EXPECT_FALSE(request.transfer_id.empty());
  EXPECT_EQ(request.source.tab_id, 7);
  EXPECT_EQ(request.source.url, kTabUrl);
  EXPECT_EQ(request.source_lease.product_space_id, "product-1");
  EXPECT_EQ(request.source_lease.principal_id, "principal");
  EXPECT_EQ(request.source_lease.epoch, 1u);
  EXPECT_EQ(request.source_lease.runtime_generation, 2u);
  EXPECT_EQ(request.destination_space_id, "cloud-1");
  EXPECT_EQ(request.destination_runtime_generation, 5u);
  EXPECT_EQ(request.destination_epoch, 3u);

  const CommandBarItem* progress = FindMoveState(Latest(), "creating");
  ASSERT_NE(progress, nullptr);
  EXPECT_FALSE(progress->enabled);
  // The picker's destinations are gone while the move runs.
  EXPECT_EQ(CountKind(Latest(), CommandBarItemKind::kMoveDestination), 0u);
}

TEST_F(MoveTabTest, TheMoveShowsCreatingConnectingOpeningAndReady) {
  OpenPicker({Destination("cloud-1", "Research")});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);

  env_->move_source->DeliverProgress(Progress(MoveTabState::kConnecting));
  const CommandBarItem* connecting = FindMoveState(Latest(), "connecting");
  ASSERT_NE(connecting, nullptr);
  EXPECT_NE(connecting->title.find("Research"), std::string::npos);
  EXPECT_NE(connecting->subtitle.find("stays open here"), std::string::npos);

  env_->move_source->DeliverProgress(Progress(MoveTabState::kOpening));
  const CommandBarItem* opening = FindMoveState(Latest(), "opening");
  ASSERT_NE(opening, nullptr);
  EXPECT_NE(opening->title.find("Research"), std::string::npos);

  // Destination ready, source close still in progress.
  env_->move_source->DeliverProgress(Progress(MoveTabState::kReady));
  const CommandBarItem* ready = FindMoveState(Latest(), "ready");
  ASSERT_NE(ready, nullptr);
  EXPECT_NE(ready->title.find("Research"), std::string::npos);
  EXPECT_NE(ready->subtitle.find("closing"), std::string::npos);
  // Not settled: only the transfer can finish it, so no Back yet.
  EXPECT_EQ(CountKind(Latest(), CommandBarItemKind::kMoveBack), 0u);

  env_->move_source->DeliverProgress(Progress(
      MoveTabState::kReady, MoveSourceState::kClosed, false, true));
  const CommandBarItem* done = FindMoveState(Latest(), "ready");
  ASSERT_NE(done, nullptr);
  EXPECT_NE(done->subtitle.find("this tab was closed"), std::string::npos);
  EXPECT_NE(FindKind(Latest(), CommandBarItemKind::kMoveBack), nullptr);
  // The bar itself never closed or activated anything.
  EXPECT_TRUE(env_->activated_tabs.empty());
  EXPECT_EQ(host_.hide_count, 0);
}

TEST_F(MoveTabTest, EveryProgressStateKeepsTheLimitsNoticeVisible) {
  OpenPicker({Destination("cloud-1", "Research")});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  EXPECT_TRUE(Mentions(Latest(), "Page state is not moved"));
  env_->move_source->DeliverProgress(Progress(MoveTabState::kOpening));
  EXPECT_TRUE(Mentions(Latest(), "Page state is not moved"));
  EXPECT_TRUE(Mentions(Latest(), "sign in"));
}

TEST_F(MoveTabTest, AFailedMoveRetainsTheSourceAndOffersOnlyBack) {
  OpenPicker({Destination("cloud-1", "Research")});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  MoveTabProgress failed = Progress(MoveTabState::kFailed,
                                    MoveSourceState::kOpen, false, true);
  failed.failure = CommandBarDisabledReason::kRuntimeReplaced;
  env_->move_source->DeliverProgress(failed);

  const CommandBarItem* row = FindMoveState(Latest(), "failed");
  ASSERT_NE(row, nullptr);
  EXPECT_NE(row->subtitle.find("This tab stays open here"),
            std::string::npos);
  EXPECT_EQ(row->disabled_reason, CommandBarDisabledReason::kRuntimeReplaced);
  EXPECT_NE(FindKind(Latest(), CommandBarItemKind::kMoveBack), nullptr);
  EXPECT_EQ(CountKind(Latest(), CommandBarItemKind::kMoveRetry), 0u);
  EXPECT_EQ(CountKind(Latest(), CommandBarItemKind::kMoveCancel), 0u);
  // The tab is untouched: the environment has no close operation at all, and
  // nothing was activated or hidden.
  EXPECT_TRUE(env_->HasTab(7));
  EXPECT_TRUE(env_->activated_tabs.empty());
}

TEST_F(MoveTabTest, AFailureWithAnUnknownSourceAsksTheUserToCheckTheTab) {
  OpenPicker({Destination("cloud-1", "Research")});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  env_->move_source->DeliverProgress(Progress(
      MoveTabState::kFailed, MoveSourceState::kUnknown, false, true));
  const CommandBarItem* row = FindMoveState(Latest(), "failed");
  ASSERT_NE(row, nullptr);
  EXPECT_NE(row->subtitle.find("Check this tab"), std::string::npos);
  // Without a source code the failure still has a stable one.
  EXPECT_EQ(row->disabled_reason, CommandBarDisabledReason::kMoveFailed);
}

TEST_F(MoveTabTest, AnUncertainMoveCanBeRetriedWithTheSameTransferId) {
  OpenPicker({Destination("cloud-1", "Research")});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  const std::string transfer_id = env_->move_source->started[0].transfer_id;

  env_->move_source->DeliverProgress(Progress(MoveTabState::kUncertain));
  EXPECT_NE(FindMoveState(Latest(), "uncertain"), nullptr);
  const CommandBarItem* retry =
      FindKind(Latest(), CommandBarItemKind::kMoveRetry);
  ASSERT_NE(retry, nullptr);
  EXPECT_EQ(CountKind(Latest(), CommandBarItemKind::kMoveBack), 0u);

  ASSERT_EQ(Execute(retry).error, CommandBarErrorCode::kOk);
  // The same transfer, resumed: no second Start.
  ASSERT_EQ(env_->move_source->retried_ids.size(), 1u);
  EXPECT_EQ(env_->move_source->retried_ids[0], transfer_id);
  EXPECT_EQ(env_->move_source->started.size(), 1u);
  EXPECT_NE(FindMoveState(Latest(), "retrying"), nullptr);
  // While the retry is in flight there is nothing to click twice.
  EXPECT_EQ(CountKind(Latest(), CommandBarItemKind::kMoveRetry), 0u);

  env_->move_source->DeliverProgress(Progress(MoveTabState::kOpening));
  EXPECT_NE(FindMoveState(Latest(), "opening"), nullptr);
  env_->move_source->DeliverProgress(Progress(
      MoveTabState::kReady, MoveSourceState::kClosed, false, true));
  EXPECT_NE(FindMoveState(Latest(), "ready"), nullptr);
}

TEST_F(MoveTabTest, ARetryableFailureOffersRetryNotBack) {
  OpenPicker({Destination("cloud-1", "Research")});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  env_->move_source->DeliverProgress(
      Progress(MoveTabState::kFailed, MoveSourceState::kOpen, true));
  EXPECT_NE(FindKind(Latest(), CommandBarItemKind::kMoveRetry), nullptr);
  EXPECT_EQ(CountKind(Latest(), CommandBarItemKind::kMoveBack), 0u);
}

TEST_F(MoveTabTest, CancelAsksTheSourceToCancelTheSameTransfer) {
  OpenPicker({Destination("cloud-1", "Research")});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  env_->move_source->DeliverProgress(Progress(MoveTabState::kOpening));
  const std::string transfer_id = env_->move_source->started[0].transfer_id;

  const CommandBarItem* cancel =
      FindKind(Latest(), CommandBarItemKind::kMoveCancel);
  ASSERT_NE(cancel, nullptr);
  ASSERT_EQ(Execute(cancel).error, CommandBarErrorCode::kOk);
  ASSERT_EQ(env_->move_source->cancelled_ids.size(), 1u);
  EXPECT_EQ(env_->move_source->cancelled_ids[0], transfer_id);
  EXPECT_NE(FindMoveState(Latest(), "cancelling"), nullptr);
  EXPECT_EQ(CountKind(Latest(), CommandBarItemKind::kMoveCancel), 0u);

  env_->move_source->DeliverProgress(Progress(MoveTabState::kCancelled));
  const CommandBarItem* cancelled = FindMoveState(Latest(), "cancelled");
  ASSERT_NE(cancelled, nullptr);
  EXPECT_NE(cancelled->subtitle.find("stays open here"), std::string::npos);
  EXPECT_NE(FindKind(Latest(), CommandBarItemKind::kMoveBack), nullptr);
}

TEST_F(MoveTabTest, CancelIsNotOfferedOnceTheDestinationIsReady) {
  OpenPicker({Destination("cloud-1", "Research")});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  const CommandBarItem* cancel =
      FindKind(Latest(), CommandBarItemKind::kMoveCancel);
  ASSERT_NE(cancel, nullptr);
  const std::string stale = cancel->id;
  env_->move_source->DeliverProgress(Progress(MoveTabState::kReady));
  EXPECT_EQ(CountKind(Latest(), CommandBarItemKind::kMoveCancel), 0u);
  EXPECT_EQ(service_->Execute(service_->show_id(), stale).error,
            CommandBarErrorCode::kInvalidItem);
  EXPECT_TRUE(env_->move_source->cancelled_ids.empty());
}

TEST_F(MoveTabTest, CancelAndBackStillWorkWhenTheLeaseFlipsToAnAgent) {
  OpenPicker({Destination("cloud-1", "Research")});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  env_->move_source->DeliverProgress(Progress(MoveTabState::kOpening));
  const CommandBarItem* cancel =
      FindKind(Latest(), CommandBarItemKind::kMoveCancel);
  env_->SetLease(Holder::kAgent, 2, TestTime(2000));
  // Narrowing a move is never refused: the user is not trapped in it.
  EXPECT_EQ(Execute(cancel).error, CommandBarErrorCode::kOk);
  EXPECT_EQ(env_->move_source->cancelled_ids.size(), 1u);
}

TEST_F(MoveTabTest, RetryIsRefusedWhenTheLeaseNoLongerPassesTheStrongCheck) {
  OpenPicker({Destination("cloud-1", "Research")});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  env_->move_source->DeliverProgress(Progress(MoveTabState::kUncertain));
  const CommandBarItem* retry =
      FindKind(Latest(), CommandBarItemKind::kMoveRetry);
  env_->SetLease(Holder::kHuman, 3, TestTime(2000));  // runtime replaced
  const CommandBarService::ExecuteResult result = Execute(retry);
  EXPECT_EQ(result.error, CommandBarErrorCode::kRowDisabled);
  EXPECT_EQ(result.disabled_reason, CommandBarDisabledReason::kRuntimeReplaced);
  EXPECT_TRUE(env_->move_source->retried_ids.empty());
}

TEST_F(MoveTabTest, ASettledMoveIsFinalAndLateReportsAreIgnored) {
  OpenPicker({Destination("cloud-1", "Research")});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  env_->move_source->DeliverProgress(Progress(
      MoveTabState::kReady, MoveSourceState::kClosed, false, true));
  env_->move_source->DeliverProgress(Progress(MoveTabState::kFailed));
  EXPECT_NE(FindMoveState(Latest(), "ready"), nullptr);
  EXPECT_EQ(FindMoveState(Latest(), "failed"), nullptr);
}

TEST_F(MoveTabTest, ALateEarlierPhaseDoesNotMoveTheShownStateBackwards) {
  OpenPicker({Destination("cloud-1", "Research")});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  env_->move_source->DeliverProgress(Progress(MoveTabState::kOpening));
  env_->move_source->DeliverProgress(Progress(MoveTabState::kConnecting));
  EXPECT_NE(FindMoveState(Latest(), "opening"), nullptr);
  EXPECT_EQ(FindMoveState(Latest(), "connecting"), nullptr);
}

TEST_F(MoveTabTest, ASynchronousProgressIsHandled) {
  OpenPicker({Destination("cloud-1", "Research")});
  env_->move_source->sync_progress = Progress(MoveTabState::kOpening);
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  EXPECT_NE(FindMoveState(Latest(), "opening"), nullptr);
}

// ------------------------------------------------------ Execute-time fences

TEST_F(MoveTabTest, AStrongCheckFailureAtDestinationClickStartsNothing) {
  struct Case {
    Holder holder;
    uint64_t generation;
    int64_t expires;
    CommandBarDisabledReason reason;
  };
  const Case cases[] = {
      {Holder::kAgent, 2, 2000, CommandBarDisabledReason::kAgentOwnsSpace},
      {Holder::kHuman, 3, 2000, CommandBarDisabledReason::kRuntimeReplaced},
      {Holder::kHuman, 2, 900, CommandBarDisabledReason::kLeaseExpired},
      {Holder::kUnowned, 2, 2000, CommandBarDisabledReason::kLeaseExpired},
  };
  for (const Case& c : cases) {
    OpenPicker({Destination("cloud-1", "Research")});
    const CommandBarItem* destination = FindByTitle(Latest(), "Research");
    env_->SetLease(c.holder, c.generation, TestTime(c.expires));
    const CommandBarService::ExecuteResult result = Execute(destination);
    EXPECT_EQ(result.error, CommandBarErrorCode::kRowDisabled);
    EXPECT_EQ(result.disabled_reason, c.reason);
    EXPECT_TRUE(env_->move_source->started.empty());
    service_->Hide();
    query_id_ = 0;
    env_->SetLease(Holder::kHuman, 2, TestTime(2000));
  }
}

TEST_F(MoveTabTest, ADestinationLeaseThatExpiredBeforeTheClickIsRefused) {
  OpenPicker({Destination("cloud-1", "Research")});
  const CommandBarItem* destination = FindByTitle(Latest(), "Research");
  ASSERT_TRUE(destination->enabled);
  // Time passes: the destination's lease (t2000) is now expired, while the
  // source Space's own lease is renewed.
  env_->facts.now = TestTime(2500);
  env_->SetLease(Holder::kHuman, 2, TestTime(3000));
  const CommandBarService::ExecuteResult result = Execute(destination);
  EXPECT_EQ(result.error, CommandBarErrorCode::kRowDisabled);
  EXPECT_EQ(result.disabled_reason,
            CommandBarDisabledReason::kDestinationNotControlled);
  EXPECT_TRUE(env_->move_source->started.empty());
  // The picker now renders it disabled.
  EXPECT_FALSE(FindByTitle(Latest(), "Research")->enabled);
}

TEST_F(MoveTabTest, ATabThatNavigatedAfterThePickerOpenedIsNeverMoved) {
  OpenPicker({Destination("cloud-1", "Research")});
  const CommandBarItem* destination = FindByTitle(Latest(), "Research");
  env_->current_tab->url = "https://elsewhere.example/";
  const CommandBarService::ExecuteResult result = Execute(destination);
  EXPECT_EQ(result.error, CommandBarErrorCode::kTargetGone);
  EXPECT_TRUE(env_->move_source->started.empty());
  // Back to the list: the stale offer is gone.
  EXPECT_EQ(Latest().mode, CommandBarMode::kList);
}

TEST_F(MoveTabTest, ATabThatClosedAfterThePickerOpenedIsNeverMoved) {
  OpenPicker({Destination("cloud-1", "Research")});
  const CommandBarItem* destination = FindByTitle(Latest(), "Research");
  env_->current_tab.reset();
  EXPECT_EQ(Execute(destination).error, CommandBarErrorCode::kTargetGone);
  EXPECT_TRUE(env_->move_source->started.empty());
}

TEST_F(MoveTabTest, ADifferentActiveTabAfterThePickerOpenedIsNeverMoved) {
  OpenPicker({Destination("cloud-1", "Research")});
  const CommandBarItem* destination = FindByTitle(Latest(), "Research");
  env_->current_tab->tab_id = 8;
  EXPECT_EQ(Execute(destination).error, CommandBarErrorCode::kTargetGone);
  EXPECT_TRUE(env_->move_source->started.empty());
}

TEST_F(MoveTabTest, ForgedAndInformationalRowsDoNothing) {
  OpenPicker({Destination("cloud-1", "Research")});
  EXPECT_EQ(service_->Execute(service_->show_id(), "forged").error,
            CommandBarErrorCode::kInvalidItem);
  const CommandBarItem* header = FindKind(Latest(), CommandBarItemKind::kStatus);
  ASSERT_NE(header, nullptr);
  EXPECT_EQ(Execute(header).error, CommandBarErrorCode::kRowDisabled);
  EXPECT_TRUE(env_->move_source->started.empty());
}

TEST_F(MoveTabTest, ANewMoveCannotStartWhileOneRuns) {
  OpenPicker({Destination("cloud-1", "Research")});
  const CommandBarItem* destination = FindByTitle(Latest(), "Research");
  const std::string destination_id = destination->id;
  ASSERT_EQ(Execute(destination).error, CommandBarErrorCode::kOk);
  EXPECT_EQ(service_->Execute(service_->show_id(), destination_id).error,
            CommandBarErrorCode::kInvalidItem);
  EXPECT_EQ(env_->move_source->started.size(), 1u);
}

TEST_F(MoveTabTest, AWindowThatIsNoLongerASpaceWindowEndsTheBar) {
  OpenPicker({Destination("cloud-1", "Research")});
  const CommandBarItem* destination = FindByTitle(Latest(), "Research");
  env_->current_space.reset();
  EXPECT_EQ(Execute(destination).error, CommandBarErrorCode::kWindowGone);
  EXPECT_FALSE(service_->IsShowing());
  EXPECT_TRUE(env_->move_source == nullptr);
}

// ------------------------------------------------------ Lifetime and ids

TEST_F(MoveTabTest, ClosingTheBarStopsTheSourceAndDropsLateResults) {
  OpenPicker({Destination("cloud-1", "Research")});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  FakeMoveTabSource* source = env_->move_source;
  ASSERT_NE(source, nullptr);
  service_->Hide();
  EXPECT_EQ(env_->move_sources_destroyed, 1);
  EXPECT_EQ(env_->move_source, nullptr);
  // A late report of the finished show changes nothing.
  const size_t before = observer_.snapshots.size();
  env_->last_move_progress_callback.Run(Progress(MoveTabState::kOpening));
  EXPECT_EQ(observer_.snapshots.size(), before);
  // Closing never cancelled the transfer the server accepted.
  EXPECT_EQ(observer_.reset_count, 1);
}

TEST_F(MoveTabTest, EverySourceIsStoppedAndDestroyedWithItsShow) {
  Show();
  EXPECT_EQ(env_->move_sources_created, 1);
  service_->Hide();
  EXPECT_EQ(env_->move_sources_destroyed, 1);
  Show();
  EXPECT_EQ(env_->move_sources_created, 2);
}

TEST_F(MoveTabTest, ALateProgressAfterAReshowIsDropped) {
  OpenPicker({Destination("cloud-1", "Research")});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  MoveTabSource::ProgressCallback old_callback =
      env_->last_move_progress_callback;
  service_->Hide();
  query_id_ = 0;
  Show();
  Query();
  const size_t before = observer_.snapshots.size();
  old_callback.Run(Progress(MoveTabState::kReady, MoveSourceState::kClosed,
                            false, true));
  EXPECT_EQ(observer_.snapshots.size(), before);
  EXPECT_EQ(Latest().mode, CommandBarMode::kList);
}

TEST_F(MoveTabTest, ReopeningStartsInTheListNotInThePicker) {
  OpenPicker({Destination("cloud-1", "Research")});
  service_->Hide();
  query_id_ = 0;
  Show();
  EXPECT_EQ(Query().mode, CommandBarMode::kList);
  EXPECT_NE(FindByTitle(Latest(), kMoveTitle), nullptr);
}

TEST_F(MoveTabTest, TheSameTabAndDestinationResumeTheSameTransferAcrossShows) {
  OpenPicker({Destination("cloud-1", "Research"), Destination("cloud-2", "Other")});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  const std::string first = env_->move_source->started[0].transfer_id;
  env_->move_source->DeliverProgress(Progress(MoveTabState::kUncertain));
  service_->Hide();
  query_id_ = 0;

  // Reopen, pick the same tab and destination: the same transfer id.
  OpenPicker({Destination("cloud-1", "Research"), Destination("cloud-2", "Other")});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  ASSERT_EQ(env_->move_source->started.size(), 1u);
  EXPECT_EQ(env_->move_source->started[0].transfer_id, first);
  service_->Hide();
  query_id_ = 0;

  // A different destination is a different move.
  OpenPicker({Destination("cloud-1", "Research"), Destination("cloud-2", "Other")});
  ASSERT_EQ(Choose("Other").error, CommandBarErrorCode::kOk);
  EXPECT_NE(env_->move_source->started[0].transfer_id, first);
}

TEST_F(MoveTabTest, ASettledMoveNeverReusesItsTransferId) {
  OpenPicker({Destination("cloud-1", "Research")});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  const std::string first = env_->move_source->started[0].transfer_id;
  env_->move_source->DeliverProgress(Progress(
      MoveTabState::kFailed, MoveSourceState::kOpen, false, true));
  service_->Hide();
  query_id_ = 0;

  OpenPicker({Destination("cloud-1", "Research")});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  EXPECT_NE(env_->move_source->started[0].transfer_id, first);
}

TEST_F(MoveTabTest, ANavigatedTabIsANewMoveWithANewTransferId) {
  OpenPicker({Destination("cloud-1", "Research")});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  const std::string first = env_->move_source->started[0].transfer_id;
  env_->move_source->DeliverProgress(Progress(MoveTabState::kUncertain));
  service_->Hide();
  query_id_ = 0;

  env_->current_tab->url = "https://docs.example/other";
  OpenPicker({Destination("cloud-1", "Research")});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  EXPECT_NE(env_->move_source->started[0].transfer_id, first);
  EXPECT_EQ(env_->move_source->started[0].source.url,
            "https://docs.example/other");
}

// The server compares the source runtime generation when a transfer id comes
// back, and answers a different one with an idempotency conflict. A replaced
// source runtime therefore must not reuse the old id.
TEST_F(MoveTabTest, AReplacedSourceRuntimeIsANewMoveWithANewTransferId) {
  OpenPicker({Destination("cloud-1", "Research")});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  const std::string first = env_->move_source->started[0].transfer_id;
  EXPECT_EQ(env_->move_source->started[0].source_lease.runtime_generation, 2u);
  env_->move_source->DeliverProgress(Progress(MoveTabState::kUncertain));
  service_->Hide();
  query_id_ = 0;

  // The source Space's runtime was replaced; the window is re-bound and the
  // lease re-applied at the new generation.
  env_->Pair(3);
  env_->SetLease(Holder::kHuman, 3, TestTime(2000));
  OpenPicker({Destination("cloud-1", "Research")});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  ASSERT_EQ(env_->move_source->started.size(), 1u);
  EXPECT_NE(env_->move_source->started[0].transfer_id, first)
      << "the old id would be re-sent with a different source generation";
  EXPECT_EQ(env_->move_source->started[0].source_lease.runtime_generation, 3u);
}

TEST_F(MoveTabTest, AReplacedDestinationRuntimeIsANewMoveWithANewTransferId) {
  OpenPicker({Destination("cloud-1", "Research")});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  const std::string first = env_->move_source->started[0].transfer_id;
  env_->move_source->DeliverProgress(Progress(MoveTabState::kUncertain));
  service_->Hide();
  query_id_ = 0;

  MoveDestination replaced = Destination("cloud-1", "Research");
  replaced.runtime_generation = 6;
  replaced.lease_runtime_generation = 6;
  OpenPicker({replaced});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  ASSERT_EQ(env_->move_source->started.size(), 1u);
  EXPECT_NE(env_->move_source->started[0].transfer_id, first);
  EXPECT_EQ(env_->move_source->started[0].destination_runtime_generation, 6u);
}

// A takeover changes the lease epoch, not the transfer: the same id resumes.
TEST_F(MoveTabTest, ANewLeaseEpochAtTheSameGenerationStillResumesTheTransfer) {
  OpenPicker({Destination("cloud-1", "Research")});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  const std::string first = env_->move_source->started[0].transfer_id;
  env_->move_source->DeliverProgress(Progress(MoveTabState::kUncertain));
  service_->Hide();
  query_id_ = 0;

  env_->SetLease(Holder::kHuman, 2, TestTime(2000));
  env_->facts.lease->epoch = 9;
  OpenPicker({Destination("cloud-1", "Research")});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  EXPECT_EQ(env_->move_source->started[0].transfer_id, first);
  EXPECT_EQ(env_->move_source->started[0].source_lease.epoch, 9u);
}

TEST_F(MoveTabTest, MoveNeverTouchesTheOtherRowFamiliesOrFocus) {
  OpenPicker({Destination("cloud-1", "Research")});
  ASSERT_EQ(Choose("Research").error, CommandBarErrorCode::kOk);
  env_->move_source->DeliverProgress(Progress(MoveTabState::kOpening));
  env_->move_source->DeliverProgress(Progress(
      MoveTabState::kReady, MoveSourceState::kClosed, false, true));
  // No Space was switched or created, no tab activated, no URL opened here,
  // and the host was never asked to take focus or close.
  EXPECT_TRUE(env_->activated_spaces.empty());
  EXPECT_EQ(env_->created_local_spaces, 0);
  EXPECT_TRUE(env_->activated_tabs.empty());
  EXPECT_TRUE(env_->opened_urls.empty());
  EXPECT_EQ(host_.focus_count, 0);
  EXPECT_EQ(host_.hide_count, 0);
}

}  // namespace cloud_chrome::command_bar
