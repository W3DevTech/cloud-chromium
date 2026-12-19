// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_AGENT_CONTROL_AGENT_CONTROL_SERVICE_H_
#define CHROME_BROWSER_CLOUD_CHROME_AGENT_CONTROL_AGENT_CONTROL_SERVICE_H_

#include <map>
#include <memory>
#include <optional>
#include <string>

#include "base/callback_list.h"
#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/memory/scoped_refptr.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_control_client.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_control_session.h"

namespace network {
class SharedURLLoaderFactory;
}

namespace cloud_chrome::agent_control {

// The process-wide table of agent control sessions (one per product Space that
// has a window watching it) and of which window shows which session.
//
// A window is only an opaque key here (the browser window pointer); the views
// that draw the glow, the cursor and the bar ask for the session of their window
// and follow it when it changes. Windows of other Spaces have no session, so
// they stay as they are.
class AgentControlService {
 public:
  using FactoryProvider =
      base::RepeatingCallback<scoped_refptr<network::SharedURLLoaderFactory>()>;
  using WindowCallback = base::RepeatingCallback<void(const void* window)>;

  AgentControlService();
  AgentControlService(const AgentControlService&) = delete;
  AgentControlService& operator=(const AgentControlService&) = delete;
  ~AgentControlService();

  // Where the network factory comes from (the browser process in production).
  void SetFactoryProvider(FactoryProvider provider);

  // Starts following `config.space_id`. A second call for the same Space
  // replaces the credentials and keeps the windows attached to the Space.
  AgentControlSession* StartWatching(AgentControlClient::Config config,
                                     scoped_refptr<network::SharedURLLoaderFactory> factory);
  // Same, with a ready-made session (tests give it a fake backend).
  AgentControlSession* AdoptSession(std::unique_ptr<AgentControlSession> session);
  void StopWatching(const std::string& space_id);
  AgentControlSession* GetSession(const std::string& space_id);

  // `window` shows the session of `space_id` from now on.
  void AttachWindow(const void* window, const std::string& space_id);
  void DetachWindow(const void* window);
  AgentControlSession* GetSessionForWindow(const void* window);

  // Called when a window was attached, detached or its session replaced.
  [[nodiscard]] base::CallbackListSubscription RegisterOnWindowChanged(
      WindowCallback callback);

  // Test-only wiring: when the browser was started with
  // --cloud-chrome-agent-control-test-config=<file>, the first window that asks
  // here is attached to the Space named in the file. Returns whether `window`
  // got a session this way.
  bool MaybeAttachTestWindow(const void* window);
  // Test-only: where the window that took the test configuration writes what
  // it shows (bar buttons, cursor, glow, in screen pixels) so that a harness
  // can click the real buttons. Empty unless the test switch is in use.
  const base::FilePath& test_geometry_path() const {
    return test_geometry_path_;
  }

 private:
  void NotifyWindowChanged(const void* window);

  FactoryProvider factory_provider_;
  std::map<std::string, std::unique_ptr<AgentControlSession>> sessions_;
  std::map<const void*, std::string> window_spaces_;
  base::RepeatingCallbackList<void(const void*)> window_callbacks_;
  bool test_config_checked_ = false;
  bool test_window_attached_ = false;
  std::string test_space_id_;
  base::FilePath test_geometry_path_;
};

}  // namespace cloud_chrome::agent_control

#endif  // CHROME_BROWSER_CLOUD_CHROME_AGENT_CONTROL_AGENT_CONTROL_SERVICE_H_
