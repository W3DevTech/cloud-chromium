// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/agent_control/control_view_tracker.h"

#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::agent_control {
namespace {

ControlView View(uint64_t sequence,
                 Phase phase = Phase::kAgent,
                 uint64_t generation = 1) {
  ControlView view;
  view.space_id = "space";
  view.sequence = sequence;
  view.phase = phase;
  view.runtime_generation = generation;
  view.lease_epoch = 3;
  return view;
}

AgentAction Click(const std::string& id,
                  std::optional<ActionPosition> position,
                  bool finished = false) {
  AgentAction action;
  action.action_id = id;
  action.kind = ActionKind::kClick;
  action.label = u"Clicking Continue";
  action.position = position;
  if (finished) {
    action.finished_at_ms = 5;
    action.outcome = "applied";
  }
  return action;
}

ActionPosition At(double x, double y) {
  ActionPosition position;
  position.x = x;
  position.y = y;
  return position;
}

TEST(ControlViewTrackerTest, TakesTheFirstViewAndOnlyNewerOnesFromRequests) {
  ControlViewTracker tracker("space");
  EXPECT_FALSE(tracker.has_view());
  EXPECT_TRUE(tracker.Update(View(5), ViewSource::kRequest));
  EXPECT_TRUE(tracker.has_view());
  EXPECT_FALSE(tracker.Update(View(5, Phase::kPerson), ViewSource::kRequest));
  EXPECT_FALSE(tracker.Update(View(4, Phase::kPerson), ViewSource::kRequest));
  EXPECT_EQ(tracker.view().phase, Phase::kAgent);
  EXPECT_TRUE(tracker.Update(View(6, Phase::kPerson), ViewSource::kRequest));
  EXPECT_EQ(tracker.view().phase, Phase::kPerson);
}

TEST(ControlViewTrackerTest, APollAnswerIsCurrentEvenWithALowerSequence) {
  // A control plane that was restarted may count from a lower number again.
  ControlViewTracker tracker("space");
  tracker.Update(View(50), ViewSource::kPoll);
  EXPECT_TRUE(tracker.Update(View(3, Phase::kPerson), ViewSource::kPoll));
  EXPECT_EQ(tracker.view().phase, Phase::kPerson);
  // The same sequence again is no change.
  EXPECT_FALSE(tracker.Update(View(3, Phase::kPerson), ViewSource::kPoll));
}

TEST(ControlViewTrackerTest, OtherSpacesAreIgnored) {
  ControlViewTracker tracker("space");
  ControlView other = View(1);
  other.space_id = "other";
  EXPECT_FALSE(tracker.Update(other, ViewSource::kPoll));
  EXPECT_FALSE(tracker.has_view());
}

TEST(ControlViewTrackerTest, AnOlderRuntimeIsIgnoredANewerOneResets) {
  ControlViewTracker tracker("space");
  tracker.Update(View(10, Phase::kAgent, 2), ViewSource::kPoll);
  EXPECT_FALSE(tracker.Update(View(11, Phase::kPerson, 1), ViewSource::kPoll));
  EXPECT_EQ(tracker.view().runtime_generation, 2u);
  // A new runtime: the first view of it counts whatever its sequence.
  EXPECT_TRUE(tracker.Update(View(1, Phase::kNone, 3), ViewSource::kRequest));
  EXPECT_EQ(tracker.view().runtime_generation, 3u);
  EXPECT_EQ(tracker.view().phase, Phase::kNone);
}

TEST(ControlViewTrackerTest, CursorTargetAppearsOnceForANewAction) {
  ControlViewTracker tracker("space");
  tracker.Update(View(1), ViewSource::kPoll);
  EXPECT_FALSE(tracker.TakeCursorTarget().has_value());

  ControlView view = View(2);
  view.action = Click("a1", At(100, 200));
  tracker.Update(view, ViewSource::kPoll);
  auto target = tracker.TakeCursorTarget();
  ASSERT_TRUE(target.has_value());
  EXPECT_EQ(target->action_id, "a1");
  EXPECT_EQ(target->label, u"Clicking Continue");
  EXPECT_DOUBLE_EQ(target->position.x, 100);
  EXPECT_FALSE(target->already_finished);
  // Taken once.
  EXPECT_FALSE(tracker.TakeCursorTarget().has_value());

  // The same action in a later view (it finished) does not move the cursor again.
  view = View(3);
  view.action = Click("a1", At(100, 200), /*finished=*/true);
  tracker.Update(view, ViewSource::kPoll);
  EXPECT_FALSE(tracker.TakeCursorTarget().has_value());

  // The next action does.
  view = View(4);
  view.action = Click("a2", At(10, 20));
  tracker.Update(view, ViewSource::kPoll);
  target = tracker.TakeCursorTarget();
  ASSERT_TRUE(target.has_value());
  EXPECT_EQ(target->action_id, "a2");
}

TEST(ControlViewTrackerTest, ThePositionMayArriveAfterTheAction) {
  ControlViewTracker tracker("space");
  tracker.Update(View(1), ViewSource::kPoll);
  ControlView view = View(2);
  view.action = Click("a1", std::nullopt);
  tracker.Update(view, ViewSource::kPoll);
  EXPECT_FALSE(tracker.TakeCursorTarget().has_value());
  view = View(3);
  view.action = Click("a1", At(7, 8));
  tracker.Update(view, ViewSource::kPoll);
  auto target = tracker.TakeCursorTarget();
  ASSERT_TRUE(target.has_value());
  EXPECT_DOUBLE_EQ(target->position.y, 8);
}

TEST(ControlViewTrackerTest, AFastClickThatIsAlreadyFinishedStillShows) {
  ControlViewTracker tracker("space");
  tracker.Update(View(1), ViewSource::kPoll);
  ControlView view = View(2);
  view.action = Click("a1", At(1, 2), /*finished=*/true);
  tracker.Update(view, ViewSource::kPoll);
  auto target = tracker.TakeCursorTarget();
  ASSERT_TRUE(target.has_value());
  EXPECT_TRUE(target->already_finished);
}

TEST(ControlViewTrackerTest, AnOldFinishedActionInTheFirstViewIsNotReplayed) {
  ControlViewTracker tracker("space");
  ControlView view = View(9);
  view.action = Click("old", At(1, 2), /*finished=*/true);
  tracker.Update(view, ViewSource::kPoll);
  EXPECT_FALSE(tracker.TakeCursorTarget().has_value());
  // But a running action in the first view is shown.
  ControlViewTracker other("space");
  view.action = Click("running", At(1, 2));
  other.Update(view, ViewSource::kPoll);
  EXPECT_TRUE(other.TakeCursorTarget().has_value());
}

TEST(ControlViewTrackerTest, NoCursorWhileThePersonIsInControl) {
  ControlViewTracker tracker("space");
  tracker.Update(View(1), ViewSource::kPoll);
  ControlView view = View(2, Phase::kPerson);
  view.action = Click("a1", At(1, 2));
  tracker.Update(view, ViewSource::kPoll);
  EXPECT_FALSE(tracker.TakeCursorTarget().has_value());
}

TEST(ControlViewTrackerTest, ASessionThatStartsAgainShowsItsFirstAction) {
  ControlViewTracker tracker("space");
  ControlView view = View(1);
  view.action = Click("a1", At(1, 2));
  tracker.Update(view, ViewSource::kPoll);
  EXPECT_TRUE(tracker.TakeCursorTarget().has_value());
  tracker.Update(View(2, Phase::kNone), ViewSource::kPoll);
  view = View(3);
  view.action = Click("a1", At(1, 2));
  tracker.Update(view, ViewSource::kPoll);
  EXPECT_TRUE(tracker.TakeCursorTarget().has_value());
}

}  // namespace
}  // namespace cloud_chrome::agent_control
