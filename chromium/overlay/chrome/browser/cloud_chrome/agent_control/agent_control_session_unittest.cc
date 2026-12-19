// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/agent_control/agent_control_session.h"

#include <string>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/test/bind.h"
#include "base/test/task_environment.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::agent_control {
namespace {

class FakeBackend : public AgentControlBackend {
 public:
  void RequestTakeover() override { calls.push_back("takeover"); }
  void RequestHandBack() override { calls.push_back("handback"); }
  void RequestStop() override { calls.push_back("stop"); }
  void ReportWindow(bool watching, bool reduced_motion) override {
    reports.push_back({watching, reduced_motion});
  }
  void ReportPresented(const std::string& action_id) override {
    presented.push_back(action_id);
  }

  std::vector<std::string> calls;
  std::vector<std::pair<bool, bool>> reports;
  std::vector<std::string> presented;
};

class RecordingObserver : public AgentControlSession::Observer {
 public:
  void OnPresentationChanged(const Presentation& presentation) override {
    presentations.push_back(presentation);
  }
  void OnCursorTarget(const CursorTarget& target) override {
    targets.push_back(target);
  }
  std::vector<Presentation> presentations;
  std::vector<CursorTarget> targets;
};

ControlView View(uint64_t sequence, Phase phase) {
  ControlView view;
  view.space_id = "space";
  view.sequence = sequence;
  view.phase = phase;
  view.lease_epoch = 4;
  view.runtime_generation = 1;
  view.task_name = u"Book the 9am train";
  return view;
}

class AgentControlSessionTest : public testing::Test {
 protected:
  AgentControlSessionTest() : session_("space") {
    auto backend = std::make_unique<FakeBackend>();
    backend_ = backend.get();
    session_.SetBackend(std::move(backend));
    session_.AddObserver(&observer_);
  }
  ~AgentControlSessionTest() override { session_.RemoveObserver(&observer_); }

  void Feed(uint64_t sequence, Phase phase,
            ViewSource source = ViewSource::kPoll) {
    session_.OnControlView(View(sequence, phase), source);
  }

