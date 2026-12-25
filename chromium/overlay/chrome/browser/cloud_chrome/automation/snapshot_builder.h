// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_SNAPSHOT_BUILDER_H_
#define CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_SNAPSHOT_BUILDER_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/time/time.h"
#include "base/types/expected.h"
#include "content/public/browser/web_contents.h"
#include "ui/accessibility/ax_enums.mojom.h"
#include "ui/accessibility/ax_tree_update.h"

namespace cloud_chrome::automation {

// Builds a bounded, serializable semantic view of one WebContents AX
// snapshot. Cross-frame policy is kept in the result so callers cannot
// accidentally advertise a pruned same-origin snapshot as full coverage.
class SnapshotBuilder final {
 public:
  static constexpr size_t kMaxNodes = 4096;

  enum class CrossFramePolicy {
    kAll,
    kSameOriginDirectDescendants,
  };

  enum class ErrorCode {
    kNullWebContents,
    kInvalidMaxNodes,
    kInvalidTimeout,
    kInvalidGeneration,
    kNodeLimitExceeded,
  };

  struct Error {
    ErrorCode code;
    std::string message;
  };

  struct NodeRef {
    uint64_t snapshot_generation = 0;
    int32_t node_id = 0;

    friend bool operator==(const NodeRef&, const NodeRef&) = default;
  };

  struct Node {
    NodeRef ref;
    ax::mojom::Role role;
    std::string name;
    std::string value;
    std::vector<int32_t> child_ids;
    // What a local agent names this node by. Empty for everyone else.
    std::string agent_ref;
    // The state of a control, and where a link goes, for a local agent.
    // "true", "false" or "mixed"; empty when it cannot be checked.
    std::string checked;
    bool selected = false;
    bool disabled = false;
    bool readonly = false;
    bool required = false;
    bool invalid = false;
    std::optional<bool> expanded;
    std::string url;
  };

  struct Snapshot {
    uint64_t generation = 0;
    int32_t root_id = ui::kInvalidAXNodeID;
    CrossFramePolicy cross_frame_policy = CrossFramePolicy::kAll;
    std::vector<Node> nodes;
    // Set only by a truncating request: nodes were left out.
    bool truncated = false;
  };

  using Result = base::expected<Snapshot, Error>;
  using Callback = base::OnceCallback<void(Result)>;

  SnapshotBuilder();
  SnapshotBuilder(const SnapshotBuilder&) = delete;
  SnapshotBuilder& operator=(const SnapshotBuilder&) = delete;
  ~SnapshotBuilder() = default;

  // What to do with a page that has more than `max_nodes` nodes: fail (the
  // default), or keep the first `max_nodes` in reading order.
  enum class Overflow { kFail, kTruncate };

  // Requests a one-shot AX snapshot. `max_nodes` and `timeout` are required
  // to be bounded by this adapter; callback delivery is asynchronous unless
  // the input is rejected before the WebContents call.
  void Request(content::WebContents* web_contents,
               size_t max_nodes,
               base::TimeDelta timeout,
               CrossFramePolicy cross_frame_policy,
               Callback callback,
               Overflow overflow = Overflow::kFail);

  // Converts a completed platform snapshot. Kept public for deterministic
  // unit coverage of limits, fields, and generation-scoped refs without
  // requiring a browser process.
  static Result BuildForTesting(const ui::AXTreeUpdate& update,
                                uint64_t generation,
                                size_t max_nodes,
                                CrossFramePolicy cross_frame_policy,
                                Overflow overflow = Overflow::kFail);

 private:
  static void OnSnapshot(Callback callback,
                         uint64_t generation,
                         size_t max_nodes,
                         CrossFramePolicy cross_frame_policy,
                         Overflow overflow,
                         ui::AXTreeUpdate& update);

  uint64_t next_generation_ = 1;
};

}  // namespace cloud_chrome::automation

#endif  // CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_SNAPSHOT_BUILDER_H_
