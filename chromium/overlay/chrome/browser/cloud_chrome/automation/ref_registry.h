// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_REF_REGISTRY_H_
#define CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_REF_REGISTRY_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "base/containers/flat_map.h"
#include "base/types/expected.h"
#include "chrome/browser/cloud_chrome/automation/snapshot_builder.h"

namespace cloud_chrome::automation {

// Owns the lifetime and authority context of refs emitted by a semantic
// snapshot. The registry is intentionally independent of WebContents
// observers: browser-owned navigation, detach, mutation, and runtime events
// call the explicit invalidation methods below.
class RefRegistry final {
 public:
  struct Scope {
    std::string space_id;
    std::string page_id;
    std::string frame_id;
    uint64_t document_generation = 0;
    uint64_t runtime_generation = 0;

    friend bool operator==(const Scope&, const Scope&) = default;
  };

  // `id` is opaque to callers. `node` keeps the AX snapshot generation and
  // backing node ID visible so a serialized ref remains self-describing and
  // cannot be silently rebound to another snapshot.
  struct Ref {
    uint64_t id = 0;
    SnapshotBuilder::NodeRef node;

    friend bool operator==(const Ref&, const Ref&) = default;
  };

  struct Binding {
    Ref ref;
    Scope scope;
  };

  enum class InvalidationReason {
    kNone,
    kSnapshotReplaced,
    kMutation,
    kNavigation,
    kFrameDetached,
    kPageClosed,
    kSpaceRemoved,
    kRuntimeReplaced,
  };

  enum class ErrorCode {
    kInvalidScope,
    kInvalidNodeRef,
    kRegistryExhausted,
    kInvalidRef,
    kUnknownRef,
    kStaleRef,
    kSpaceMismatch,
    kPageMismatch,
    kFrameMismatch,
    kDocumentMismatch,
    kRuntimeMismatch,
  };

  struct Error {
    ErrorCode code;
    InvalidationReason invalidation_reason = InvalidationReason::kNone;
    std::string message;
  };

  using RegistrationResult = base::expected<Ref, Error>;
  using SnapshotRegistrationResult =
      base::expected<std::vector<Ref>, Error>;
  using ResolveResult = base::expected<Binding, Error>;

  RefRegistry();
  RefRegistry(const RefRegistry&) = delete;
  RefRegistry& operator=(const RefRegistry&) = delete;
  ~RefRegistry();

  // Registers one backing AX node and returns an opaque ref. The node's
  // snapshot generation must be non-zero and is never rewritten.
  RegistrationResult Register(const Scope& scope,
                              SnapshotBuilder::NodeRef node);

  // Registers all nodes from one snapshot atomically after validating their
  // generation and the scope. An empty snapshot produces an empty list.
  SnapshotRegistrationResult RegisterSnapshot(
      const Scope& scope,
      const SnapshotBuilder::Snapshot& snapshot);

  // Resolves an active ref without changing its authority context.
  ResolveResult Resolve(const Ref& ref) const;

  // Resolves an active ref and requires every authority dimension to match
  // the caller's expected scope immediately before an action is dispatched.
  ResolveResult ResolveInScope(const Ref& ref,
                               const Scope& expected_scope) const;

  size_t size() const { return bindings_.size(); }

  // Manual invalidation hooks for the browser-owned event seams. Each removed
  // ref is retained as a tombstone so stale IDs return kStaleRef rather than
  // becoming indistinguishable from unknown IDs.
  void InvalidateSnapshot(const Scope& scope, uint64_t snapshot_generation);
  void InvalidateMutation(const Scope& scope);
  void InvalidateDocumentNavigation(const Scope& scope);
  void InvalidateDocumentSnapshots(const Scope& scope);
  void InvalidateNavigation(std::string_view space_id,
                            std::string_view page_id);
  void InvalidateFrameDetach(std::string_view space_id,
                             std::string_view page_id,
                             std::string_view frame_id);
  void InvalidatePageClose(std::string_view space_id,
                           std::string_view page_id);
  void InvalidateSpaceRemoval(std::string_view space_id);
  void InvalidateRuntimeReplacement(std::string_view space_id,
                                    uint64_t new_runtime_generation);

 private:
  base::flat_map<uint64_t, Binding> bindings_;
  base::flat_map<uint64_t, InvalidationReason> invalidated_refs_;
  uint64_t next_ref_id_ = 1;
};

}  // namespace cloud_chrome::automation

#endif  // CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_REF_REGISTRY_H_
