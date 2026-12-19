// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/automation/devtools_action_executor.h"

#include <utility>

#include "base/functional/bind.h"

namespace cloud_chrome::automation {

namespace {

ActionRouter::Error BackendError(std::string message) {
  return {.code = ActionRouter::ErrorCode::kBackendRejected,
          .message = std::move(message)};
}

}  // namespace

DevToolsActionExecutor::ProtocolCommand::ProtocolCommand(
    std::string method,
    base::DictValue params)
    : method(std::move(method)), params(std::move(params)) {}

DevToolsActionExecutor::ProtocolCommand::ProtocolCommand(ProtocolCommand&&) =
    default;

DevToolsActionExecutor::ProtocolCommand&
DevToolsActionExecutor::ProtocolCommand::operator=(ProtocolCommand&&) =
    default;

DevToolsActionExecutor::ProtocolCommand::~ProtocolCommand() = default;

DevToolsActionExecutor::DevToolsActionExecutor(
    AdapterResolver adapter_resolver)
    : adapter_resolver_(std::move(adapter_resolver)) {}

DevToolsActionExecutor::~DevToolsActionExecutor() = default;

// static
DevToolsActionExecutor::TranslationResult
DevToolsActionExecutor::TranslateForTesting(
    const ActionRouter::Action& action) {
  return Translate(action);
}

// static
DevToolsActionExecutor::TranslationResult DevToolsActionExecutor::Translate(
    const ActionRouter::Action& action) {
  const base::DictValue& source = action.request.parameters;
  switch (action.method) {
    case ActionRouter::Method::kGoto: {
      const std::string* url = source.FindString("url");
      if (!url || url->empty()) {
        return base::unexpected(
            BackendError("page.goto requires a non-empty url"));
      }
      base::DictValue params;
      params.Set("url", *url);
      return base::ok(ProtocolCommand("Page.navigate", std::move(params)));
    }
    case ActionRouter::Method::kScreenshot: {
      if (source.FindBool("fullPage").value_or(false)) {
        return base::unexpected(BackendError(
            "full-page screenshots require the bounded native capture path"));
      }
      const std::string* format = source.FindString("format");
      if (format && *format != "png" && *format != "jpeg") {
        return base::unexpected(
            BackendError("page.screenshot format must be png or jpeg"));
      }
      base::DictValue params;
      params.Set("format", format ? *format : "png");
      return base::ok(
          ProtocolCommand("Page.captureScreenshot", std::move(params)));
    }
    case ActionRouter::Method::kEvaluate: {
      const std::string* expression = source.FindString("expression");
      if (!expression || expression->empty()) {
        return base::unexpected(
            BackendError("page.evaluate requires a non-empty expression"));
      }
      base::DictValue params;
      params.Set("expression", *expression);
      params.Set("returnByValue", true);
      if (const base::ListValue* args = source.FindList("args")) {
        params.Set("arguments", args->Clone());
      }
      return base::ok(
          ProtocolCommand("Runtime.evaluate", std::move(params)));
    }
    case ActionRouter::Method::kClick:
    case ActionRouter::Method::kFill:
      return base::unexpected(BackendError(
          "semantic click/fill require a native AX input target; raw DOM "
          "fallback is disabled"));
    case ActionRouter::Method::kSnapshot:
    case ActionRouter::Method::kKeyPress:
    case ActionRouter::Method::kMouseClick:
    case ActionRouter::Method::kWaitFor:
    case ActionRouter::Method::kAcceptDialog:
    case ActionRouter::Method::kDismissDialog:
    case ActionRouter::Method::kSetFileChooserFiles:
    case ActionRouter::Method::kSaveDownload:
    case ActionRouter::Method::kCancelDownload:
      return base::unexpected(
          BackendError("product action has no DevTools executor mapping yet"));
  }
}

void DevToolsActionExecutor::Execute(ActionRouter::Action action,
                                      ActionRouter::CompletionCallback callback) {
  TranslationResult translated = Translate(action);
  if (!translated.has_value()) {
    if (callback) {
      std::move(callback).Run(base::unexpected(std::move(translated.error())));
    }
    return;
  }

  if (adapter_resolver_.is_null()) {
    if (callback) {
      std::move(callback).Run(base::unexpected(ActionRouter::Error{
          .code = ActionRouter::ErrorCode::kExecutorUnavailable,
          .message = "no DevTools page-target resolver is attached"}));
    }
    return;
  }

  // The resolver is intentionally called with the already-authorized product
  // request. It must return only the adapter bound to that Space/page.
  DevToolsClientAdapter* adapter = adapter_resolver_.Run(action.request);
  if (!adapter) {
    if (callback) {
      std::move(callback).Run(base::unexpected(ActionRouter::Error{
          .code = ActionRouter::ErrorCode::kExecutorUnavailable,
          .message = "Space/page has no attached DevTools target"}));
    }
    return;
  }

  adapter->SendCommand(
      std::move(translated->method), std::move(translated->params),
      base::BindOnce(&DevToolsActionExecutor::CompleteCommand,
                     std::move(callback)));
}

// static
void DevToolsActionExecutor::CompleteCommand(
    ActionRouter::CompletionCallback callback,
    DevToolsClientAdapter::CommandResult result) {
  if (!callback) {
    return;
  }
  if (result.has_value()) {
    std::move(callback).Run(base::ok());
    return;
  }

  const DevToolsClientAdapter::Error& error = result.error();
  ActionRouter::ErrorCode code = ActionRouter::ErrorCode::kBackendRejected;
  if (error.code == DevToolsClientAdapter::ErrorCode::kDetachedTarget) {
    code = ActionRouter::ErrorCode::kOutcomeUnknown;
  } else if (error.code == DevToolsClientAdapter::ErrorCode::kNotAttached ||
             error.code == DevToolsClientAdapter::ErrorCode::kAttachFailed) {
    code = ActionRouter::ErrorCode::kExecutorUnavailable;
  }
  ActionRouter::Error action_error{.code = code, .message = error.message};
  std::move(callback).Run(base::unexpected(std::move(action_error)));
}

}  // namespace cloud_chrome::automation
