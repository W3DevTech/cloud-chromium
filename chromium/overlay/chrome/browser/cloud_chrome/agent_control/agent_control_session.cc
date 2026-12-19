// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/agent_control/agent_control_session.h"

#include <utility>

#include "base/functional/bind.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_recorder.h"

namespace cloud_chrome::agent_control {

AgentControlSession::AgentControlSession(std::string space_id)
    : space_id_(space_id), tracker_(std::move(space_id)) {}

AgentControlSession::~AgentControlSession() = default;

void AgentControlSession::SetBackend(
    std::unique_ptr<AgentControlBackend> backend) {
  backend_ = std::move(backend);
}

void AgentControlSession::AddObserver(Observer* observer) {
  observers_.AddObserver(observer);
}

void AgentControlSession::RemoveObserver(Observer* observer) {
  observers_.RemoveObserver(observer);
}

base::CallbackListSubscription AgentControlSession::RegisterOnPhaseChanged(
    base::RepeatingCallback<void(Phase)> callback) {
  return phase_callbacks_.Add(std::move(callback));
}

void AgentControlSession::SetPending(PendingRequest pending) {
  pending_ = pending;
}

void AgentControlSession::ClearError() {
  error_timer_.Stop();
  request_error_.clear();
}

void AgentControlSession::Takeover() {
  if (!backend_ || pending_ != PendingRequest::kNone) {
    return;
  }
  const Phase phase = tracker_.view().phase;
  if (phase != Phase::kAgent && phase != Phase::kHandedBack) {
    return;
  }
  ClearError();
  SetPending(PendingRequest::kTakeover);
  UpdatePresentation();
  backend_->RequestTakeover();
}

void AgentControlSession::HandBack() {
  if (!backend_ || pending_ != PendingRequest::kNone ||
      tracker_.view().phase != Phase::kPerson) {
    return;
  }
  ClearError();
  SetPending(PendingRequest::kHandBack);
  UpdatePresentation();
  backend_->RequestHandBack();
}

void AgentControlSession::Stop() {
  if (!backend_ || pending_ == PendingRequest::kStop ||
      tracker_.view().phase == Phase::kNone) {
    return;
  }
  ClearError();
  SetPending(PendingRequest::kStop);
  UpdatePresentation();
  backend_->RequestStop();
}

bool AgentControlSession::ToggleTakeover() {
  switch (tracker_.view().phase) {
    case Phase::kAgent:
    case Phase::kHandedBack:
      Takeover();
      return true;
    case Phase::kPerson:
      HandBack();
      return true;
    case Phase::kNone:
    case Phase::kTakeoverRequested:
    case Phase::kClickInFlight:
      return false;
  }
  return false;
}

void AgentControlSession::OnControlView(ControlView view, ViewSource source) {
  ReceiveView(std::move(view), source);
}

void AgentControlSession::ReceiveView(ControlView view, ViewSource source) {
  const Phase before = tracker_.view().phase;
  const bool had_view = tracker_.has_view();
  const bool stop_was_requested = pending_ == PendingRequest::kStop;
  if (!tracker_.Update(std::move(view), source)) {
    return;
  }
  const Phase after = tracker_.view().phase;
  // A person's request that the view has overtaken is done: the phase is what
  // the request was after, or the request is no longer possible.
  if (pending_ == PendingRequest::kTakeover &&
      (after == Phase::kTakeoverRequested || after == Phase::kClickInFlight ||
       after == Phase::kPerson || after == Phase::kNone)) {
    SetPending(PendingRequest::kNone);
  }
  if (pending_ == PendingRequest::kHandBack &&
      (after == Phase::kHandedBack || after == Phase::kAgent ||
       after == Phase::kNone)) {
    SetPending(PendingRequest::kNone);
  }
  if (pending_ == PendingRequest::kStop && after == Phase::kNone) {
    SetPending(PendingRequest::kNone);
  }
  // Usage statistics, if the person agreed (no text, no names: an event only).
  // Only a change seen on a view that follows an earlier one counts, so
  // opening a window on a Space that already has an agent or a person in
  // control reports nothing.
  if (had_view && after != before) {
    if (after == Phase::kPerson) {
      analytics::Record(analytics::Event::kTakeoverUsed);
    } else if (after == Phase::kNone && before != Phase::kNone) {
      analytics::Record(stop_was_requested
                            ? analytics::Event::kAgentTaskStopped
                            : analytics::Event::kAgentTaskFinished);
    }
  }
  if (after != before || !had_view) {
    ClearError();
  }
  UpdatePresentation();
  if (std::optional<CursorTarget> target = tracker_.TakeCursorTarget()) {
    for (Observer& observer : observers_) {
      observer.OnCursorTarget(*target);
    }
  }
  if (after != before) {
    phase_callbacks_.Notify(after);
    // The control plane learns about the windows when an agent shows up.
    if (before == Phase::kNone) {
      SendWindowReport(/*force=*/true);
    }
  }
}

void AgentControlSession::OnRequestFinished(RequestKind kind,
                                            const std::u16string& error) {
  SetPending(PendingRequest::kNone);
  if (!error.empty()) {
    analytics::RecordError(analytics::ErrorCode::kAgentControlFailed);
    request_error_ = error;
    error_timer_.Start(FROM_HERE, kErrorLifetime,
                       base::BindOnce(
                           [](AgentControlSession* session) {
                             session->request_error_.clear();
                             session->UpdatePresentation();
                           },
                           base::Unretained(this)));
  }
  UpdatePresentation();
}

void AgentControlSession::OnConnectionLost() {
  if (!connection_lost_) {
    analytics::RecordError(analytics::ErrorCode::kAgentControlFailed);
  }
  connection_lost_ = true;
}

void AgentControlSession::UpdatePresentation() {
  Presentation next =
      Present(tracker_.view(), pending_, request_error_);
  if (next == presentation_) {
    return;
  }
  presentation_ = std::move(next);
  for (Observer& observer : observers_) {
    observer.OnPresentationChanged(presentation_);
  }
}

void AgentControlSession::SetWindowState(const void* window,
                                         bool watching,
                                         bool reduced_motion) {
  WindowState& state = windows_[window];
  if (state.watching == watching && state.reduced_motion == reduced_motion) {
    return;
  }
  state.watching = watching;
  state.reduced_motion = reduced_motion;
  SendWindowReport(/*force=*/false);
}

void AgentControlSession::RemoveWindow(const void* window) {
  if (windows_.erase(window) > 0) {
    SendWindowReport(/*force=*/false);
  }
}

void AgentControlSession::SendWindowReport(bool force) {
  bool watching = false;
  bool reduced_motion = false;
  for (const auto& [window, state] : windows_) {
    watching = watching || state.watching;
    // One window that asks for reduced motion is enough: the agent is then
    // never held up for a cursor.
    reduced_motion = reduced_motion || state.reduced_motion;
  }
  // Keep the periodic report going only while someone watches.
  if (watching && !report_timer_.IsRunning()) {
    report_timer_.Start(
        FROM_HERE, kReportInterval,
        base::BindRepeating(&AgentControlSession::SendWindowReport,
                            base::Unretained(this), /*force=*/true));
  } else if (!watching) {
    report_timer_.Stop();
  }
  if (!backend_) {
    return;
  }
  if (!force && reported_watching_ == watching &&
      reported_reduced_motion_ == reduced_motion) {
    return;
  }
  reported_watching_ = watching;
  reported_reduced_motion_ = reduced_motion;
  backend_->ReportWindow(watching, reduced_motion);
}

void AgentControlSession::CursorPresented(const std::string& action_id) {
  if (backend_ && !action_id.empty()) {
    backend_->ReportPresented(action_id);
  }
}

}  // namespace cloud_chrome::agent_control
