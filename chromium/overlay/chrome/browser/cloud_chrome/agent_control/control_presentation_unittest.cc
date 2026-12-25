// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/agent_control/control_presentation.h"

#include <limits>

#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::agent_control {
namespace {

ControlView ViewIn(Phase phase) {
  ControlView view;
  view.space_id = "space";
  view.phase = phase;
  view.sequence = 1;
  view.task_name = u"Book the 9am train";
  return view;
}

TEST(PresentationTest, NoSessionShowsNothing) {
  const Presentation p = Present(ViewIn(Phase::kNone), PendingRequest::kNone, u"");
  EXPECT_FALSE(p.bar_visible);
  EXPECT_FALSE(p.glow_visible);
  EXPECT_FALSE(p.cursor_allowed);
  EXPECT_EQ(p.primary, PrimaryAction::kNone);
}

TEST(PresentationTest, ProfileAndWhyThePersonHasTheSpace) {
  ControlView view = ViewIn(Phase::kPerson);
  view.profile = u"Work";
  view.person_note = u"The agent asked you to take over";
  const Presentation person = Present(view, PendingRequest::kNone, u"");
  EXPECT_EQ(u"Work", person.profile);
  EXPECT_EQ(view.person_note, person.detail);
  EXPECT_EQ(u"Failed", Present(view, PendingRequest::kNone, u"Failed").detail);
  view.phase = Phase::kAgent;
  const Presentation agent = Present(view, PendingRequest::kNone, u"");
  EXPECT_EQ(u"Work", agent.profile);
  EXPECT_EQ(view.task_name, agent.detail);
}

TEST(PresentationTest, AgentInControlGlowsAndOffersTakeOver) {
  const Presentation p = Present(ViewIn(Phase::kAgent), PendingRequest::kNone, u"");
  EXPECT_TRUE(p.bar_visible);
  EXPECT_TRUE(p.glow_visible);
  EXPECT_TRUE(p.cursor_allowed);
  EXPECT_EQ(p.status, u"Agent is in control");
  EXPECT_EQ(p.detail, u"Book the 9am train");
  EXPECT_EQ(p.primary, PrimaryAction::kTakeOver);
  EXPECT_TRUE(p.primary_enabled);
  EXPECT_TRUE(p.stop_enabled);
}

TEST(PresentationTest, TakeoverRequestedDoesNotSayThePersonIsInControl) {
  const Presentation p =
      Present(ViewIn(Phase::kTakeoverRequested), PendingRequest::kNone, u"");
  EXPECT_NE(p.status.find(u"Taking over"), std::u16string::npos);
  EXPECT_EQ(p.status.find(u"You are in control"), std::u16string::npos);
  EXPECT_EQ(p.primary, PrimaryAction::kTakeOver);
  EXPECT_FALSE(p.primary_enabled);
  // The agent has not stopped yet: the glow and the cursor stay.
  EXPECT_TRUE(p.glow_visible);
  EXPECT_TRUE(p.cursor_allowed);
}

TEST(PresentationTest, ClickInFlightSaysTheClickIsStillFinishing) {
  const Presentation p =
      Present(ViewIn(Phase::kClickInFlight), PendingRequest::kNone, u"");
  EXPECT_NE(p.status.find(u"click is still finishing"), std::u16string::npos);
  EXPECT_EQ(p.status.find(u"You are in control"), std::u16string::npos);
  EXPECT_FALSE(p.primary_enabled);
  EXPECT_TRUE(p.glow_visible);
}

TEST(PresentationTest, OnlyPhasePersonSaysThePersonIsInControl) {
  const Phase all[] = {Phase::kNone,           Phase::kAgent,
                       Phase::kTakeoverRequested, Phase::kClickInFlight,
                       Phase::kPerson,         Phase::kHandedBack};
  for (const Phase phase : all) {
    for (const PendingRequest pending :
         {PendingRequest::kNone, PendingRequest::kTakeover,
          PendingRequest::kHandBack, PendingRequest::kStop}) {
      const Presentation p = Present(ViewIn(phase), pending, u"");
      const bool says = p.status.find(u"You are in control") !=
                        std::u16string::npos;
      // A pressed Take over that the view has overtaken (it says person) is done.
      EXPECT_EQ(says, phase == Phase::kPerson &&
                          (pending == PendingRequest::kNone ||
                           pending == PendingRequest::kTakeover))
          << static_cast<int>(phase) << "/" << static_cast<int>(pending);
    }
  }
}

TEST(PresentationTest, PersonInControlOffersHandBackAndNoGlow) {
  const Presentation p = Present(ViewIn(Phase::kPerson), PendingRequest::kNone, u"");
  EXPECT_EQ(p.status, u"You are in control");
  EXPECT_EQ(p.primary, PrimaryAction::kHandBack);
  EXPECT_TRUE(p.primary_enabled);
  EXPECT_FALSE(p.glow_visible);
  EXPECT_FALSE(p.cursor_allowed);
  EXPECT_TRUE(p.bar_visible);
}

TEST(PresentationTest, SaysSoWhenAClickWasAlreadyUnderWay) {
  ControlView view = ViewIn(Phase::kPerson);
  view.click_was_in_flight = true;
  Presentation p = Present(view, PendingRequest::kNone, u"");
  EXPECT_NE(p.detail.find(u"a click was already under way and finished"),
            std::u16string::npos);
  EXPECT_NE(p.announcement.find(u"click was already under way"),
            std::u16string::npos);
  view.task_name.clear();
  p = Present(view, PendingRequest::kNone, u"");
  EXPECT_EQ(p.detail, u"A click was already under way and finished");
  view.click_was_in_flight = false;
  p = Present(view, PendingRequest::kNone, u"");
  EXPECT_EQ(p.detail, u"The agent is paused");
}

TEST(PresentationTest, HandedBackAgentWillLookAgain) {
  const Presentation p = Present(ViewIn(Phase::kHandedBack), PendingRequest::kNone, u"");
  EXPECT_EQ(p.status, u"Agent is in control");
  EXPECT_NE(p.detail.find(u"look at the page again"), std::u16string::npos);
  EXPECT_TRUE(p.glow_visible);
  EXPECT_EQ(p.primary, PrimaryAction::kTakeOver);
  EXPECT_TRUE(p.primary_enabled);
}

TEST(PresentationTest, APressedButtonShowsItsRequestBeforeTheViewCatchesUp) {
  Presentation p =
      Present(ViewIn(Phase::kAgent), PendingRequest::kTakeover, u"");
  EXPECT_NE(p.status.find(u"Taking over"), std::u16string::npos);
  EXPECT_FALSE(p.primary_enabled);
  EXPECT_TRUE(p.glow_visible);

  p = Present(ViewIn(Phase::kPerson), PendingRequest::kHandBack, u"");
  EXPECT_NE(p.status.find(u"Handing control back"), std::u16string::npos);
  EXPECT_FALSE(p.primary_enabled);
  EXPECT_FALSE(p.glow_visible);

  p = Present(ViewIn(Phase::kAgent), PendingRequest::kStop, u"");
  EXPECT_NE(p.status.find(u"Stopping"), std::u16string::npos);
  EXPECT_FALSE(p.stop_enabled);
}

TEST(PresentationTest, AFailedRequestIsShownInPlaceOfTheDetail) {
  const Presentation p = Present(ViewIn(Phase::kAgent), PendingRequest::kNone,
                                 u"Could not take over: control changed, try again");
  EXPECT_EQ(p.detail, u"Could not take over: control changed, try again");
  EXPECT_EQ(p.primary, PrimaryAction::kTakeOver);
  EXPECT_TRUE(p.primary_enabled);
}

TEST(PresentationTest, ShortcutIsNamed) {
  EXPECT_FALSE(TakeOverShortcutText().empty());
}

TEST(GlideTest, FollowsTheActorOverlayBounds) {
  EXPECT_EQ(GlideDuration(0, false), base::TimeDelta());
  EXPECT_EQ(GlideDuration(10, false), base::Milliseconds(50));
  EXPECT_EQ(GlideDuration(300, false), base::Milliseconds(200));
  EXPECT_EQ(GlideDuration(5000, false), base::Milliseconds(300));
  EXPECT_EQ(GlideDuration(5000, false), kMaxGlideDuration);
}

TEST(GlideTest, ReducedMotionNeverGlides) {
  EXPECT_EQ(GlideDuration(500, true), base::TimeDelta());
  EXPECT_EQ(GlideDuration(5, true), base::TimeDelta());
}

TEST(GlideTest, NonsenseDistanceDoesNotGlide) {
  EXPECT_EQ(GlideDuration(-5, false), base::TimeDelta());
  EXPECT_EQ(GlideDuration(std::numeric_limits<double>::infinity(), false),
            base::TimeDelta());
  EXPECT_EQ(GlideDuration(std::numeric_limits<double>::quiet_NaN(), false),
            base::TimeDelta());
}

}  // namespace
}  // namespace cloud_chrome::agent_control
