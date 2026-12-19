// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_DEVTOOLS_CLIENT_ADAPTER_H_
#define CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_DEVTOOLS_CLIENT_ADAPTER_H_

#include <memory>
#include <optional>
#include <string>

#include "base/containers/flat_map.h"
#include "base/functional/callback.h"
#include "base/memory/ref_counted.h"
#include "base/types/expected.h"
#include "base/values.h"
#include "content/public/browser/devtools_agent_host_client.h"

namespace content {
class DevToolsAgentHost;
class WebContents;
}  // namespace content

namespace cloud_chrome::automation {

// In-process DevTools transport for one tab target. This adapter deliberately
// has no browser-target or remote-debugging-server entry point: its caller must
// resolve and authorize the target before constructing it.
class DevToolsClientAdapter final : public content::DevToolsAgentHostClient {
 public:
  enum class ErrorCode {
    kNotAttached,
    kAttachFailed,
    kInvalidRequest,
    kInvalidResponse,
    kProtocolError,
    kDetachedTarget,
  };

  struct Error {
    ErrorCode code;
    int protocol_code = 0;
    std::string message;
  };

  using CommandResult = base::expected<base::DictValue, Error>;
  using CommandCallback = base::OnceCallback<void(CommandResult)>;
  using EventCallback =
      base::RepeatingCallback<void(std::string, base::DictValue)>;

  // Attaches to the page target for the selected WebContents. Page and
  // Runtime methods are dispatched on this target. Target detachment ends
  // the adapter session. Returns null if the page cannot be attached.
  static std::unique_ptr<DevToolsClientAdapter> CreateForTab(
      content::WebContents* web_contents,
      EventCallback event_callback = {});

  DevToolsClientAdapter(scoped_refptr<content::DevToolsAgentHost> agent_host,
                        EventCallback event_callback = {});
  DevToolsClientAdapter(const DevToolsClientAdapter&) = delete;
  DevToolsClientAdapter& operator=(const DevToolsClientAdapter&) = delete;
  ~DevToolsClientAdapter() override;

  // Attaches this client to the target. A repeated call is idempotent.
  bool Attach();

  // Detaches this client and fails all outstanding commands. It is safe to
  // call this before destruction.
  void Close();

  bool attached() const { return attached_; }
  content::DevToolsAgentHost* agent_host() const { return agent_host_.get(); }

  // Sends one JSON DevTools command and returns its protocol id. The callback
  // may run synchronously for in-process hosts. The callback always runs,
  // including when the target is detached before the command is sent.
  std::optional<int> SendCommand(std::string method,
                                 base::DictValue params,
                                 CommandCallback callback);

  // content::DevToolsAgentHostClient:
  void DispatchProtocolMessage(content::DevToolsAgentHost* agent_host,
                               base::span<const uint8_t> message) override;
  void AgentHostClosed(content::DevToolsAgentHost* agent_host) override;

 private:
  void CompletePending(Error error);
  void HandleResponse(int command_id, base::DictValue message);
  void HandleEvent(base::DictValue message);

  scoped_refptr<content::DevToolsAgentHost> agent_host_;
  EventCallback event_callback_;
  base::flat_map<int, CommandCallback> pending_commands_;
  int next_command_id_ = 0;
  bool attached_ = false;
};

}  // namespace cloud_chrome::automation

#endif  // CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_DEVTOOLS_CLIENT_ADAPTER_H_
