// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/agent_control/agent_notices.h"

#include "base/test/bind.h"
#include "base/test/task_environment.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::agent_control {
namespace {

// Windows are only compared, never used.
BrowserWindowInterface* Window(uintptr_t number) {
  return reinterpret_cast<BrowserWindowInterface*>(number);
}

class AgentNoticesTest : public testing::Test {
 protected:
  void Show(uintptr_t window, const std::string& space_id) {
    window_ = window ? Window(window) : nullptr;
    shown_ = space_id;
    notices_.OnShownSpaceChanged();
  }

  void Need(const std::string& space_id) {
    PersonNeed need;
    need.space_id = space_id;
    notices_.SetNeedsPerson(std::move(need));
  }

  void Start(const std::string& space_id) {
    StartedSpace space;
    space.space_id = space_id;
    notices_.AgentStarted(std::move(space));
  }

  static std::vector<std::string> Ids(const std::vector<PersonNeed>& needs) {
    std::vector<std::string> ids;
    for (const PersonNeed& need : needs) {
      ids.push_back(need.space_id);
    }
    return ids;
  }

  size_t Lines() { return notices_.StartLine(window_).size(); }
  std::vector<std::string> Cards() { return Ids(notices_.Cards(window_)); }
  std::vector<std::string> Dots() { return Ids(notices_.Dots(window_)); }

  void Wait(base::TimeDelta time) { environment_.FastForwardBy(time); }

  base::test::SingleThreadTaskEnvironment environment_{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  raw_ptr<BrowserWindowInterface, DisableDanglingPtrDetection> window_ =
      Window(1);
  std::string shown_ = "mine";
  AgentNotices notices_{base::BindLambdaForTesting(
      [this] { return std::make_pair(window_.get(), shown_); })};
};

TEST_F(AgentNoticesTest, OnlyTheWindowOnScreenSaysItNewestFirst) {
  Need("a");
  Need("b");
  EXPECT_EQ((std::vector<std::string>{"b", "a"}), Cards());
  EXPECT_EQ(Cards(), Dots());
  EXPECT_TRUE(notices_.Cards(Window(2)).empty());
  EXPECT_TRUE(notices_.Dots(Window(2)).empty());
  Show(2, "other");
  EXPECT_EQ((std::vector<std::string>{"b", "a"}), Cards());
  Show(0, "");
  EXPECT_TRUE(notices_.Cards(Window(2)).empty());
}

TEST_F(AgentNoticesTest, SeenLeavesTheDot) {
  Need("a");
  Need("b");
  notices_.MarkSeen("a");
  EXPECT_EQ((std::vector<std::string>{"b"}), Cards());
  EXPECT_EQ((std::vector<std::string>{"b", "a"}), Dots());
  // Opening the Space is seeing it: no card, and the dot again after leaving.
  Show(2, "b");
  EXPECT_TRUE(Cards().empty());
  EXPECT_EQ((std::vector<std::string>{"a"}), Dots());
  Show(1, "mine");
  EXPECT_TRUE(Cards().empty());
  EXPECT_EQ((std::vector<std::string>{"b", "a"}), Dots());
  notices_.ClearNeedsPerson("a", /*handed_back=*/false);
  notices_.SpaceClosed("b");
  EXPECT_TRUE(Dots().empty());
}

TEST_F(AgentNoticesTest, NoCardForTheSpaceThePersonIsIn) {
  Show(2, "a");
  Need("a");
  EXPECT_TRUE(Dots().empty());
  Show(1, "mine");
  EXPECT_TRUE(Cards().empty());
  EXPECT_EQ((std::vector<std::string>{"a"}), Dots());
}

TEST_F(AgentNoticesTest, ACardNeverShownIsStillNews) {
  Need("a");
  notices_.ClearNeedsPerson("a", /*handed_back=*/false);
  Wait(base::Minutes(3));
  Need("a");
  EXPECT_EQ((std::vector<std::string>{"a"}), Cards());
}

TEST_F(AgentNoticesTest, NoSecondCardWithinTenMinutes) {
  Need("a");
  EXPECT_TRUE(notices_.TakeAnnouncement("a"));
  notices_.ClearNeedsPerson("a", /*handed_back=*/false);
  Wait(base::Minutes(9));
  Need("a");
  EXPECT_TRUE(Cards().empty());
  EXPECT_EQ(1u, Dots().size());
  notices_.ClearNeedsPerson("a", /*handed_back=*/false);
  Wait(base::Minutes(2));
  Need("a");
  EXPECT_EQ(1u, Cards().size());
  EXPECT_TRUE(notices_.TakeAnnouncement("a"));
  // After Hand back a new request is news.
  notices_.ClearNeedsPerson("a", /*handed_back=*/true);
  Need("a");
  EXPECT_EQ(1u, Cards().size());
}

TEST_F(AgentNoticesTest, StartsAreGatheredShownAndDropped) {
  Start("a");
  Wait(base::Milliseconds(500));
  Start("b");
  EXPECT_EQ(0u, Lines());
  Wait(base::Milliseconds(500));
  EXPECT_EQ(2u, Lines());
  EXPECT_TRUE(notices_.TakeStartAnnouncement());
  EXPECT_FALSE(notices_.TakeStartAnnouncement());
  Wait(base::Milliseconds(3900));
  EXPECT_EQ(2u, Lines());
  Wait(base::Milliseconds(100));
  EXPECT_EQ(0u, Lines());

  // A later line replaces the one showing and has its own four seconds.
  Start("c");
  Wait(base::Seconds(3));
  Start("d");
  Wait(base::Seconds(1));
  ASSERT_EQ(1u, Lines());
  EXPECT_EQ("d", notices_.StartLine(window_)[0].space_id);
  Wait(base::Seconds(3));
  EXPECT_EQ(1u, Lines());
  Wait(base::Seconds(1));
  EXPECT_EQ(0u, Lines());

  Start("e");
  notices_.DropStartLine();
  Wait(base::Seconds(2));
  EXPECT_EQ(0u, Lines());
}

TEST_F(AgentNoticesTest, NoStartNoticeInThatSpaceOrTwiceInTenMinutes) {
  Show(2, "a");
  Start("a");
  Show(1, "mine");
  Wait(base::Seconds(1));
  EXPECT_EQ(0u, Lines());

  Start("b");
  Wait(base::Seconds(1));
  Show(2, "b");
  EXPECT_EQ(0u, Lines());
  Show(1, "mine");
  Wait(base::Seconds(10));
  Start("b");
  Wait(base::Seconds(1));
  EXPECT_EQ(0u, Lines());
  Wait(base::Minutes(10));
  Start("b");
  Wait(base::Seconds(1));
  EXPECT_EQ(1u, Lines());
}

TEST_F(AgentNoticesTest, ANeedTakesThePlaceOfTheStart) {
  Start("a");
  Need("a");
  Wait(base::Seconds(1));
  EXPECT_EQ(0u, Lines());
  EXPECT_TRUE(notices_.TakeAnnouncement("a"));
  EXPECT_FALSE(notices_.TakeAnnouncement("a"));
  Show(2, "other");
  EXPECT_FALSE(notices_.TakeAnnouncement("a"));
}

}  // namespace
}  // namespace cloud_chrome::agent_control
