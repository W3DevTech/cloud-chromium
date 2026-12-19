// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_AGENT_CONTROL_AGENT_CONTROL_CLIENT_H_
#define CHROME_BROWSER_CLOUD_CHROME_AGENT_CONTROL_AGENT_CONTROL_CLIENT_H_

#include <memory>
#include <optional>
#include <string>

#include "base/memory/raw_ptr.h"
#include "base/memory/ref_counted.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "chrome/browser/cloud_chrome/agent_control/control_view.h"
#include "chrome/browser/cloud_chrome/agent_control/control_view_tracker.h"
#include "url/gurl.h"

namespace network {
class SharedURLLoaderFactory;
class SimpleURLLoader;
}  // namespace network

namespace cloud_chrome::agent_control {

// What the session needs from the network side. The session owns a backend; a
// test replaces it with a fake.
class AgentControlBackend {
 public:
  virtual ~AgentControlBackend() = default;

  // Person actions. Each sends one request to the control plane and reports the
  // result to the session.
  virtual void RequestTakeover() = 0;
  virtual void RequestHandBack() = 0;
  virtual void RequestStop() = 0;
  // What the window says about itself: it is visible and not covered, and the
  // person asked for reduced motion.
  virtual void ReportWindow(bool watching, bool reduced_motion) = 0;
  // The cursor reached the target of `action_id`; the agent may click.
  virtual void ReportPresented(const std::string& action_id) = 0;
};

enum class RequestKind { kTakeover, kHandBack, kStop };

class AgentControlClientObserver {
 public:
  virtual ~AgentControlClientObserver() = default;
  virtual void OnControlView(ControlView view, ViewSource source) = 0;
  // A takeover, hand back or stop finished; `error` is empty on success.
  virtual void OnRequestFinished(RequestKind kind,
                                 const std::u16string& error) = 0;
  // The long poll cannot continue (the session was refused for good).
  virtual void OnConnectionLost() = 0;
};

// Talks to the control plane's `POST /product/control/view` (a long poll plus
// window reports) and `POST /product/control` (takeover, hand back, stop) for
// one Space, with the person's bearer session. Credentials stay in this object;
// nothing here reaches web content.
class AgentControlClient : public AgentControlBackend {
 public:
  struct Config {
    Config();
    Config(const Config&);
    Config& operator=(const Config&);
    ~Config();

    // `http://127.0.0.1:PORT` or `https://...`, no path.
    GURL origin;
    // The person's product session; sent as `Authorization: Bearer`.
    std::string bearer;
    // The product Space id.
    std::string space_id;
    // Distinguishes this window of this person on the control plane.
    std::string viewer_id;
  };

  static constexpr base::TimeDelta kLongPollWait = base::Seconds(20);
  static constexpr base::TimeDelta kRetryPending = base::Milliseconds(300);
  static constexpr int kMaxPendingRetries = 80;

  AgentControlClient(Config config,
                     scoped_refptr<network::SharedURLLoaderFactory> factory,
                     AgentControlClientObserver* observer);
  AgentControlClient(const AgentControlClient&) = delete;
  AgentControlClient& operator=(const AgentControlClient&) = delete;
  ~AgentControlClient() override;

  // Starts the long poll. Safe to call once.
  void Start();

  // AgentControlBackend:
  void RequestTakeover() override;
  void RequestHandBack() override;
  void RequestStop() override;
  void ReportWindow(bool watching, bool reduced_motion) override;
  void ReportPresented(const std::string& action_id) override;

 private:
  struct Report {
    Report();
    Report(const Report&);
    Report& operator=(const Report&);
    ~Report();

    std::optional<bool> watching;
    std::optional<bool> reduced_motion;
    std::string presented_action_id;
  };

  void Poll();
  void OnPollDone(std::optional<std::string> body);
  void SendReport();
  void OnReportDone(std::optional<std::string> body);
  void Control(RequestKind kind);
  void SendControl();
  void OnControlDone(std::optional<std::string> body);
  void FinishControl(const std::u16string& error);
  // Feeds a view that came in an answer to the observer and remembers its lease.
  void Deliver(const std::string& body, ViewSource source);
  static int StatusOf(const network::SimpleURLLoader& loader);
  std::unique_ptr<network::SimpleURLLoader> MakeLoader(
      const std::string& path,
      const std::string& body_json,
      base::TimeDelta timeout);
  static std::optional<ControlView> ViewFromBody(const std::string& body);

  const Config config_;
  scoped_refptr<network::SharedURLLoaderFactory> factory_;
  raw_ptr<AgentControlClientObserver> observer_;

  bool started_ = false;
  bool connection_lost_ = false;
  std::optional<uint64_t> since_sequence_;
  int poll_failures_ = 0;
  std::unique_ptr<network::SimpleURLLoader> poll_loader_;
  base::OneShotTimer poll_retry_timer_;

  std::unique_ptr<network::SimpleURLLoader> report_loader_;
  std::optional<Report> pending_report_;

  std::unique_ptr<network::SimpleURLLoader> control_loader_;
  base::OneShotTimer control_retry_timer_;
  std::optional<RequestKind> control_kind_;
  std::string control_transition_id_;
  int control_attempts_ = 0;
  // Requests that came while another one was running; only the latest counts.
  std::optional<RequestKind> queued_control_;

  uint64_t lease_epoch_ = 0;
  uint64_t runtime_generation_ = 0;

  base::WeakPtrFactory<AgentControlClient> weak_factory_{this};
};

}  // namespace cloud_chrome::agent_control

#endif  // CHROME_BROWSER_CLOUD_CHROME_AGENT_CONTROL_AGENT_CONTROL_CLIENT_H_