  base::test::TaskEnvironment task_environment_{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  AgentControlSession session_;
  raw_ptr<FakeBackend> backend_ = nullptr;
  RecordingObserver observer_;
};

// The five states of the state machine, as the bar shows them.
// The service files a session under its Space id before any view arrived.
TEST_F(AgentControlSessionTest, KnowsItsSpaceBeforeTheFirstView) {
  EXPECT_EQ("space", session_.space_id());
  Feed(1, Phase::kAgent);
  EXPECT_EQ("space", session_.space_id());
}

TEST_F(AgentControlSessionTest, AgentInControl) {
  Feed(1, Phase::kAgent);
  EXPECT_EQ(session_.phase(), Phase::kAgent);
  EXPECT_TRUE(session_.presentation().glow_visible);
  EXPECT_EQ(session_.presentation().primary, PrimaryAction::kTakeOver);
  EXPECT_TRUE(session_.presentation().primary_enabled);
}

TEST_F(AgentControlSessionTest, TakeoverRequestedThenPersonOnlyWhenTheAgentStopped) {
  Feed(1, Phase::kAgent);
  session_.Takeover();
  EXPECT_EQ(backend_->calls, std::vector<std::string>{"takeover"});
  // Pressed, not confirmed: the bar does not say the person is in control.
  EXPECT_EQ(session_.pending_request(), PendingRequest::kTakeover);
  EXPECT_EQ(session_.presentation().status.find(u"You are in control"),
            std::u16string::npos);

  Feed(2, Phase::kTakeoverRequested);
  EXPECT_EQ(session_.pending_request(), PendingRequest::kNone);
  EXPECT_EQ(session_.presentation().status.find(u"You are in control"),
            std::u16string::npos);
  EXPECT_TRUE(session_.presentation().glow_visible);

  Feed(3, Phase::kPerson);
  EXPECT_EQ(session_.presentation().status, u"You are in control");
  EXPECT_FALSE(session_.presentation().glow_visible);
  EXPECT_EQ(session_.presentation().primary, PrimaryAction::kHandBack);
}

TEST_F(AgentControlSessionTest, ClickInFlightThenPersonKeepsTheNote) {
  Feed(1, Phase::kAgent);
  session_.Takeover();
  Feed(2, Phase::kClickInFlight);
  EXPECT_NE(session_.presentation().status.find(u"click is still finishing"),
            std::u16string::npos);
  EXPECT_FALSE(session_.presentation().primary_enabled);
  ControlView person = View(3, Phase::kPerson);
  person.click_was_in_flight = true;
  session_.OnControlView(person, ViewSource::kPoll);
  EXPECT_EQ(session_.presentation().status, u"You are in control");
  EXPECT_NE(session_.presentation().detail.find(u"click was already under way"),
            std::u16string::npos);
}

TEST_F(AgentControlSessionTest, HandBackThenTheAgentMustLookAgain) {
  Feed(1, Phase::kPerson);
  session_.HandBack();
  EXPECT_EQ(backend_->calls, std::vector<std::string>{"handback"});
  EXPECT_EQ(session_.pending_request(), PendingRequest::kHandBack);
  EXPECT_NE(session_.presentation().status.find(u"Handing control back"),
            std::u16string::npos);
  ControlView handed = View(2, Phase::kHandedBack);
  handed.snapshot_required = true;
  session_.OnControlView(handed, ViewSource::kPoll);
  EXPECT_EQ(session_.pending_request(), PendingRequest::kNone);
  EXPECT_EQ(session_.presentation().status, u"Agent is in control");
  EXPECT_NE(session_.presentation().detail.find(u"look at the page again"),
            std::u16string::npos);
  EXPECT_TRUE(session_.presentation().glow_visible);
  // After a successful look the agent is simply in control again.
  Feed(3, Phase::kAgent);
  EXPECT_EQ(session_.presentation().primary, PrimaryAction::kTakeOver);
}

TEST_F(AgentControlSessionTest, RequestsThatMakeNoSenseAreIgnored) {
  session_.Takeover();  // No view yet.
  session_.HandBack();
  session_.Stop();
  Feed(1, Phase::kAgent);
  session_.HandBack();  // The agent is in control, nothing to hand back.
  Feed(2, Phase::kTakeoverRequested);
  session_.Takeover();  // Already asked.
  Feed(3, Phase::kPerson);
  session_.Takeover();  // The person is in control already.
  EXPECT_TRUE(backend_->calls.empty());
}

TEST_F(AgentControlSessionTest, StopWorksInEveryPhaseWithASession) {
  Feed(1, Phase::kPerson);
  session_.Stop();
  EXPECT_EQ(backend_->calls, std::vector<std::string>{"stop"});
  EXPECT_FALSE(session_.presentation().stop_enabled);
  session_.Stop();  // Not twice.
  EXPECT_EQ(backend_->calls.size(), 1u);
  Feed(2, Phase::kNone);
  EXPECT_EQ(session_.pending_request(), PendingRequest::kNone);
  EXPECT_FALSE(session_.presentation().bar_visible);
}

TEST_F(AgentControlSessionTest, ShortcutTogglesTakeOverAndHandBack) {
  EXPECT_FALSE(session_.ToggleTakeover());
  Feed(1, Phase::kAgent);
  EXPECT_TRUE(session_.ToggleTakeover());
  Feed(2, Phase::kPerson);
  EXPECT_TRUE(session_.ToggleTakeover());
  EXPECT_EQ(backend_->calls,
            (std::vector<std::string>{"takeover", "handback"}));
  Feed(3, Phase::kHandedBack);
  EXPECT_TRUE(session_.ToggleTakeover());
  Feed(4, Phase::kTakeoverRequested);
  EXPECT_FALSE(session_.ToggleTakeover());
}

TEST_F(AgentControlSessionTest, AFailedRequestShowsAMessageThatFades) {
  Feed(1, Phase::kAgent);
  session_.Takeover();
  session_.OnRequestFinished(RequestKind::kTakeover,
                             u"Could not take over: control changed, try again");
  EXPECT_EQ(session_.pending_request(), PendingRequest::kNone);
  EXPECT_EQ(session_.presentation().detail,
            u"Could not take over: control changed, try again");
  EXPECT_TRUE(session_.presentation().primary_enabled);
  task_environment_.FastForwardBy(AgentControlSession::kErrorLifetime +
                                  base::Seconds(1));
  EXPECT_EQ(session_.presentation().detail, u"Book the 9am train");
}

TEST_F(AgentControlSessionTest, ObserversSeeOnlyRealChanges) {
  Feed(1, Phase::kAgent);
  const size_t count = observer_.presentations.size();
  EXPECT_GE(count, 1u);
  Feed(1, Phase::kAgent);  // Same sequence: nothing.
  ControlView same_look = View(2, Phase::kAgent);
  session_.OnControlView(same_look, ViewSource::kPoll);  // New sequence, same look.
  EXPECT_EQ(observer_.presentations.size(), count);
}

TEST_F(AgentControlSessionTest, CursorTargetsGoToObservers) {
  Feed(1, Phase::kAgent);
  ControlView view = View(2, Phase::kAgent);
  AgentAction action;
  action.action_id = "a1";
  action.kind = ActionKind::kClick;
  action.label = u"Clicking Continue";
  ActionPosition position;
  position.x = 10;
  position.y = 20;
  action.position = position;
  view.action = action;
  session_.OnControlView(view, ViewSource::kPoll);
  ASSERT_EQ(observer_.targets.size(), 1u);
  EXPECT_EQ(observer_.targets[0].action_id, "a1");
  session_.CursorPresented("a1");
  EXPECT_EQ(backend_->presented, std::vector<std::string>{"a1"});
  session_.CursorPresented("");
  EXPECT_EQ(backend_->presented.size(), 1u);
}

TEST_F(AgentControlSessionTest, PhaseCallbackRunsOnPhaseChangesOnly) {
  std::vector<Phase> seen;
  auto subscription = session_.RegisterOnPhaseChanged(
      base::BindLambdaForTesting([&](Phase phase) { seen.push_back(phase); }));
  Feed(1, Phase::kAgent);
  Feed(2, Phase::kAgent);
  Feed(3, Phase::kTakeoverRequested);
  EXPECT_EQ(seen, (std::vector<Phase>{Phase::kAgent, Phase::kTakeoverRequested}));
}

TEST_F(AgentControlSessionTest, WindowsReportWatchingAndReducedMotion) {
  int window_a = 0, window_b = 0;
  session_.SetWindowState(&window_a, true, false);
  ASSERT_FALSE(backend_->reports.empty());
  EXPECT_EQ(backend_->reports.back(), std::make_pair(true, false));
  // A second visible window changes nothing.
  const size_t count = backend_->reports.size();
  session_.SetWindowState(&window_b, true, false);
  EXPECT_EQ(backend_->reports.size(), count);
  // One window with reduced motion: the agent is never held up for a glide.
  session_.SetWindowState(&window_b, true, true);
  EXPECT_EQ(backend_->reports.back(), std::make_pair(true, true));
  // Both covered or minimised: nobody watches.
  session_.SetWindowState(&window_a, false, false);
  session_.SetWindowState(&window_b, false, true);
  EXPECT_EQ(backend_->reports.back().first, false);
  // A closed window stops counting.
  session_.SetWindowState(&window_a, true, false);
  EXPECT_EQ(backend_->reports.back(), std::make_pair(true, true));
  session_.RemoveWindow(&window_b);
  EXPECT_EQ(backend_->reports.back(), std::make_pair(true, false));
  session_.RemoveWindow(&window_a);
  EXPECT_EQ(backend_->reports.back().first, false);
}

TEST_F(AgentControlSessionTest, ARepeatedReportKeepsTheWindowAliveOnTheServer) {
  int window = 0;
  session_.SetWindowState(&window, true, false);
  const size_t count = backend_->reports.size();
  task_environment_.FastForwardBy(AgentControlSession::kReportInterval * 3 +
                                  base::Seconds(1));
  EXPECT_EQ(backend_->reports.size(), count + 3);
  // Nothing repeats for a window nobody can see.
  session_.SetWindowState(&window, false, false);
  const size_t after_hidden = backend_->reports.size();
  task_environment_.FastForwardBy(base::Seconds(30));
  EXPECT_EQ(backend_->reports.size(), after_hidden);
}

TEST_F(AgentControlSessionTest, TheServerLearnsAboutTheWindowsWhenAnAgentShowsUp) {
  int window = 0;
  session_.SetWindowState(&window, true, false);
  const size_t count = backend_->reports.size();
  Feed(1, Phase::kAgent);
  EXPECT_EQ(backend_->reports.size(), count + 1);
}

TEST_F(AgentControlSessionTest, ALostConnectionIsRemembered) {
  EXPECT_FALSE(session_.connection_lost());
  session_.OnConnectionLost();
  EXPECT_TRUE(session_.connection_lost());
}

}  // namespace
}  // namespace cloud_chrome::agent_control
