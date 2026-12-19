// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_ACTION_ROUTER_H_
#define CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_ACTION_ROUTER_H_

#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "base/containers/flat_map.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "base/types/expected.h"
#include "base/values.h"
#include "chrome/browser/cloud_chrome/automation/ref_registry.h"

namespace cloud_chrome::spaces {
class SpaceControlLeaseRegistry;
}  // namespace cloud_chrome::spaces

namespace cloud_chrome::automation {

// Validates and serializes product-level page actions. The executor is a
// replaceable native backend: it receives an already-authorized action and
// must complete it exactly once. The router remains the single authority seam
// for lease, runtime, target, and per-page ordering checks.
class ActionRouter final {
 public:
  enum class Method {
    kGoto,
    kSnapshot,
    kScreenshot,
    kClick,
    kFill,
    kKeyPress,
    kMouseClick,
    kEvaluate,
    kWaitFor,
    kAcceptDialog,
    kDismissDialog,
    kSetFileChooserFiles,
    kSaveDownload,
    kCancelDownload,
  };

  enum class ErrorCode {
    kMissingLeaseRegistry,
    kMissingRefRegistry,
    kInvalidRequest,
    kUnsupportedMethod,
    kNotAuthorized,
    kNotAgentOwner,
    kLeaseStale,
    kRuntimeReplaced,
    kPrincipalMismatch,
    kDeadlineExceeded,
    kTargetRequired,
    kUnexpectedTarget,
    kTargetRejected,
    kExecutorUnavailable,
    kBackendRejected,
    kOutcomeUnknown,
  };

  struct Error {
    ErrorCode code;
    std::optional<RefRegistry::Error> ref_error;
    std::string message;
  };

  struct Request {
    std::string method;
    std::string space_id;
    std::string page_id;
    std::string principal_id;
    uint64_t expected_epoch = 0;
    uint64_t expected_runtime_generation = 0;
    base::Time deadline;
    RefRegistry::Scope expected_scope;
    std::optional<RefRegistry::Ref> target_ref;
    base::DictValue parameters;

    Request();
    Request(Request&&);
    Request& operator=(Request&&);
    ~Request();
    Request(const Request&) = delete;
    Request& operator=(const Request&) = delete;
  };

  struct Action {
    Method method;
    Request request;
    std::optional<RefRegistry::Binding> target;

    Action(Method method,
           Request request,
           std::optional<RefRegistry::Binding> target);
    Action(Action&&);
    Action& operator=(Action&&);
    ~Action();
    Action(const Action&) = delete;
    Action& operator=(const Action&) = delete;
  };

  using AuthorizationResult = base::expected<Action, Error>;
  using Result = base::expected<void, Error>;
  using CompletionCallback = base::OnceCallback<void(Result)>;
  using Executor =
      base::RepeatingCallback<void(Action, CompletionCallback)>;

  ActionRouter(const spaces::SpaceControlLeaseRegistry* leases,
               const RefRegistry* refs,
               Executor executor);
  ActionRouter(const ActionRouter&) = delete;
  ActionRouter& operator=(const ActionRouter&) = delete;
  ~ActionRouter();

  // Validates one request at the supplied time. The overload is useful for
  // deterministic callers and tests; Dispatch uses base::Time::Now().
  AuthorizationResult Authorize(Request request, base::Time now) const;

  // Validates and queues an action. Actions for one Space/page execute in
  // request order; actions for different pages may execute concurrently.
  void Dispatch(Request request, CompletionCallback callback);

  size_t queued_action_count() const { return queued_action_count_; }

 private:
  struct PendingAction {
    Action action;
    CompletionCallback callback;
  };

  static std::optional<Method> ParseMethod(std::string_view method);
  static bool RequiresTarget(Method method);

  AuthorizationResult AuthorizeRequest(Request request,
                                       base::Time now) const;
  std::optional<Error> Reauthorize(Action* action, base::Time now) const;
  using QueueKey = std::pair<std::string, std::string>;

  void StartNext(const QueueKey& key);
  void Complete(const QueueKey& key, Result result);
  void CompleteImmediately(CompletionCallback callback, Error error);

  raw_ptr<const spaces::SpaceControlLeaseRegistry> leases_;
  raw_ptr<const RefRegistry> refs_;
  Executor executor_;
  base::flat_map<QueueKey, std::deque<PendingAction>> queues_;
  base::flat_map<QueueKey, bool> running_pages_;
  size_t queued_action_count_ = 0;
  base::WeakPtrFactory<ActionRouter> weak_factory_{this};
};

}  // namespace cloud_chrome::automation

#endif  // CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_ACTION_ROUTER_H_
