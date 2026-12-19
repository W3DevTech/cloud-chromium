// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/automation/action_router.h"

#include <utility>

#include "base/functional/bind.h"
#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"

namespace cloud_chrome::automation {

namespace {

ActionRouter::Error ErrorFor(ActionRouter::ErrorCode code,
                             std::string message) {
  return {.code = code, .message = std::move(message)};
}

}  // namespace

ActionRouter::ActionRouter(const spaces::SpaceControlLeaseRegistry* leases,
                           const RefRegistry* refs,
                           Executor executor)
    : leases_(leases), refs_(refs), executor_(std::move(executor)) {}

ActionRouter::~ActionRouter() = default;

ActionRouter::Request::Request() = default;

ActionRouter::Request::Request(Request&&) = default;

ActionRouter::Request& ActionRouter::Request::operator=(Request&&) = default;

ActionRouter::Request::~Request() = default;

ActionRouter::Action::Action(Method method,
                             Request request,
                             std::optional<RefRegistry::Binding> target)
    : method(method), request(std::move(request)), target(std::move(target)) {}

ActionRouter::Action::Action(Action&&) = default;

ActionRouter::Action& ActionRouter::Action::operator=(Action&&) = default;

ActionRouter::Action::~Action() = default;

// static
std::optional<ActionRouter::Method> ActionRouter::ParseMethod(
    std::string_view method) {
  if (method == "page.goto") {
    return Method::kGoto;
  }
  if (method == "page.snapshot") {
    return Method::kSnapshot;
  }
  if (method == "page.screenshot") {
    return Method::kScreenshot;
  }
  if (method == "page.click") {
    return Method::kClick;
  }
  if (method == "page.fill") {
    return Method::kFill;
  }
  if (method == "page.key_press") {
    return Method::kKeyPress;
  }
  if (method == "page.mouse_click") {
    return Method::kMouseClick;
  }
  if (method == "page.evaluate") {
    return Method::kEvaluate;
  }
  if (method == "page.wait_for") {
    return Method::kWaitFor;
  }
  if (method == "page.dialog.accept") {
    return Method::kAcceptDialog;
  }
  if (method == "page.dialog.dismiss") {
    return Method::kDismissDialog;
  }
  if (method == "page.file_chooser.set_files") {
    return Method::kSetFileChooserFiles;
  }
  if (method == "page.download.save") {
    return Method::kSaveDownload;
  }
  if (method == "page.download.cancel") {
    return Method::kCancelDownload;
  }
  return std::nullopt;
}

// static
bool ActionRouter::RequiresTarget(Method method) {
  return method == Method::kClick || method == Method::kFill;
}

ActionRouter::AuthorizationResult ActionRouter::Authorize(
    Request request,
    base::Time now) const {
  return AuthorizeRequest(std::move(request), now);
}

ActionRouter::AuthorizationResult ActionRouter::AuthorizeRequest(
    Request request,
    base::Time now) const {
  if (!leases_) {
    return base::unexpected(ErrorFor(
        ErrorCode::kMissingLeaseRegistry,
        "action authorization requires a control lease registry"));
  }
  if (!refs_) {
    return base::unexpected(ErrorFor(
        ErrorCode::kMissingRefRegistry,
        "action authorization requires a ref registry"));
  }

  const std::optional<Method> method = ParseMethod(request.method);
  if (!method) {
    return base::unexpected(ErrorFor(
        ErrorCode::kUnsupportedMethod,
        "method is not an allowlisted Space-scoped page action"));
  }
  if (!spaces::SpaceControlLeaseRegistry::IsValidSpaceId(
          request.space_id) ||
      request.page_id.empty() || request.principal_id.empty() ||
      request.expected_epoch == 0 || request.expected_runtime_generation == 0 ||
      request.deadline.is_null()) {
    return base::unexpected(
        ErrorFor(ErrorCode::kInvalidRequest,
                 "action request is missing a valid Space, page, principal, "
                 "lease, runtime, or deadline binding"));
  }
  if (request.deadline <= now) {
    return base::unexpected(
        ErrorFor(ErrorCode::kDeadlineExceeded, "action deadline has expired"));
  }

  const bool has_target = request.target_ref.has_value();
  if (RequiresTarget(*method) && !has_target) {
    return base::unexpected(
        ErrorFor(ErrorCode::kTargetRequired,
                 "this page action requires a semantic target ref"));
  }
  if (!RequiresTarget(*method) && has_target) {
    return base::unexpected(
        ErrorFor(ErrorCode::kUnexpectedTarget,
                 "this page action cannot carry a semantic target ref"));
  }

  switch (leases_->CheckCommand(
      request.space_id, request.expected_epoch,
      request.expected_runtime_generation, now)) {
    case spaces::SpaceControlLeaseRegistry::FenceResult::kNotAuthorized:
      return base::unexpected(
          ErrorFor(ErrorCode::kNotAuthorized,
                   "Space has no active command lease"));
    case spaces::SpaceControlLeaseRegistry::FenceResult::kLeaseStale:
      return base::unexpected(
          ErrorFor(ErrorCode::kLeaseStale,
                   "command lease epoch is stale or expired"));
    case spaces::SpaceControlLeaseRegistry::FenceResult::kRuntimeReplaced:
      return base::unexpected(
          ErrorFor(ErrorCode::kRuntimeReplaced,
                   "command runtime generation is no longer current"));
    case spaces::SpaceControlLeaseRegistry::FenceResult::kAllowed:
      break;
  }

  if (!leases_->IsCurrentPrincipal(request.space_id, request.principal_id,
                                   now)) {
    return base::unexpected(
        ErrorFor(ErrorCode::kPrincipalMismatch,
                 "command principal does not hold the current lease"));
  }

  const std::optional<spaces::SpaceControlLeaseRegistry::Lease> lease =
      leases_->GetLease(request.space_id);
  if (!lease ||
      lease->holder != spaces::SpaceControlLeaseRegistry::Holder::kAgent) {
    return base::unexpected(
        ErrorFor(ErrorCode::kNotAgentOwner,
                 "native page actions require an agent-owned lease"));
  }

  std::optional<RefRegistry::Binding> target;
  if (has_target) {
    if (request.expected_scope.space_id != request.space_id ||
        request.expected_scope.page_id != request.page_id ||
        request.expected_scope.frame_id.empty() ||
        request.expected_scope.document_generation == 0 ||
        request.expected_scope.runtime_generation !=
            request.expected_runtime_generation) {
      return base::unexpected(
          ErrorFor(ErrorCode::kInvalidRequest,
                   "target scope does not match the action authority binding"));
    }

    RefRegistry::ResolveResult resolved = refs_->ResolveInScope(
        *request.target_ref, request.expected_scope);
    if (!resolved.has_value()) {
      Error error = ErrorFor(
          ErrorCode::kTargetRejected,
          "target ref is stale or outside the requested Space/page scope");
      error.ref_error = resolved.error();
      return base::unexpected(std::move(error));
    }
    target = std::move(*resolved);
  }

  return base::ok(
      Action(*method, std::move(request), std::move(target)));
}

std::optional<ActionRouter::Error> ActionRouter::Reauthorize(
    Action* action,
    base::Time now) const {
  if (!action) {
    return ErrorFor(ErrorCode::kInvalidRequest,
                    "cannot reauthorize a null action");
  }
  if (action->request.deadline <= now) {
    return ErrorFor(ErrorCode::kDeadlineExceeded,
                    "queued action deadline has expired");
  }

  switch (leases_->CheckCommand(
      action->request.space_id, action->request.expected_epoch,
      action->request.expected_runtime_generation, now)) {
    case spaces::SpaceControlLeaseRegistry::FenceResult::kNotAuthorized:
      return ErrorFor(ErrorCode::kNotAuthorized,
                      "Space has no active command lease");
    case spaces::SpaceControlLeaseRegistry::FenceResult::kLeaseStale:
      return ErrorFor(ErrorCode::kLeaseStale,
                      "queued action lease epoch is stale or expired");
    case spaces::SpaceControlLeaseRegistry::FenceResult::kRuntimeReplaced:
      return ErrorFor(ErrorCode::kRuntimeReplaced,
                      "queued action runtime generation is no longer current");
    case spaces::SpaceControlLeaseRegistry::FenceResult::kAllowed:
      break;
  }

  if (!leases_->IsCurrentPrincipal(action->request.space_id,
                                   action->request.principal_id, now)) {
    return ErrorFor(ErrorCode::kPrincipalMismatch,
                    "queued action principal no longer holds the lease");
  }

  const std::optional<spaces::SpaceControlLeaseRegistry::Lease> lease =
      leases_->GetLease(action->request.space_id);
  if (!lease ||
      lease->holder != spaces::SpaceControlLeaseRegistry::Holder::kAgent) {
    return ErrorFor(ErrorCode::kNotAgentOwner,
                    "queued page actions require an agent-owned lease");
  }

  if (action->target) {
    RefRegistry::ResolveResult resolved = refs_->ResolveInScope(
        action->target->ref, action->request.expected_scope);
    if (!resolved.has_value()) {
      Error error = ErrorFor(
          ErrorCode::kTargetRejected,
          "queued action target became stale or left its authority scope");
      error.ref_error = resolved.error();
      return error;
    }
    action->target = std::move(*resolved);
  }
  return std::nullopt;
}

void ActionRouter::Dispatch(Request request, CompletionCallback callback) {
  AuthorizationResult authorized =
      AuthorizeRequest(std::move(request), base::Time::Now());
  if (!authorized.has_value()) {
    CompleteImmediately(std::move(callback), std::move(authorized.error()));
    return;
  }
  if (executor_.is_null()) {
    CompleteImmediately(
        std::move(callback),
        ErrorFor(ErrorCode::kExecutorUnavailable,
                 "no native action executor is attached"));
    return;
  }

  const QueueKey key =
      {authorized->request.space_id, authorized->request.page_id};
  queues_[key].push_back(
      PendingAction{.action = std::move(*authorized),
                    .callback = std::move(callback)});
  ++queued_action_count_;
  StartNext(key);
}

void ActionRouter::StartNext(const QueueKey& key) {
  auto queue_it = queues_.find(key);
  if (queue_it == queues_.end() || queue_it->second.empty()) {
    running_pages_.erase(key);
    queues_.erase(key);
    return;
  }
  if (running_pages_.contains(key) && running_pages_.at(key)) {
    return;
  }

  running_pages_[key] = true;
  PendingAction& pending = queue_it->second.front();
  if (std::optional<Error> error =
          Reauthorize(&pending.action, base::Time::Now())) {
    Complete(key, base::unexpected(std::move(*error)));
    return;
  }

  executor_.Run(
      std::move(pending.action),
      base::BindOnce(&ActionRouter::Complete, weak_factory_.GetWeakPtr(), key));
}

void ActionRouter::Complete(const QueueKey& key, Result result) {
  auto queue_it = queues_.find(key);
  if (queue_it == queues_.end() || queue_it->second.empty()) {
    return;
  }

  PendingAction pending = std::move(queue_it->second.front());
  queue_it->second.pop_front();
  --queued_action_count_;
  running_pages_[key] = false;

  base::WeakPtr<ActionRouter> alive = weak_factory_.GetWeakPtr();
  if (pending.callback) {
    std::move(pending.callback).Run(std::move(result));
  }
  if (!alive) {
    return;
  }
  StartNext(key);
}

void ActionRouter::CompleteImmediately(CompletionCallback callback,
                                        Error error) {
  if (callback) {
    std::move(callback).Run(base::unexpected(std::move(error)));
  }
}

}  // namespace cloud_chrome::automation
