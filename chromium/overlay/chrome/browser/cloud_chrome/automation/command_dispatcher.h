// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_COMMAND_DISPATCHER_H_
#define CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_COMMAND_DISPATCHER_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "base/types/expected.h"
#include "base/values.h"
#include "chrome/browser/cloud_chrome/automation/action_router.h"

namespace cloud_chrome::automation {

// Parses authenticated command envelopes away from the UI sequence and posts
// only structured, authenticated work to the UI-owned ActionRouter. The
// dispatcher does not authorize a target itself and never exposes a raw CDP
// transport entry point.
class CommandDispatcher final {
 public:
  enum class ErrorCode {
    kMissingField,
    kInvalidField,
    kDeadlineExceeded,
    kDispatcherUnavailable,
    kActionRejected,
  };

  struct Error {
    ErrorCode code;
    std::optional<ActionRouter::Error> action_error;
    std::string message;
  };

  struct Command {
    std::string request_id;
    ActionRouter::Request request;

    Command();
    Command(std::string request_id, ActionRouter::Request request);
    Command(Command&&);
    Command& operator=(Command&&);
    ~Command();
    Command(const Command&) = delete;
    Command& operator=(const Command&) = delete;
  };

  using ParseResult = base::expected<Command, Error>;
  using Result = base::expected<void, Error>;
  using CompletionCallback = base::OnceCallback<void(Result)>;

  CommandDispatcher(ActionRouter* router,
                    scoped_refptr<base::SequencedTaskRunner> ui_task_runner);
  CommandDispatcher(const CommandDispatcher&) = delete;
  CommandDispatcher& operator=(const CommandDispatcher&) = delete;
  ~CommandDispatcher();

  // `authenticated_principal` is connection context, not a field read from
  // the command envelope. `message` is consumed so params can be moved into
  // the structured request without a second mutable copy.
  static ParseResult Parse(base::DictValue message,
                           std::string authenticated_principal,
                           base::Time now);

  // Posts work to the UI sequence. The callback is dropped safely if this
  // dispatcher is destroyed before the posted work starts.
  void Dispatch(Command command, CompletionCallback callback);

 private:
  void DispatchOnUi(Command command,
                    std::shared_ptr<CompletionCallback> callback_holder);
  void Complete(CompletionCallback callback, ActionRouter::Result result);
  void CompleteImmediately(CompletionCallback callback, Error error);

  raw_ptr<ActionRouter> router_;
  scoped_refptr<base::SequencedTaskRunner> ui_task_runner_;
  base::WeakPtrFactory<CommandDispatcher> weak_factory_{this};
};

}  // namespace cloud_chrome::automation

#endif  // CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_COMMAND_DISPATCHER_H_
