// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/agent_control/control_view_tracker.h"

#include <utility>

namespace cloud_chrome::agent_control {

CursorTarget::CursorTarget() = default;
CursorTarget::CursorTarget(const CursorTarget&) = default;
CursorTarget& CursorTarget::operator=(const CursorTarget&) = default;
CursorTarget::~CursorTarget() = default;

ControlViewTracker::ControlViewTracker(std::string space_id)
    : space_id_(std::move(space_id)) {}

ControlViewTracker::~ControlViewTracker() = default;

bool ControlViewTracker::Update(ControlView view, ViewSource source) {
  if (view.space_id != space_id_) {
    return false;
  }
  if (has_view_) {
    if (view.runtime_generation < view_.runtime_generation) {
      return false;  // An answer of a runtime that was replaced.
    }
    const bool same_runtime = view.runtime_generation == view_.runtime_generation;
    if (source == ViewSource::kRequest && same_runtime &&
        view.sequence <= view_.sequence) {
      return false;
    }
    if (source == ViewSource::kPoll && same_runtime &&
        view.sequence == view_.sequence) {
      return false;  // Nothing changed.
    }
    if (view.runtime_generation > view_.runtime_generation) {
      ResetCursorHistory();
    }
  }
  // A session that ends and starts again (none -> agent) shows its first
  // action even when the action id repeats an old one.
  if (!has_view_ || view_.phase == Phase::kNone) {
    if (view.phase != Phase::kNone) {
      last_target_action_id_.clear();
    }
  }
  const bool first_view = !has_view_;
  has_view_ = true;
  view_ = std::move(view);

  pending_target_.reset();
  if (view_.action && view_.action->position &&
      AgentIsActive(view_.phase)) {
    const AgentAction& action = *view_.action;
    const bool new_action = action.action_id != last_target_action_id_;
    const bool position_arrived =
        !new_action && !last_target_had_position_ && action.position;
    // The first view a browser sees may hold an old finished action: the
    // cursor does not replay it.
    const bool stale_on_arrival = first_view && action.finished();
    if ((new_action || position_arrived) && !stale_on_arrival) {
      CursorTarget target;
      target.action_id = action.action_id;
      target.kind = action.kind;
      target.label = action.label;
      target.position = *action.position;
      target.already_finished = action.finished();
      pending_target_ = std::move(target);
    }
    if (new_action || position_arrived) {
      last_target_action_id_ = action.action_id;
      last_target_had_position_ = true;
    }
  } else if (view_.action && !view_.action->position) {
    // An action without a position yet: remember it so that the position, when
    // it arrives, still counts as a new target.
    if (view_.action->action_id != last_target_action_id_) {
      last_target_action_id_ = view_.action->action_id;
      last_target_had_position_ = false;
    }
  }
  return true;
}

std::optional<CursorTarget> ControlViewTracker::TakeCursorTarget() {
  return std::exchange(pending_target_, std::nullopt);
}

void ControlViewTracker::ResetCursorHistory() {
  last_target_action_id_.clear();
  last_target_had_position_ = false;
  pending_target_.reset();
}

}  // namespace cloud_chrome::agent_control
