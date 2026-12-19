// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/automation/command_dispatcher.h"

#include <cmath>
#include <limits>
#include <utility>

#include "base/functional/bind.h"

namespace cloud_chrome::automation {

namespace {

constexpr char kProtocolVersion[] = "v1";

CommandDispatcher::Error ErrorFor(CommandDispatcher::ErrorCode code,
                                  std::string message) {
  return {.code = code, .message = std::move(message)};
}

std::optional<uint64_t> ReadNonNegativeInteger(const base::Value* value) {
  if (!value) {
    return std::nullopt;
  }
  const std::optional<double> number = value->GetIfDouble();
  if (!number || !std::isfinite(*number) || *number < 0 ||
      std::trunc(*number) != *number ||
      *number >= static_cast<double>(std::numeric_limits<uint64_t>::max())) {
    return std::nullopt;
  }
  return static_cast<uint64_t>(*number);
}

}  // namespace

CommandDispatcher::Command::Command() = default;

CommandDispatcher::Command::Command(std::string request_id,
                                    ActionRouter::Request request)
    : request_id(std::move(request_id)), request(std::move(request)) {}

CommandDispatcher::Command::Command(Command&&) = default;

CommandDispatcher::Command& CommandDispatcher::Command::operator=(Command&&) =
    default;

CommandDispatcher::Command::~Command() = default;

CommandDispatcher::CommandDispatcher(
    ActionRouter* router,
    scoped_refptr<base::SequencedTaskRunner> ui_task_runner)
    : router_(router), ui_task_runner_(std::move(ui_task_runner)) {}

CommandDispatcher::~CommandDispatcher() = default;

// static
CommandDispatcher::ParseResult CommandDispatcher::Parse(
    base::DictValue message,
    std::string authenticated_principal,
    base::Time now) {
  if (authenticated_principal.empty()) {
    return base::unexpected(
        ErrorFor(ErrorCode::kInvalidField,
                 "authenticated principal must not be empty"));
  }

  const std::string* protocol_version = message.FindString("protocolVersion");
  if (!protocol_version || *protocol_version != kProtocolVersion) {
    return base::unexpected(
        ErrorFor(ErrorCode::kInvalidField, "unsupported protocol version"));
  }

  const std::string* request_id = message.FindString("requestId");
  if (!request_id || request_id->empty()) {
    return base::unexpected(
        ErrorFor(ErrorCode::kMissingField, "requestId must not be empty"));
  }
  const std::string* space_id = message.FindString("spaceId");
  if (!space_id || space_id->empty()) {
    return base::unexpected(
        ErrorFor(ErrorCode::kMissingField, "spaceId must not be empty"));
  }
  const std::string* page_id = message.FindString("pageId");
  if (!page_id || page_id->empty()) {
    return base::unexpected(
        ErrorFor(ErrorCode::kMissingField,
                 "native page actions require pageId"));
  }
  const std::string* method = message.FindString("method");
  if (!method || method->empty()) {
    return base::unexpected(
        ErrorFor(ErrorCode::kMissingField, "method must not be empty"));
  }

  const std::optional<uint64_t> expected_epoch =
      ReadNonNegativeInteger(message.Find("expectedEpoch"));
  if (!expected_epoch) {
    return base::unexpected(
        ErrorFor(ErrorCode::kInvalidField, "expectedEpoch must be an integer"));
  }
  const std::optional<uint64_t> expected_runtime_generation =
      ReadNonNegativeInteger(message.Find("expectedRuntimeGeneration"));
  if (!expected_runtime_generation) {
    return base::unexpected(ErrorFor(
        ErrorCode::kInvalidField,
        "expectedRuntimeGeneration must be an integer"));
  }

  std::optional<uint64_t> expected_document_generation;
  if (const base::Value* value =
          message.Find("expectedDocumentGeneration")) {
    expected_document_generation = ReadNonNegativeInteger(value);
    if (!expected_document_generation) {
      return base::unexpected(ErrorFor(
          ErrorCode::kInvalidField,
          "expectedDocumentGeneration must be an integer"));
    }
  }

  const std::optional<uint64_t> deadline_ms =
      ReadNonNegativeInteger(message.Find("deadlineMs"));
  if (!deadline_ms ||
      *deadline_ms >=
          static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
    return base::unexpected(
        ErrorFor(ErrorCode::kInvalidField, "deadlineMs must be an integer"));
  }
  const base::Time deadline = base::Time::FromMillisecondsSinceUnixEpoch(
      static_cast<int64_t>(*deadline_ms));
  if (deadline <= now) {
    return base::unexpected(
        ErrorFor(ErrorCode::kDeadlineExceeded, "command deadline has expired"));
  }

  base::DictValue* params = message.FindDict("params");
  if (!params) {
    return base::unexpected(ErrorFor(
        ErrorCode::kInvalidField, "params must be a JSON object"));
  }

  ActionRouter::Request request;
  request.method = *method;
  request.space_id = *space_id;
  request.page_id = *page_id;
  request.principal_id = std::move(authenticated_principal);
  request.expected_epoch = *expected_epoch;
  request.expected_runtime_generation = *expected_runtime_generation;
  request.deadline = deadline;
  request.expected_scope = {
      .space_id = *space_id,
      .page_id = *page_id,
      .document_generation = expected_document_generation.value_or(0),
      .runtime_generation = *expected_runtime_generation,
  };
  request.parameters = std::move(*params);

  return base::ok(Command(*request_id, std::move(request)));
}

void CommandDispatcher::Dispatch(Command command,
                                  CompletionCallback callback) {
  if (!router_ || !ui_task_runner_) {
    CompleteImmediately(
        std::move(callback),
        ErrorFor(ErrorCode::kDispatcherUnavailable,
                 "command dispatcher requires a router and UI task runner"));
    return;
  }

  auto callback_holder =
      std::make_shared<CompletionCallback>(std::move(callback));
  if (!ui_task_runner_->PostTask(
          FROM_HERE,
          base::BindOnce(&CommandDispatcher::DispatchOnUi,
                         weak_factory_.GetWeakPtr(), std::move(command),
                         callback_holder))) {
    CompleteImmediately(
        std::move(*callback_holder),
        ErrorFor(ErrorCode::kDispatcherUnavailable,
                 "UI task runner rejected the command"));
  }
}

void CommandDispatcher::DispatchOnUi(Command command,
                                     std::shared_ptr<CompletionCallback>
                                         callback_holder) {
  router_->Dispatch(
      std::move(command.request),
      base::BindOnce(&CommandDispatcher::Complete, weak_factory_.GetWeakPtr(),
                     std::move(*callback_holder)));
}

void CommandDispatcher::Complete(CompletionCallback callback,
                                  ActionRouter::Result result) {
  if (!callback) {
    return;
  }
  if (result.has_value()) {
    std::move(callback).Run(base::ok());
    return;
  }
  Error error = ErrorFor(ErrorCode::kActionRejected,
                         "action router rejected the command");
  error.action_error = std::move(result.error());
  error.message = error.action_error->message;
  std::move(callback).Run(base::unexpected(std::move(error)));
}

void CommandDispatcher::CompleteImmediately(CompletionCallback callback,
                                              Error error) {
  if (callback) {
    std::move(callback).Run(base::unexpected(std::move(error)));
  }
}

}  // namespace cloud_chrome::automation
