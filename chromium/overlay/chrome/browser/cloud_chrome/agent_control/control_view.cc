// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/agent_control/control_view.h"

#include <cmath>
#include <utility>
#include <vector>

#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversion_utils.h"
#include "base/strings/utf_string_conversions.h"

namespace cloud_chrome::agent_control {

namespace {

constexpr size_t kMaxTaskNameCodePoints = 80;
constexpr size_t kMaxLabelCodePoints = 60;
constexpr size_t kMaxIdBytes = 256;
// Larger than any real viewport, small enough that arithmetic on it is safe.
constexpr double kMaxCoordinate = 1.0e6;
constexpr double kMaxSafeInteger = 9007199254740991.0;

bool IsDroppedCodePoint(base_icu::UChar32 c) {
  if (c < 0x20 || (c >= 0x7f && c <= 0x9f)) {
    return true;  // C0 and C1 controls.
  }
  return c == 0x061c ||                    // Arabic letter mark.
         (c >= 0x200b && c <= 0x200f) ||   // Zero width, LRM, RLM.
         (c >= 0x2028 && c <= 0x202e) ||   // Separators and bidi embeddings.
         (c >= 0x2060 && c <= 0x206f) ||   // Word joiner, isolates, deprecated.
         c == 0xfeff ||                    // Byte order mark.
         (c >= 0xfff9 && c <= 0xfffb) ||   // Interlinear annotation.
         (c >= 0xe0000 && c <= 0xe007f);   // Tag characters.
}

bool IsWhitespaceCodePoint(base_icu::UChar32 c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == 0x00a0 ||
         c == 0x1680 || (c >= 0x2000 && c <= 0x200a) || c == 0x202f ||
         c == 0x205f || c == 0x3000;
}

std::optional<double> FiniteNumber(const base::DictValue& dict,
                                   std::string_view key,
                                   double limit) {
  const std::optional<double> value = dict.FindDouble(key);
  if (!value || !std::isfinite(*value) || std::abs(*value) > limit) {
    return std::nullopt;
  }
  return value;
}

std::optional<uint64_t> SafeUnsigned(const base::DictValue& dict,
                                     std::string_view key) {
  const std::optional<double> value = dict.FindDouble(key);
  if (!value || !std::isfinite(*value) || *value < 0 ||
      std::trunc(*value) != *value || *value > kMaxSafeInteger) {
    return std::nullopt;
  }
  return static_cast<uint64_t>(*value);
}

std::optional<Phase> ParsePhase(std::string_view phase) {
  if (phase == "none") {
    return Phase::kNone;
  }
  if (phase == "agent") {
    return Phase::kAgent;
  }
  if (phase == "takeover_requested") {
    return Phase::kTakeoverRequested;
  }
  if (phase == "click_in_flight") {
    return Phase::kClickInFlight;
  }
  if (phase == "person") {
    return Phase::kPerson;
  }
  if (phase == "handed_back") {
    return Phase::kHandedBack;
  }
  return std::nullopt;
}

ActionKind ParseKind(std::string_view kind) {
  if (kind == "click") {
    return ActionKind::kClick;
  }
  if (kind == "type") {
    return ActionKind::kType;
  }
  if (kind == "key") {
    return ActionKind::kKey;
  }
  if (kind == "navigate") {
    return ActionKind::kNavigate;
  }
  if (kind == "look") {
    return ActionKind::kLook;
  }
  if (kind == "wait") {
    return ActionKind::kWait;
  }
  return ActionKind::kOther;
}

std::optional<AgentAction> ParseAction(const base::DictValue& dict) {
  const std::string* id = dict.FindString("actionId");
  const std::string* kind = dict.FindString("kind");
  if (!id || id->empty() || id->size() > kMaxIdBytes || !kind) {
    return std::nullopt;
  }
  AgentAction action;
  action.action_id = *id;
  action.kind = ParseKind(*kind);
  if (const std::string* label = dict.FindString("label")) {
    action.label = SanitizeDisplayText(*label, kMaxLabelCodePoints);
  }
  if (const base::DictValue* position = dict.FindDict("position")) {
    const std::optional<double> x = FiniteNumber(*position, "x", kMaxCoordinate);
    const std::optional<double> y = FiniteNumber(*position, "y", kMaxCoordinate);
    if (x && y) {
      ActionPosition parsed;
      parsed.x = *x;
      parsed.y = *y;
      const std::optional<double> width =
          FiniteNumber(*position, "viewportWidth", kMaxCoordinate);
      const std::optional<double> height =
          FiniteNumber(*position, "viewportHeight", kMaxCoordinate);
      // A viewport is used as a divisor: both or neither, and positive.
      if (width && height && *width > 0 && *height > 0) {
        parsed.viewport_width = width;
        parsed.viewport_height = height;
      }
      action.position = parsed;
    }
  }
  if (const std::optional<double> started = dict.FindDouble("startedAtMs");
      started && std::isfinite(*started)) {
    action.started_at_ms = *started;
  }
  if (const std::optional<double> finished = dict.FindDouble("finishedAtMs");
      finished && std::isfinite(*finished)) {
    action.finished_at_ms = *finished;
  }
  if (const std::string* outcome = dict.FindString("outcome")) {
    if (*outcome == "applied" || *outcome == "failed" ||
        *outcome == "unknown") {
      action.outcome = *outcome;
    }
  }
  return action;
}

}  // namespace

AgentAction::AgentAction() = default;
AgentAction::AgentAction(const AgentAction&) = default;
AgentAction& AgentAction::operator=(const AgentAction&) = default;
AgentAction::~AgentAction() = default;

ControlView::ControlView() = default;
ControlView::ControlView(const ControlView&) = default;
ControlView& ControlView::operator=(const ControlView&) = default;
ControlView::~ControlView() = default;

bool AgentIsActive(Phase phase) {
  switch (phase) {
    case Phase::kAgent:
    case Phase::kTakeoverRequested:
    case Phase::kClickInFlight:
    case Phase::kHandedBack:
      return true;
    case Phase::kNone:
    case Phase::kPerson:
      return false;
  }
  return false;
}

std::optional<ControlView> ParseControlView(const base::DictValue& dict) {
  const std::string* space_id = dict.FindString("spaceId");
  const std::string* phase_text = dict.FindString("phase");
  if (!space_id || space_id->empty() || space_id->size() > kMaxIdBytes ||
      !phase_text) {
    return std::nullopt;
  }
  const std::optional<Phase> phase = ParsePhase(*phase_text);
  const std::optional<uint64_t> sequence = SafeUnsigned(dict, "sequence");
  if (!phase || !sequence) {
    return std::nullopt;
  }
  ControlView view;
  view.space_id = *space_id;
  view.phase = *phase;
  view.sequence = *sequence;
  view.lease_epoch = SafeUnsigned(dict, "leaseEpoch").value_or(0);
  view.runtime_generation = SafeUnsigned(dict, "runtimeGeneration").value_or(0);
  if (const std::string* name = dict.FindString("taskName")) {
    view.task_name = SanitizeDisplayText(*name, kMaxTaskNameCodePoints);
  }
  if (const base::DictValue* action = dict.FindDict("action")) {
    view.action = ParseAction(*action);
  }
  if (const std::optional<int> in_flight = dict.FindInt("inFlight");
      in_flight && *in_flight > 0) {
    view.in_flight = *in_flight;
  }
  view.click_was_in_flight =
      dict.FindBool("clickWasInFlight").value_or(false);
  view.snapshot_required = dict.FindBool("snapshotRequired").value_or(false);
  return view;
}

std::u16string SanitizeDisplayText(std::string_view utf8,
                                   size_t max_code_points) {
  if (!base::IsStringUTF8(utf8) || max_code_points == 0) {
    return std::u16string();
  }
  std::vector<base_icu::UChar32> kept;
  bool pending_space = false;
  size_t index = 0;
  while (index < utf8.size()) {
    base_icu::UChar32 c = 0;
    if (!base::ReadUnicodeCharacter(utf8, &index, &c)) {
      return std::u16string();
    }
    ++index;
    if (IsDroppedCodePoint(c)) {
      continue;
    }
    if (IsWhitespaceCodePoint(c)) {
      pending_space = !kept.empty();
      continue;
    }
    if (pending_space) {
      kept.push_back(' ');
      pending_space = false;
    }
    kept.push_back(c);
    // One more than the limit is enough to know that the text is cut.
    if (kept.size() > max_code_points) {
      break;
    }
  }
  const bool truncated = kept.size() > max_code_points;
  if (truncated) {
    // The ellipsis takes the place of the last kept character.
    kept.resize(max_code_points - 1);
    while (!kept.empty() && kept.back() == ' ') {
      kept.pop_back();
    }
  }
  std::u16string out;
  for (const base_icu::UChar32 c : kept) {
    base::WriteUnicodeCharacter(c, &out);
  }
  if (truncated) {
    out.push_back(u'\u2026');
  }
  return out;
}

}  // namespace cloud_chrome::agent_control
