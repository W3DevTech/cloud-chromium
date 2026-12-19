// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/automation/ax_action_executor.h"

#include <utility>

#include "base/strings/string_number_conversions.h"
#include "content/public/browser/render_frame_host.h"
#include "ui/accessibility/ax_action_data.h"
#include "ui/accessibility/ax_tree_id.h"

namespace cloud_chrome::automation {

namespace {

std::string FrameId(content::FrameTreeNodeId id) {
  return "frame-" + base::NumberToString(id.value());
}

bool IsInputMethod(ActionRouter::Method method) {
  return method == ActionRouter::Method::kClick ||
         method == ActionRouter::Method::kFill;
}

}  // namespace

AxActionExecutor::AxActionExecutor(FrameResolver frame_resolver)
    : frame_resolver_(std::move(frame_resolver)) {}

AxActionExecutor::~AxActionExecutor() = default;

// static
ActionRouter::Error AxActionExecutor::ErrorFor(ActionRouter::ErrorCode code,
                                               std::string message) {
  return {.code = code, .message = std::move(message)};
}

void AxActionExecutor::Execute(ActionRouter::Action action,
                               ActionRouter::CompletionCallback callback) {
  if (!IsInputMethod(action.method)) {
    if (callback) {
      std::move(callback).Run(base::unexpected(ErrorFor(
          ActionRouter::ErrorCode::kBackendRejected,
          "AX executor only handles page.click and page.fill")));
    }
    return;
  }

  if (!action.target) {
    if (callback) {
      std::move(callback).Run(base::unexpected(ErrorFor(
          ActionRouter::ErrorCode::kTargetRequired,
          "AX input requires an authorized semantic target")));
    }
    return;
  }
  if (frame_resolver_.is_null()) {
    if (callback) {
      std::move(callback).Run(base::unexpected(ErrorFor(
          ActionRouter::ErrorCode::kExecutorUnavailable,
          "AX input has no live frame resolver")));
    }
    return;
  }

  content::RenderFrameHost* frame = frame_resolver_.Run(action.request);
  if (!frame || !frame->IsRenderFrameLive() || !frame->IsActive()) {
    if (callback) {
      std::move(callback).Run(base::unexpected(ErrorFor(
          ActionRouter::ErrorCode::kExecutorUnavailable,
          "AX input target frame is not live and active")));
    }
    return;
  }

  if (action.target->scope.frame_id != FrameId(frame->GetFrameTreeNodeId()) ||
      action.target->scope.document_generation !=
          action.request.expected_scope.document_generation ||
      action.target->scope.runtime_generation !=
          action.request.expected_runtime_generation) {
    if (callback) {
      std::move(callback).Run(base::unexpected(ErrorFor(
          ActionRouter::ErrorCode::kTargetRejected,
          "AX target frame or generation does not match the live request")));
    }
    return;
  }

  const ui::AXTreeID ax_tree_id = frame->GetAXTreeID();
  if (ax_tree_id == ui::AXTreeIDUnknown()) {
    if (callback) {
      std::move(callback).Run(base::unexpected(ErrorFor(
          ActionRouter::ErrorCode::kExecutorUnavailable,
          "AX target frame has no live accessibility tree")));
    }
    return;
  }

  ui::AXActionData ax_action;
  ax_action.target_tree_id = ax_tree_id;
  ax_action.target_node_id = action.target->ref.node.node_id;
  if (action.method == ActionRouter::Method::kClick) {
    ax_action.action = ax::mojom::Action::kDoDefault;
  } else {
    const std::string* value = action.request.parameters.FindString("value");
    if (!value) {
      if (callback) {
        std::move(callback).Run(base::unexpected(ErrorFor(
            ActionRouter::ErrorCode::kInvalidRequest,
            "page.fill requires a string value")));
      }
      return;
    }
    ax_action.action = ax::mojom::Action::kSetValue;
    ax_action.value = *value;
  }

  // RenderFrameHost owns the browser-to-renderer accessibility action route.
  // It is intentionally used instead of DOM evaluation or an unrestricted
  // DevTools Input command. The ActionRouter has already revalidated the
  // lease, scope, and ref immediately before this call.
  frame->AccessibilityPerformAction(ax_action);
  if (callback) {
    std::move(callback).Run(base::ok());
  }
}

}  // namespace cloud_chrome::automation
