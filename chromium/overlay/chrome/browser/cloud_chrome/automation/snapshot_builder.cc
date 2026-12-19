// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/automation/snapshot_builder.h"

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
                              Callback callback) {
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
  web_contents->RequestAXTreeSnapshot(
      base::BindOnce(&SnapshotBuilder::OnSnapshot, std::move(callback),
                     generation, max_nodes, cross_frame_policy),
      ui::kAXModeComplete, max_nodes, timeout,
      ToContentPolicy(cross_frame_policy));
}

// static
SnapshotBuilder::Result SnapshotBuilder::BuildForTesting(
    const ui::AXTreeUpdate& update,
    uint64_t generation,
    size_t max_nodes,
    CrossFramePolicy cross_frame_policy) {
  if (generation == 0) {
    return base::unexpected(
        Error{.code = ErrorCode::kInvalidGeneration,
              .message = "AX snapshot generation must be non-zero"});
  }
  if (max_nodes == 0 || max_nodes > kMaxNodes) {
    return base::unexpected(InvalidMaxNodesError());
  }
  if (update.nodes.size() > max_nodes) {
    return base::unexpected(
        Error{.code = ErrorCode::kNodeLimitExceeded,
              .message = "AX snapshot exceeded the requested node limit"});
  }

  Snapshot snapshot;
  snapshot.generation = generation;
  snapshot.root_id = update.root_id;
  snapshot.cross_frame_policy = cross_frame_policy;
  snapshot.nodes.reserve(update.nodes.size());
  for (const ui::AXNodeData& node_data : update.nodes) {
    Node node;
    node.ref = {.snapshot_generation = generation, .node_id = node_data.id};
    node.role = node_data.role;
    if (node_data.HasStringAttribute(ax::mojom::StringAttribute::kName)) {
      node.name =
          node_data.GetStringAttribute(ax::mojom::StringAttribute::kName);
    }
    if (node_data.HasStringAttribute(ax::mojom::StringAttribute::kValue)) {
      node.value =
          node_data.GetStringAttribute(ax::mojom::StringAttribute::kValue);
    }
    node.child_ids = node_data.child_ids;
    snapshot.nodes.push_back(std::move(node));
  }
  return snapshot;
}

// static
void SnapshotBuilder::OnSnapshot(Callback callback,
                                 uint64_t generation,
                                 size_t max_nodes,
                                 CrossFramePolicy cross_frame_policy,
                                 ui::AXTreeUpdate& update) {
  std::move(callback).Run(
      BuildForTesting(update, generation, max_nodes, cross_frame_policy));
}

}  // namespace cloud_chrome::automation
