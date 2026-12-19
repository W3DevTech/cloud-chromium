// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/automation/devtools_client_adapter.h"

#include <string_view>
#include <utility>

#include "base/containers/span.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/memory/ref_counted.h"
#include "content/public/browser/devtools_agent_host.h"
#include "content/public/browser/web_contents.h"

namespace cloud_chrome::automation {

namespace {

DevToolsClientAdapter::Error DetachedError() {
  return {.code = DevToolsClientAdapter::ErrorCode::kDetachedTarget,
          .message = "DevTools target detached"};
}

DevToolsClientAdapter::Error InvalidRequestError(std::string message) {
  return {.code = DevToolsClientAdapter::ErrorCode::kInvalidRequest,
          .message = std::move(message)};
}

}  // namespace

// static
std::unique_ptr<DevToolsClientAdapter> DevToolsClientAdapter::CreateForTab(
    content::WebContents* web_contents,
    EventCallback event_callback) {
  if (!web_contents) {
    return nullptr;
  }

  auto adapter = std::make_unique<DevToolsClientAdapter>(
      content::DevToolsAgentHost::GetOrCreateFor(web_contents),
      std::move(event_callback));
  if (!adapter->Attach()) {
    return nullptr;
  }
  return adapter;
}

DevToolsClientAdapter::DevToolsClientAdapter(
    scoped_refptr<content::DevToolsAgentHost> agent_host,
    EventCallback event_callback)
    : agent_host_(std::move(agent_host)),
      event_callback_(std::move(event_callback)) {}

DevToolsClientAdapter::~DevToolsClientAdapter() {
  Close();
}

bool DevToolsClientAdapter::Attach() {
  if (attached_) {
    return true;
  }
  if (!agent_host_) {
    return false;
  }

  attached_ = agent_host_->AttachClient(this);
  return attached_;
}

void DevToolsClientAdapter::Close() {
  scoped_refptr<content::DevToolsAgentHost> agent_host = std::move(agent_host_);
  const bool was_attached = attached_;
  attached_ = false;

  if (was_attached && agent_host) {
    agent_host->DetachClient(this);
  }
  CompletePending(DetachedError());
}

std::optional<int> DevToolsClientAdapter::SendCommand(
    std::string method,
    base::DictValue params,
    CommandCallback callback) {
  if (!attached_ || !agent_host_) {
    std::move(callback).Run(
        base::unexpected(Error{.code = ErrorCode::kNotAttached,
                               .message = "DevTools target is not attached"}));
    return std::nullopt;
  }
  if (method.empty()) {
    std::move(callback).Run(
        base::unexpected(InvalidRequestError("DevTools method is empty")));
    return std::nullopt;
  }

  const int command_id = ++next_command_id_;
  base::DictValue command;
  command.Set("id", command_id);
  command.Set("method", std::move(method));
  if (!params.empty()) {
    command.Set("params", std::move(params));
  }

  std::optional<std::string> json_command = base::WriteJson(command);
  if (!json_command) {
    std::move(callback).Run(base::unexpected(
        InvalidRequestError("DevTools command could not be serialized")));
    return std::nullopt;
  }

  pending_commands_.emplace(command_id, std::move(callback));
  agent_host_->DispatchProtocolMessage(this, base::as_byte_span(*json_command));
  return command_id;
}

void DevToolsClientAdapter::DispatchProtocolMessage(
    content::DevToolsAgentHost* agent_host,
    base::span<const uint8_t> message) {
  if (agent_host != agent_host_.get()) {
    return;
  }

  std::string_view message_view(reinterpret_cast<const char*>(message.data()),
                                message.size());
  std::optional<base::Value> parsed = base::JSONReader::Read(
      message_view, base::JSON_PARSE_CHROMIUM_EXTENSIONS);
  if (!parsed || !parsed->is_dict()) {
    return;
  }

  base::DictValue message_dict = std::move(*parsed).TakeDict();
  std::optional<int> command_id = message_dict.FindInt("id");
  if (command_id) {
    HandleResponse(*command_id, std::move(message_dict));
    return;
  }

  HandleEvent(std::move(message_dict));
}

void DevToolsClientAdapter::AgentHostClosed(
    content::DevToolsAgentHost* agent_host) {
  if (agent_host != agent_host_.get()) {
    return;
  }

  agent_host_.reset();
  attached_ = false;
  CompletePending(DetachedError());
}

void DevToolsClientAdapter::CompletePending(Error error) {
  base::flat_map<int, CommandCallback> pending_commands =
      std::move(pending_commands_);
  for (auto& [command_id, callback] : pending_commands) {
    std::move(callback).Run(base::unexpected(error));
  }
}

void DevToolsClientAdapter::HandleResponse(int command_id,
                                           base::DictValue message) {
  auto pending = pending_commands_.find(command_id);
  if (pending == pending_commands_.end()) {
    return;
  }

  CommandCallback callback = std::move(pending->second);
  pending_commands_.erase(pending);

  if (base::DictValue* error = message.FindDict("error")) {
    Error protocol_error{.code = ErrorCode::kProtocolError};
    protocol_error.protocol_code = error->FindInt("code").value_or(0);
    const std::string* protocol_message = error->FindString("message");
    protocol_error.message =
        protocol_message ? *protocol_message : "DevTools command failed";
    std::move(callback).Run(base::unexpected(std::move(protocol_error)));
    return;
  }

  base::DictValue* result = message.FindDict("result");
  if (!result) {
    std::move(callback).Run(
        base::unexpected(Error{.code = ErrorCode::kInvalidResponse,
                               .message = "DevTools response has no result"}));
    return;
  }

  std::move(callback).Run(std::move(*result));
}

void DevToolsClientAdapter::HandleEvent(base::DictValue message) {
  const std::string* method = message.FindString("method");
  if (!method || event_callback_.is_null()) {
    return;
  }

  base::DictValue params;
  if (base::DictValue* event_params = message.FindDict("params")) {
    params = std::move(*event_params);
  }
  event_callback_.Run(*method, std::move(params));
}

}  // namespace cloud_chrome::automation
