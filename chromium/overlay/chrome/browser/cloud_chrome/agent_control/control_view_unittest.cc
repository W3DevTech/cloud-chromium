// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/agent_control/control_view.h"

#include <limits>

#include "base/json/json_reader.h"
#include "base/values.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::agent_control {
namespace {

base::DictValue Parse(const char* json) {
  auto parsed = base::JSONReader::ReadDict(json, base::JSON_PARSE_RFC);
  EXPECT_TRUE(parsed.has_value()) << json;
  return parsed ? std::move(*parsed) : base::DictValue();
}

TEST(ControlViewParseTest, ReadsEveryPhase) {
  const struct {
    const char* wire;
    Phase phase;
  } cases[] = {
      {"none", Phase::kNone},
      {"agent", Phase::kAgent},
      {"takeover_requested", Phase::kTakeoverRequested},
      {"click_in_flight", Phase::kClickInFlight},
      {"person", Phase::kPerson},
      {"handed_back", Phase::kHandedBack},
  };
  for (const auto& test : cases) {
    base::DictValue dict;
    dict.Set("spaceId", "space-1");
    dict.Set("phase", test.wire);
    dict.Set("sequence", 7);
    auto view = ParseControlView(dict);
    ASSERT_TRUE(view.has_value()) << test.wire;
    EXPECT_EQ(view->phase, test.phase) << test.wire;
    EXPECT_EQ(view->sequence, 7u);
    EXPECT_EQ(view->space_id, "space-1");
  }
}

TEST(ControlViewParseTest, ReadsTheWholeShapeOfAnActiveView) {
  auto view = ParseControlView(Parse(R"({
    "spaceId": "space-1", "phase": "click_in_flight", "sequence": 41,
    "leaseEpoch": 5, "runtimeGeneration": 2,
    "agentPrincipalId": "agent-a", "taskId": "task-1",
    "taskName": "Book the 9am train",
    "action": {"actionId": "req-9", "kind": "click", "label": "Clicking Continue",
               "pageId": "p1", "position": {"x": 120.5, "y": 300,
               "viewportWidth": 1280, "viewportHeight": 720},
               "startedAtMs": 1000, "finishedAtMs": 1500, "outcome": "applied"},
    "inFlight": 1, "clickWasInFlight": true, "snapshotRequired": false,
    "pausedTaskIds": [], "updatedAtMs": 1600,
    "someFutureField": {"nested": true}
  })"));
  ASSERT_TRUE(view.has_value());
  EXPECT_EQ(view->phase, Phase::kClickInFlight);
  EXPECT_EQ(view->lease_epoch, 5u);
  EXPECT_EQ(view->runtime_generation, 2u);
  EXPECT_EQ(view->task_name, u"Book the 9am train");
  EXPECT_EQ(view->in_flight, 1);
  EXPECT_TRUE(view->click_was_in_flight);
  ASSERT_TRUE(view->action.has_value());
  EXPECT_EQ(view->action->action_id, "req-9");
  EXPECT_EQ(view->action->kind, ActionKind::kClick);
  EXPECT_EQ(view->action->label, u"Clicking Continue");
  ASSERT_TRUE(view->action->position.has_value());
  EXPECT_DOUBLE_EQ(view->action->position->x, 120.5);
  EXPECT_DOUBLE_EQ(view->action->position->y, 300);
  EXPECT_EQ(view->action->position->viewport_width, 1280);
  EXPECT_EQ(view->action->position->viewport_height, 720);
  EXPECT_TRUE(view->action->finished());
  EXPECT_EQ(view->action->outcome, "applied");
}

TEST(ControlViewParseTest, RefusesWhatIsNotAView) {
  EXPECT_FALSE(ParseControlView(Parse(R"({})")));
  EXPECT_FALSE(ParseControlView(Parse(R"({"spaceId": "s", "phase": "agent"})")));
  EXPECT_FALSE(ParseControlView(
      Parse(R"({"spaceId": "s", "phase": "boss", "sequence": 1})")));
  EXPECT_FALSE(ParseControlView(
      Parse(R"({"spaceId": "", "phase": "agent", "sequence": 1})")));
  EXPECT_FALSE(ParseControlView(
      Parse(R"({"spaceId": "s", "phase": "agent", "sequence": -1})")));
  EXPECT_FALSE(ParseControlView(
      Parse(R"({"spaceId": "s", "phase": "agent", "sequence": 1.5})")));
  EXPECT_FALSE(ParseControlView(
      Parse(R"({"spaceId": "s", "phase": 3, "sequence": 1})")));
}

TEST(ControlViewParseTest, DropsABadPositionButKeepsTheAction) {
  for (const char* position :
       {R"({"x": 1})", R"({"x": "1", "y": 2})", R"({"x": 1e9, "y": 2})",
        R"({"x": null, "y": 2})"}) {
    base::DictValue dict = Parse(
        R"({"spaceId": "s", "phase": "agent", "sequence": 1,
            "action": {"actionId": "a", "kind": "click", "label": "x"}})");
    dict.FindDict("action")->Set("position", Parse(position));
    auto view = ParseControlView(dict);
    ASSERT_TRUE(view.has_value()) << position;
    ASSERT_TRUE(view->action.has_value()) << position;
    EXPECT_FALSE(view->action->position.has_value()) << position;
  }
}

