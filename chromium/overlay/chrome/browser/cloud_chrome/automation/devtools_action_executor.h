// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_DEVTOOLS_ACTION_EXECUTOR_H_
#define CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_DEVTOOLS_ACTION_EXECUTOR_H_

#include <string>

#include "base/functional/callback.h"
#include "base/types/expected.h"
#include "base/values.h"
#include "chrome/browser/cloud_chrome/automation/action_router.h"
#include "chrome/browser/cloud_chrome/automation/devtools_client_adapter.h"

namespace cloud_chrome::automation {

// Implements the first replaceable ActionRouter backend using the already
// attached in-process tab adapter. Only product-level page commands are
// translated; arbitrary CDP methods never reach DevToolsClientAdapter.
class DevToolsActionExecutor final {
 public:
  struct ProtocolCommand {
    std::string method;
    base::DictValue params;

    ProtocolCommand(std::string method, base::DictValue params);
    ProtocolCommand(ProtocolCommand&&);
    ProtocolCommand& operator=(ProtocolCommand&&);
    ~ProtocolCommand();
    ProtocolCommand(const ProtocolCommand&) = delete;
    ProtocolCommand& operator=(const ProtocolCommand&) = delete;
  };

  using TranslationResult =
      base::expected<ProtocolCommand, ActionRouter::Error>;
  using AdapterResolver =
      base::RepeatingCallback<DevToolsClientAdapter*(
          const ActionRouter::Request&)>;

  explicit DevToolsActionExecutor(AdapterResolver adapter_resolver);
  DevToolsActionExecutor(const DevToolsActionExecutor&) = delete;
  DevToolsActionExecutor& operator=(const DevToolsActionExecutor&) = delete;
  ~DevToolsActionExecutor();

  // Translates a product action without requiring a live browser target.
  // This is the deterministic seam used by unit tests and review tooling.
  static TranslationResult TranslateForTesting(
      const ActionRouter::Action& action);

  // Resolves the already-authorized Space/page target and sends one
  // allowlisted DevTools command through the in-process adapter.
  void Execute(ActionRouter::Action action,
               ActionRouter::CompletionCallback callback);

 private:
  static TranslationResult Translate(const ActionRouter::Action& action);
  static void CompleteCommand(ActionRouter::CompletionCallback callback,
                              DevToolsClientAdapter::CommandResult result);

  AdapterResolver adapter_resolver_;
};

}  // namespace cloud_chrome::automation

#endif  // CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_DEVTOOLS_ACTION_EXECUTOR_H_
