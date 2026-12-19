// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_AGENT_CONTROL_CONTROL_VIEW_TRACKER_H_
#define CHROME_BROWSER_CLOUD_CHROME_AGENT_CONTROL_CONTROL_VIEW_TRACKER_H_

#include <optional>
#include <string>

#include "chrome/browser/cloud_chrome/agent_control/control_view.h"

namespace cloud_chrome::agent_control {

// Where a view came from. A poll answer is the control plane's current state at
// the time it was sent and is the only request in flight of its kind, so it is
// always taken (this is what lets the browser follow a control plane that was
// restarted with a lower sequence). The answer of another request (a takeover,
// a window report) may arrive after a newer poll answer and is taken only when
// it is newer.
enum class ViewSource { kPoll, kRequest };

// Where the agent cursor must go and what to show there.
struct CursorTarget {
  CursorTarget();
  CursorTarget(const CursorTarget&);
  CursorTarget& operator=(const CursorTarget&);
  ~CursorTarget();

  std::string action_id;
  ActionKind kind = ActionKind::kOther;
  std::u16string label;
  ActionPosition position;
  // The action was already finished when the browser first saw it (a fast
  // click): the cursor still shows it, without waiting.
  bool already_finished = false;
};

// Keeps the latest control view of one Space and turns changes into cursor
// targets. Pure; no timers, no views.
class ControlViewTracker {
 public:
  explicit ControlViewTracker(std::string space_id);
  ControlViewTracker(const ControlViewTracker&) = delete;
  ControlViewTracker& operator=(const ControlViewTracker&) = delete;
  ~ControlViewTracker();

  const ControlView& view() const { return view_; }
  bool has_view() const { return has_view_; }

  // Takes `view` when it belongs to this Space and is not stale. Returns true
  // when the tracker's view changed.
  bool Update(ControlView view, ViewSource source);

  // The cursor target that appeared with the latest update: an action with a
  // position that the cursor has not been sent to yet. Returns it once.
  std::optional<CursorTarget> TakeCursorTarget();

  // Forgets the cursor history (a new session or a new runtime).
  void ResetCursorHistory();

 private:
  const std::string space_id_;
  ControlView view_;
  bool has_view_ = false;
  // The action ids the cursor was sent to, newest last (a short list: an action
  // id is unique per Space and a view repeats the latest action).
  std::string last_target_action_id_;
  bool last_target_had_position_ = false;
  std::optional<CursorTarget> pending_target_;
};

}  // namespace cloud_chrome::agent_control

#endif  // CHROME_BROWSER_CLOUD_CHROME_AGENT_CONTROL_CONTROL_VIEW_TRACKER_H_
