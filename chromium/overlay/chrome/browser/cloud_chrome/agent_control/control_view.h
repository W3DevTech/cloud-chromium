// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_AGENT_CONTROL_CONTROL_VIEW_H_
#define CHROME_BROWSER_CLOUD_CHROME_AGENT_CONTROL_CONTROL_VIEW_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "base/values.h"

namespace cloud_chrome::agent_control {

// The browser's copy of the control plane's "control view" (the wire shape is
// `ControlView` in packages/contracts/src/control-view.ts). It says what the
// person must see while an agent works in a Space and who holds control.
//
// Everything that comes from the wire is untrusted: task names and action
// labels are text that a web page can influence (an accessible name of a
// button). They are cleaned here, drawn as plain text in native views only, and
// never put into web content or HTML.
enum class Phase {
  // No agent session in this Space.
  kNone,
  // The agent is in control.
  kAgent,
  // The person asked to take over. The agent takes no new action and the
  // control plane waits for the lease to move.
  kTakeoverRequested,
  // Like kTakeoverRequested, and an agent action with an effect (a click) is
  // still running.
  kClickInFlight,
  // The agent has really stopped and the person holds the lease.
  kPerson,
  // The person handed control back; the agent must look at the page first.
  kHandedBack,
};

enum class ActionKind { kClick, kType, kKey, kNavigate, kLook, kWait, kOther };

// A point in the page's viewport, in CSS pixels. The viewport size lets a
// viewer that shows a scaled picture (a cloud Space) map the point.
struct ActionPosition {
  double x = 0;
  double y = 0;
  std::optional<double> viewport_width;
  std::optional<double> viewport_height;
};

struct AgentAction {
  AgentAction();
  AgentAction(const AgentAction&);
  AgentAction& operator=(const AgentAction&);
  ~AgentAction();

  std::string action_id;
  ActionKind kind = ActionKind::kOther;
  // Short text for the cursor chip ("Clicking Continue"); already cleaned.
  std::u16string label;
  std::optional<ActionPosition> position;
  double started_at_ms = 0;
  std::optional<double> finished_at_ms;
  // "applied", "failed", "unknown" or empty while it runs.
  std::string outcome;

  bool finished() const { return finished_at_ms.has_value(); }
};

struct ControlView {
  ControlView();
  ControlView(const ControlView&);
  ControlView& operator=(const ControlView&);
  ~ControlView();

  std::string space_id;
  Phase phase = Phase::kNone;
  uint64_t sequence = 0;
  uint64_t lease_epoch = 0;
  uint64_t runtime_generation = 0;
  // Cleaned; empty when the agent did not name its task.
  std::u16string task_name;
  std::optional<AgentAction> action;
  int in_flight = 0;
  bool click_was_in_flight = false;
  bool snapshot_required = false;
  // Set only by the local agent connection, never read from the wire. What the
  // bar says while the person is in control, and the profile the Space is in.
  std::u16string person_note;
  std::u16string profile;
  // What the agent signed in to last, after the task's name.
  std::u16string account_note;
};

// True while the agent holds, or is about to give up, control: the glow and the
// cursor are shown in these phases.
bool AgentIsActive(Phase phase);

// Parses one control view object. Returns nullopt for anything that is not a
// well-formed view (unknown phase, missing space id or sequence, non-finite
// numbers). Unknown extra fields are ignored (the wire shape grows additively).
std::optional<ControlView> ParseControlView(const base::DictValue& dict);

// Text the browser draws that a page can influence: invalid UTF-8 gives an
// empty string; control characters, bidirectional controls, zero-width
// characters and line or paragraph separators are dropped; runs of white space
// become one space; the result is cut to `max_code_points` with an ellipsis.
std::u16string SanitizeDisplayText(std::string_view utf8,
                                   size_t max_code_points);

}  // namespace cloud_chrome::agent_control

#endif  // CHROME_BROWSER_CLOUD_CHROME_AGENT_CONTROL_CONTROL_VIEW_H_
