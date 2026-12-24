// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_CONTROL_BACKEND_H_
#define CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_CONTROL_BACKEND_H_

#include <string>

#include "base/memory/weak_ptr.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_control_client.h"

namespace cloud_chrome::local_agent {

class LocalAgentService;

// The agent control bar's buttons for a local agent's Space, in place of the
// control plane. Every request is posted, never answered in place.
class LocalAgentControlBackend final
    : public agent_control::AgentControlBackend {
 public:
  LocalAgentControlBackend(base::WeakPtr<LocalAgentService> service,
                           std::string session_id);
  ~LocalAgentControlBackend() override;

  // agent_control::AgentControlBackend:
  void RequestTakeover() override;
  void RequestHandBack() override;
  void RequestStop() override;
  void ReportWindow(bool watching, bool reduced_motion) override;
  void ReportPresented(const std::string& action_id) override;

 private:
  const base::WeakPtr<LocalAgentService> service_;
  const std::string session_id_;
};

}  // namespace cloud_chrome::local_agent

#endif  // CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_CONTROL_BACKEND_H_
