// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/automation/snapshot_builder.h"

#include <algorithm>
#include <set>
#include <utility>

#include "base/functional/bind.h"
#include "ui/accessibility/ax_attributes.h"
#include "ui/accessibility/ax_mode.h"

namespace cloud_chrome::automation {

namespace {

SnapshotBuilder::Error InvalidMaxNodesError() {
  return {.code = SnapshotBuilder::ErrorCode::kInvalidMaxNodes,
          .message = "AX snapshot max_nodes must be between 1 and 4096"};
}

SnapshotBuilder::Error InvalidTimeoutError() {
  return {.code = SnapshotBuilder::ErrorCode::kInvalidTimeout,
          .message = "AX snapshot timeout must be between 1ms and 30s"};
}

content::WebContents::AXTreeSnapshotPolicy ToContentPolicy(
    SnapshotBuilder::CrossFramePolicy policy) {
  switch (policy) {
    case SnapshotBuilder::CrossFramePolicy::kAll:
      return content::WebContents::AXTreeSnapshotPolicy::kAll;
    case SnapshotBuilder::CrossFramePolicy::kSameOriginDirectDescendants:
      return content::WebContents::AXTreeSnapshotPolicy::
          kSameOriginDirectDescendants;
  }
}

}  // namespace

SnapshotBuilder::SnapshotBuilder() = default;

void SnapshotBuilder::Request(content::WebContents* web_contents,
                              size_t max_nodes,
                              base::TimeDelta timeout,
                              CrossFramePolicy cross_frame_policy,
                              Callback callback,
                              Overflow overflow) {
  if (max_nodes == 0 || max_nodes > kMaxNodes) {
    std::move(callback).Run(base::unexpected(InvalidMaxNodesError()));
    return;
  }
  if (timeout < base::Milliseconds(1) || timeout > base::Seconds(30)) {
    std::move(callback).Run(base::unexpected(InvalidTimeoutError()));
    return;
  }
  if (!web_contents) {
    std::move(callback).Run(
        base::unexpected(Error{.code = ErrorCode::kNullWebContents,
                               .message = "AX snapshot requires WebContents"}));
    return;
  }

  const uint64_t generation = next_generation_++;
  ui::AXMode mode = ui::kAXModeComplete;
  size_t requested_nodes = max_nodes;
  if (overflow == Overflow::kTruncate) {
    // Inline text boxes only repeat their text node and roughly double the
    // text nodes. The renderer is asked for more than is kept, so that the cut
    // is made here and is known.
    mode.set_mode(ui::AXMode::kInlineTextBoxes, false);
    requested_nodes = kMaxNodes;
  }
  web_contents->RequestAXTreeSnapshot(
      base::BindOnce(&SnapshotBuilder::OnSnapshot, std::move(callback),
                     generation, max_nodes, cross_frame_policy, overflow),
      mode, requested_nodes, timeout, ToContentPolicy(cross_frame_policy));
}

// static
SnapshotBuilder::Result SnapshotBuilder::BuildForTesting(
    const ui::AXTreeUpdate& update,
    uint64_t generation,
    size_t max_nodes,
    CrossFramePolicy cross_frame_policy,
    Overflow overflow) {
  if (generation == 0) {
    return base::unexpected(
        Error{.code = ErrorCode::kInvalidGeneration,
              .message = "AX snapshot generation must be non-zero"});
  }
  if (max_nodes == 0 || max_nodes > kMaxNodes) {
    return base::unexpected(InvalidMaxNodesError());
  }
  if (overflow == Overflow::kFail && update.nodes.size() > max_nodes) {
    return base::unexpected(
        Error{.code = ErrorCode::kNodeLimitExceeded,
              .message = "AX snapshot exceeded the requested node limit"});
  }

  Snapshot snapshot;
  snapshot.generation = generation;
  snapshot.root_id = update.root_id;
  snapshot.cross_frame_policy = cross_frame_policy;
  const size_t kept = std::min(update.nodes.size(), max_nodes);
  snapshot.truncated = kept < update.nodes.size();
  snapshot.nodes.reserve(kept);
  std::set<int32_t> kept_ids;
  if (overflow == Overflow::kTruncate) {
    for (size_t i = 0; i < kept; ++i) {
      kept_ids.insert(update.nodes[i].id);
    }
  }
  // What is in a password field, given as dots by the renderer, would still say
  // how long the password is. Parents come before their children.
  std::set<int32_t> in_protected;
  for (size_t i = 0; i < kept; ++i) {
    const ui::AXNodeData& node_data = update.nodes[i];
    const bool inside = in_protected.contains(node_data.id);
    const bool is_protected =
        inside || node_data.HasState(ax::mojom::State::kProtected);
    if (is_protected) {
      in_protected.insert(node_data.child_ids.begin(),
                          node_data.child_ids.end());
    }
    Node node;
    node.ref = {.snapshot_generation = generation, .node_id = node_data.id};
    node.role = node_data.role;
    if (!inside &&
        node_data.HasStringAttribute(ax::mojom::StringAttribute::kName)) {
      node.name =
          node_data.GetStringAttribute(ax::mojom::StringAttribute::kName);
    }
    if (!is_protected &&
        node_data.HasStringAttribute(ax::mojom::StringAttribute::kValue)) {
      node.value =
          node_data.GetStringAttribute(ax::mojom::StringAttribute::kValue);
    }
    switch (node_data.GetCheckedState()) {
      case ax::mojom::CheckedState::kTrue:
        node.checked = "true";
        break;
      case ax::mojom::CheckedState::kFalse:
        node.checked = "false";
        break;
      case ax::mojom::CheckedState::kMixed:
        node.checked = "mixed";
        break;
      case ax::mojom::CheckedState::kNone:
        break;
    }
    node.selected =
        node_data.GetBoolAttribute(ax::mojom::BoolAttribute::kSelected);
    node.disabled =
        node_data.GetRestriction() == ax::mojom::Restriction::kDisabled;
    node.readonly =
        node_data.GetRestriction() == ax::mojom::Restriction::kReadOnly;
    node.required = node_data.HasState(ax::mojom::State::kRequired);
    node.invalid = node_data.GetInvalidState() != ax::mojom::InvalidState::kNone &&
                   node_data.GetInvalidState() != ax::mojom::InvalidState::kFalse;
    if (node_data.HasState(ax::mojom::State::kExpanded)) {
      node.expanded = true;
    } else if (node_data.HasState(ax::mojom::State::kCollapsed)) {
      node.expanded = false;
    }
    if (node_data.role == ax::mojom::Role::kLink) {
      node.url =
          node_data.GetStringAttribute(ax::mojom::StringAttribute::kUrl);
    }
    if (overflow == Overflow::kTruncate) {
      // A child that is not here was cut, by this function or the renderer.
      for (int32_t child_id : node_data.child_ids) {
        if (kept_ids.contains(child_id)) {
          node.child_ids.push_back(child_id);
        } else {
          snapshot.truncated = true;
        }
      }
    } else {
      node.child_ids = node_data.child_ids;
    }
    snapshot.nodes.push_back(std::move(node));
  }
  return snapshot;
}

// static
void SnapshotBuilder::OnSnapshot(Callback callback,
                                 uint64_t generation,
                                 size_t max_nodes,
                                 CrossFramePolicy cross_frame_policy,
                                 Overflow overflow,
                                 ui::AXTreeUpdate& update) {
  std::move(callback).Run(BuildForTesting(update, generation, max_nodes,
                                          cross_frame_policy, overflow));
}

}  // namespace cloud_chrome::automation