TEST(ControlViewParseTest, ViewportIsOnlyKeptWhenBothSidesArePositive) {
  auto view = ParseControlView(Parse(R"({
    "spaceId": "s", "phase": "agent", "sequence": 1,
    "action": {"actionId": "a", "kind": "click", "label": "x",
               "position": {"x": 1, "y": 2, "viewportWidth": 0, "viewportHeight": 720}}})"));
  ASSERT_TRUE(view && view->action && view->action->position);
  EXPECT_FALSE(view->action->position->viewport_width.has_value());
  EXPECT_FALSE(view->action->position->viewport_height.has_value());

  view = ParseControlView(Parse(R"({
    "spaceId": "s", "phase": "agent", "sequence": 1,
    "action": {"actionId": "a", "kind": "click", "label": "x",
               "position": {"x": 1, "y": 2, "viewportWidth": 800}}})"));
  ASSERT_TRUE(view && view->action && view->action->position);
  EXPECT_FALSE(view->action->position->viewport_width.has_value());
}

TEST(ControlViewParseTest, ActionNeedsAnIdAndAKind) {
  auto view = ParseControlView(Parse(R"({"spaceId": "s", "phase": "agent",
      "sequence": 1, "action": {"kind": "click", "label": "x"}})"));
  ASSERT_TRUE(view.has_value());
  EXPECT_FALSE(view->action.has_value());
}

TEST(ControlViewParseTest, UnknownKindsAreOther) {
  auto view = ParseControlView(Parse(R"({"spaceId": "s", "phase": "agent",
      "sequence": 1, "action": {"actionId": "a", "kind": "levitate", "label": "x"}})"));
  ASSERT_TRUE(view && view->action);
  EXPECT_EQ(view->action->kind, ActionKind::kOther);
}

TEST(ControlViewParseTest, PageControlledTextIsCleanedOnTheWayIn) {
  // The label comes from a button's accessible name; the task name from the
  // agent. Both may hold anything.
  auto view = ParseControlView(Parse(R"({
    "spaceId": "s", "phase": "agent", "sequence": 1,
    "taskName": "Pay\u202e gnidnes\u202c   now\u0001\n",
    "action": {"actionId": "a", "kind": "click",
               "label": "Clicking <b>Continue</b>\u200b"}})"));
  ASSERT_TRUE(view && view->action);
  EXPECT_EQ(view->task_name, u"Pay gnidnes now");
  // Markup is not interpreted; it is only characters.
  EXPECT_EQ(view->action->label, u"Clicking <b>Continue</b>");
}

TEST(AgentIsActiveTest, GlowPhases) {
  EXPECT_FALSE(AgentIsActive(Phase::kNone));
  EXPECT_TRUE(AgentIsActive(Phase::kAgent));
  EXPECT_TRUE(AgentIsActive(Phase::kTakeoverRequested));
  EXPECT_TRUE(AgentIsActive(Phase::kClickInFlight));
  EXPECT_FALSE(AgentIsActive(Phase::kPerson));
  EXPECT_TRUE(AgentIsActive(Phase::kHandedBack));
}

TEST(SanitizeDisplayTextTest, KeepsOrdinaryText) {
  EXPECT_EQ(SanitizeDisplayText("Clicking Continue", 60), u"Clicking Continue");
  EXPECT_EQ(SanitizeDisplayText("Zahlung \xc3\xbc" "ber\xc3\xa4" "ndern", 60),
            u"Zahlung \u00fcber\u00e4ndern");
  EXPECT_EQ(SanitizeDisplayText("", 60), u"");
}

TEST(SanitizeDisplayTextTest, DropsControlAndBidiCharacters) {
  EXPECT_EQ(SanitizeDisplayText(std::string("a\0b", 3), 60), u"ab");
  EXPECT_EQ(SanitizeDisplayText("a\x1b[31mb", 60), u"a[31mb");
  // U+202E right-to-left override, U+2066 isolate, U+200B zero width space,
  // U+FEFF byte order mark, U+2028 line separator.
  EXPECT_EQ(SanitizeDisplayText("x\xe2\x80\xae" "y\xe2\x81\xa6" "z\xe2\x80\x8b"
                                "w\xef\xbb\xbf" "v\xe2\x80\xa8" "u", 60),
            u"xyzwvu");
}

TEST(SanitizeDisplayTextTest, CollapsesWhiteSpaceAndTrims) {
  EXPECT_EQ(SanitizeDisplayText("  a \t\n b\xc2\xa0 c  ", 60), u"a b c");
  EXPECT_EQ(SanitizeDisplayText(" \n\t ", 60), u"");
}

TEST(SanitizeDisplayTextTest, RefusesInvalidUtf8) {
  EXPECT_EQ(SanitizeDisplayText("ab\xff" "cd", 60), u"");
  EXPECT_EQ(SanitizeDisplayText("\xc3", 60), u"");
}

TEST(SanitizeDisplayTextTest, CutsToTheLimitWithAnEllipsis) {
  const std::u16string cut = SanitizeDisplayText(std::string(100, 'a'), 10);
  EXPECT_EQ(cut.size(), 10u);
  EXPECT_EQ(cut.back(), u'\u2026');
  EXPECT_EQ(SanitizeDisplayText(std::string(10, 'a'), 10),
            std::u16string(10, u'a'));
  // Not cut inside a surrogate pair: 20 emoji, limit 5 code points.
  std::string emoji;
  for (int i = 0; i < 20; ++i) {
    emoji += "\xf0\x9f\x98\x80";
  }
  const std::u16string cut_emoji = SanitizeDisplayText(emoji, 5);
  EXPECT_EQ(cut_emoji, u"\U0001F600\U0001F600\U0001F600\U0001F600\u2026");
  EXPECT_EQ(SanitizeDisplayText("abc def", 0), u"");
}

}  // namespace
}  // namespace cloud_chrome::agent_control
