// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/automation/ref_registry.h"

#include <limits>
#include <optional>
#include <utility>

#include "ui/accessibility/ax_enums.mojom.h"

namespace cloud_chrome::automation {

namespace {

std::optional<RefRegistry::Error> ValidateScope(
    const RefRegistry::Scope& scope) {
  if (scope.space_id.empty() || scope.page_id.empty() ||
      scope.frame_id.empty() || scope.space_id.find('\0') != std::string::npos ||
      scope.page_id.find('\0') != std::string::npos ||
      scope.frame_id.find('\0') != std::string::npos) {
    return RefRegistry::Error{
        .code = RefRegistry::ErrorCode::kInvalidScope,
        .message = "AX ref scope requires non-empty, NUL-free IDs"};
  }
  return std::nullopt;
}

std::optional<RefRegistry::Error> ValidateNodeRef(
    const SnapshotBuilder::NodeRef& node) {
  if (node.snapshot_generation == 0 ||
      node.node_id == ui::kInvalidAXNodeID) {
    return RefRegistry::Error{
        .code = RefRegistry::ErrorCode::kInvalidNodeRef,
        .message = "AX ref requires a non-zero snapshot generation and node ID"};
  }
  return std::nullopt;
}

RefRegistry::Error InvalidRefError() {
  return {.code = RefRegistry::ErrorCode::kInvalidRef,
          .message = "AX ref is empty or does not match its registry binding"};
}

RefRegistry::Error StaleRefError(RefRegistry::InvalidationReason reason) {
  return {.code = RefRegistry::ErrorCode::kStaleRef,
          .invalidation_reason = reason,
          .message = "AX ref was invalidated by a browser lifecycle change"};
}

template <typename Predicate>
void InvalidateIf(
    base::flat_map<uint64_t, RefRegistry::Binding>& bindings,
    base::flat_map<uint64_t, RefRegistry::InvalidationReason>& invalidated_refs,
    Predicate predicate,
    RefRegistry::InvalidationReason reason) {
  std::vector<uint64_t> ref_ids;
  for (const auto& [ref_id, binding] : bindings) {
    if (predicate(binding)) {
      ref_ids.push_back(ref_id);
    }
  }
  for (uint64_t ref_id : ref_ids) {
    invalidated_refs[ref_id] = reason;
    bindings.erase(ref_id);
  }
}

}  // namespace

RefRegistry::RefRegistry() = default;

RefRegistry::~RefRegistry() = default;

RefRegistry::RegistrationResult RefRegistry::Register(
    const Scope& scope,
    SnapshotBuilder::NodeRef node) {
  if (std::optional<Error> error = ValidateScope(scope)) {
    return base::unexpected(std::move(*error));
  }
  if (std::optional<Error> error = ValidateNodeRef(node)) {
    return base::unexpected(std::move(*error));
  }
  if (next_ref_id_ == 0) {
    return base::unexpected(
        Error{.code = ErrorCode::kRegistryExhausted,
              .message = "AX ref registry exhausted its opaque ID space"});
  }

  Ref ref{.id = next_ref_id_++, .node = node};
  bindings_.emplace(ref.id, Binding{.ref = ref, .scope = scope});
  return ref;
}

RefRegistry::SnapshotRegistrationResult RefRegistry::RegisterSnapshot(
    const Scope& scope,
    const SnapshotBuilder::Snapshot& snapshot) {
  if (std::optional<Error> error = ValidateScope(scope)) {
    return base::unexpected(std::move(*error));
  }
  if (snapshot.generation == 0) {
    return base::unexpected(
        Error{.code = ErrorCode::kInvalidNodeRef,
              .message = "AX snapshot registration requires a generation"});
  }
  for (const SnapshotBuilder::Node& node : snapshot.nodes) {
    if (node.ref.snapshot_generation != snapshot.generation) {
      return base::unexpected(
          Error{.code = ErrorCode::kInvalidNodeRef,
                .message =
                    "AX node ref generation does not match its snapshot"});
    }
    if (std::optional<Error> error = ValidateNodeRef(node.ref)) {
      return base::unexpected(std::move(*error));
    }
  }
  if (snapshot.nodes.size() >
      std::numeric_limits<uint64_t>::max() - next_ref_id_) {
    return base::unexpected(
        Error{.code = ErrorCode::kRegistryExhausted,
              .message = "AX ref registry exhausted its opaque ID space"});
  }

  std::vector<Ref> refs;
  refs.reserve(snapshot.nodes.size());
  for (const SnapshotBuilder::Node& node : snapshot.nodes) {
    RegistrationResult registered = Register(scope, node.ref);
    if (!registered.has_value()) {
      return base::unexpected(std::move(registered.error()));
    }
    refs.push_back(*registered);
  }
  return refs;
}

RefRegistry::ResolveResult RefRegistry::Resolve(const Ref& ref) const {
  if (ref.id == 0 || ref.node.snapshot_generation == 0 ||
      ref.node.node_id == ui::kInvalidAXNodeID) {
    return base::unexpected(InvalidRefError());
  }

  auto binding = bindings_.find(ref.id);
  if (binding == bindings_.end()) {
    auto invalidated = invalidated_refs_.find(ref.id);
    if (invalidated != invalidated_refs_.end()) {
      return base::unexpected(StaleRefError(invalidated->second));
    }
    return base::unexpected(
        Error{.code = ErrorCode::kUnknownRef,
              .message = "AX ref is not known to this registry"});
  }
  if (binding->second.ref != ref) {
    return base::unexpected(InvalidRefError());
  }
  return binding->second;
}

RefRegistry::ResolveResult RefRegistry::ResolveInScope(
    const Ref& ref,
    const Scope& expected_scope) const {
  if (std::optional<Error> error = ValidateScope(expected_scope)) {
    return base::unexpected(std::move(*error));
  }

  ResolveResult resolved = Resolve(ref);
  if (!resolved.has_value()) {
    return resolved;
  }

  const Scope& actual_scope = resolved->scope;
  if (actual_scope.space_id != expected_scope.space_id) {
    return base::unexpected(
        Error{.code = ErrorCode::kSpaceMismatch,
              .message = "AX ref belongs to another Space"});
  }
  if (actual_scope.page_id != expected_scope.page_id) {
    return base::unexpected(
        Error{.code = ErrorCode::kPageMismatch,
              .message = "AX ref belongs to another page"});
  }
  if (actual_scope.frame_id != expected_scope.frame_id) {
    return base::unexpected(
        Error{.code = ErrorCode::kFrameMismatch,
              .message = "AX ref belongs to another frame"});
  }
  if (actual_scope.document_generation != expected_scope.document_generation) {
    return base::unexpected(
        Error{.code = ErrorCode::kDocumentMismatch,
              .message = "AX ref belongs to another document generation"});
  }
  if (actual_scope.runtime_generation != expected_scope.runtime_generation) {
    return base::unexpected(
        Error{.code = ErrorCode::kRuntimeMismatch,
              .message = "AX ref belongs to another runtime generation"});
  }
  return resolved;
}

void RefRegistry::InvalidateSnapshot(const Scope& scope,
                                     uint64_t snapshot_generation) {
  InvalidateIf(
      bindings_, invalidated_refs_,
      [&scope, snapshot_generation](const Binding& binding) {
        return binding.scope == scope &&
               binding.ref.node.snapshot_generation == snapshot_generation;
      },
      InvalidationReason::kSnapshotReplaced);
}

void RefRegistry::InvalidateMutation(const Scope& scope) {
  InvalidateIf(
      bindings_, invalidated_refs_, [&scope](const Binding& binding) {
        return binding.scope == scope;
      },
      InvalidationReason::kMutation);
}

void RefRegistry::InvalidateDocumentNavigation(const Scope& scope) {
  InvalidateIf(
      bindings_, invalidated_refs_, [&scope](const Binding& binding) {
        return binding.scope == scope;
      },
      InvalidationReason::kNavigation);
}

void RefRegistry::InvalidateDocumentSnapshots(const Scope& scope) {
  InvalidateIf(
      bindings_, invalidated_refs_, [&scope](const Binding& binding) {
        return binding.scope == scope;
      },
      InvalidationReason::kSnapshotReplaced);
}

void RefRegistry::InvalidateNavigation(std::string_view space_id,
                                       std::string_view page_id) {
  InvalidateIf(
      bindings_, invalidated_refs_,
      [space_id, page_id](const Binding& binding) {
        return binding.scope.space_id == space_id &&
               binding.scope.page_id == page_id;
      },
      InvalidationReason::kNavigation);
}

void RefRegistry::InvalidateFrameDetach(std::string_view space_id,
                                        std::string_view page_id,
                                        std::string_view frame_id) {
  InvalidateIf(
      bindings_, invalidated_refs_,
      [space_id, page_id, frame_id](const Binding& binding) {
        return binding.scope.space_id == space_id &&
               binding.scope.page_id == page_id &&
               binding.scope.frame_id == frame_id;
      },
      InvalidationReason::kFrameDetached);
}

void RefRegistry::InvalidatePageClose(std::string_view space_id,
                                      std::string_view page_id) {
  InvalidateIf(
      bindings_, invalidated_refs_,
      [space_id, page_id](const Binding& binding) {
        return binding.scope.space_id == space_id &&
               binding.scope.page_id == page_id;
      },
      InvalidationReason::kPageClosed);
}

void RefRegistry::InvalidateSpaceRemoval(std::string_view space_id) {
  InvalidateIf(
      bindings_, invalidated_refs_,
      [space_id](const Binding& binding) {
        return binding.scope.space_id == space_id;
      },
      InvalidationReason::kSpaceRemoved);
}

void RefRegistry::InvalidateRuntimeReplacement(
    std::string_view space_id,
    uint64_t new_runtime_generation) {
  InvalidateIf(
      bindings_, invalidated_refs_,
      [space_id, new_runtime_generation](const Binding& binding) {
        return binding.scope.space_id == space_id &&
               binding.scope.runtime_generation != new_runtime_generation;
      },
      InvalidationReason::kRuntimeReplaced);
}

}  // namespace cloud_chrome::automation
