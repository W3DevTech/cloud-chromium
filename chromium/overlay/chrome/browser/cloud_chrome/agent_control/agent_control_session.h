// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_AGENT_CONTROL_AGENT_CONTROL_SESSION_H_
#define CHROME_BROWSER_CLOUD_CHROME_AGENT_CONTROL_AGENT_CONTROL_SESSION_H_

#include <map>
#include <memory>
#include <optional>
#include <string>

#include "base/callback_list.h"
#include "base/functional/callback.h"
#include "base/observer_list.h"
#include "base/observer_list_types.h"
#include "base/timer/timer.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_control_client.h"
#include "chrome/browser/cloud_chrome/agent_control/control_presentation.h"
#include "chrome/browser/cloud_chrome/agent_control/control_view.h"
#include "chrome/browser/cloud_chrome/agent_control/control_view_tracker.h"

namespace cloud_chrome::agent_control {

// Everything the windows of one Space share about an agent at work: the latest
// control view, what the person has asked for, what to show, and what the
// windows report back (visible, reduced motion, the cursor arrived).
//
// The session never decides who is in control. The control plane's view is the
// only source for that; the session only forwards the person's three requests
// (Take over, Hand back, Stop) and shows what the control plane answers.
class AgentControlSession : public AgentControlClientObserver {
 public:
  class Observer : public base::CheckedObserver {
   public:
    // The bar, glow or cursor permission changed.
    virtual void OnPresentationChanged(const Presentation& presentation) {}
    // The agent is about to act somewhere; the cursor goes there.
    virtual void OnCursorTarget(const CursorTarget& target) {}
  };

  // How often a watching window repeats its report. The control plane forgets a
  // window after 6 s of silence.
  static constexpr base::TimeDelta kReportInterval = base::Seconds(4);
  // How long the text of a failed request stays on the bar.
  static constexpr base::TimeDelta kErrorLifetime = base::Seconds(6);

  explicit AgentControlSession(std::string space_id);
  AgentControlSession(const AgentControlSession&) = delete;
  AgentControlSession& operator=(const AgentControlSession&) = delete;
  ~AgentControlSession() override;

  // The network side. The session owns it; a test passes a fake.
  void SetBackend(std::unique_ptr<AgentControlBackend> backend);
  AgentControlBackend* backend() { return backend_.get(); }

  const std::string& space_id() const { return space_id_; }
  const ControlView& view() const { return tracker_.view(); }
  Phase phase() const { return tracker_.view().phase; }
  const Presentation& presentation() const { return presentation_; }
  PendingRequest pending_request() const { return pending_; }

  void AddObserver(Observer* observer);
  void RemoveObserver(Observer* observer);

  // Runs whenever a view with a changed phase was taken (the handler of a
  // paired browser polls the lease at once when it sees a takeover).
  [[nodiscard]] base::CallbackListSubscription RegisterOnPhaseChanged(
      base::RepeatingCallback<void(Phase)> callback);

  // The person's requests (the buttons and the keyboard shortcut). Each is
  // ignored when it makes no sense in the current phase.
  void Takeover();
  void HandBack();
  void Stop();
  // The keyboard shortcut: Take over while the agent is in control, Hand back
  // while the person is. Returns false when there is nothing to toggle.
  bool ToggleTakeover();

  // A window of this Space says whether it is visible and not covered, and
  // whether the person wants reduced motion. `window` is only a key.
  void SetWindowState(const void* window, bool watching, bool reduced_motion);
  void RemoveWindow(const void* window);

  // A window's cursor reached the target of `action_id`.
  void CursorPresented(const std::string& action_id);

  // A view from the control plane (also the entry point for tests).
  void ReceiveView(ControlView view, ViewSource source);

  // AgentControlClientObserver:
  void OnControlView(ControlView view, ViewSource source) override;
  void OnRequestFinished(RequestKind kind, const std::u16string& error) override;
  void OnConnectionLost() override;

  bool connection_lost() const { return connection_lost_; }

 private:
  struct WindowState {
    bool watching = false;
    bool reduced_motion = false;
  };

  void UpdatePresentation();
  void SendWindowReport(bool force);
  void ClearError();
  void SetPending(PendingRequest pending);

  std::string space_id_;
  ControlViewTracker tracker_;
  std::unique_ptr<AgentControlBackend> backend_;
  base::ObserverList<Observer> observers_;
  base::RepeatingCallbackList<void(Phase)> phase_callbacks_;
  Presentation presentation_;
  PendingRequest pending_ = PendingRequest::kNone;
  std::u16string request_error_;
  base::OneShotTimer error_timer_;
  std::map<const void*, WindowState> windows_;
  std::optional<bool> reported_watching_;
  std::optional<bool> reported_reduced_motion_;
  base::RepeatingTimer report_timer_;
  bool connection_lost_ = false;
};

}  // namespace cloud_chrome::agent_control

#endif  // CHROME_BROWSER_CLOUD_CHROME_AGENT_CONTROL_AGENT_CONTROL_SESSION_H_
