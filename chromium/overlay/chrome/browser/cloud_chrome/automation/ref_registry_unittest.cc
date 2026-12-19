// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/automation/ref_registry.h"

#include <utility>

#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::automation {

namespace {

RefRegistry::Scope ScopeFor(std::string space_id = "space-a",
                            std::string page_id = "page-a",
                            std::string frame_id = "frame-a",
                            uint64_t document_generation = 4,
                            uint64_t runtime_generation = 9) {
  return {.space_id = std::move(space_id),
          .page_id = std::move(page_id),
          .frame_id = std::move(frame_id),
          .document_generation = document_generation,
          .runtime_generation = runtime_generation};
}

SnapshotBuilder::NodeRef NodeRefFor(uint64_t snapshot_generation,
                                    int32_t node_id = 7) {
  return {.snapshot_generation = snapshot_generation, .node_id = node_id};
}

SnapshotBuilder::Snapshot SnapshotFor(uint64_t generation) {
  SnapshotBuilder::Snapshot snapshot;
  snapshot.generation = generation;
  snapshot.root_id = 7;
  snapshot.nodes.push_back(
      SnapshotBuilder::Node{.ref = NodeRefFor(generation),
                            .role = ax::mojom::Role::kButton,
                            .name = "Continue"});
  return snapshot;
}

TEST(RefRegistryTest, RegistersSnapshotWithFullAuthorityScope) {
  RefRegistry registry;
  RefRegistry::Scope scope = ScopeFor();
  RefRegistry::SnapshotRegistrationResult refs =
      registry.RegisterSnapshot(scope, SnapshotFor(12));

  ASSERT_TRUE(refs.has_value());
  ASSERT_EQ(refs->size(), 1u);
  EXPECT_EQ(refs->front().id, 1u);
  EXPECT_EQ(refs->front().node, NodeRefFor(12));

  RefRegistry::ResolveResult resolved =
      registry.ResolveInScope(refs->front(), scope);
  ASSERT_TRUE(resolved.has_value());
  EXPECT_EQ(resolved->scope, scope);
  EXPECT_EQ(resolved->ref.node, NodeRefFor(12));
}

TEST(RefRegistryTest, RejectsMalformedScopeAndNode) {
  RefRegistry registry;

  RefRegistry::RegistrationResult empty_scope =
      registry.Register(ScopeFor("", "page-a", "frame-a"), NodeRefFor(1));
  ASSERT_FALSE(empty_scope.has_value());
  EXPECT_EQ(empty_scope.error().code, RefRegistry::ErrorCode::kInvalidScope);

  RefRegistry::RegistrationResult invalid_node =
      registry.Register(ScopeFor(), NodeRefFor(0));
  ASSERT_FALSE(invalid_node.has_value());
  EXPECT_EQ(invalid_node.error().code,
            RefRegistry::ErrorCode::kInvalidNodeRef);
}

TEST(RefRegistryTest, RejectsTamperedAndUnknownRefs) {
  RefRegistry registry;
  RefRegistry::RegistrationResult registered =
      registry.Register(ScopeFor(), NodeRefFor(3));
  ASSERT_TRUE(registered.has_value());

  RefRegistry::Ref tampered = *registered;
  tampered.node.node_id = 8;
  RefRegistry::ResolveResult tampered_result = registry.Resolve(tampered);
  ASSERT_FALSE(tampered_result.has_value());
  EXPECT_EQ(tampered_result.error().code, RefRegistry::ErrorCode::kInvalidRef);

  RefRegistry::ResolveResult unknown = registry.Resolve(
      RefRegistry::Ref{.id = 99, .node = NodeRefFor(3)});
  ASSERT_FALSE(unknown.has_value());
  EXPECT_EQ(unknown.error().code, RefRegistry::ErrorCode::kUnknownRef);
}

TEST(RefRegistryTest, EnforcesSpacePageFrameDocumentAndRuntimeScope) {
  RefRegistry registry;
  RefRegistry::Scope scope = ScopeFor();
  RefRegistry::RegistrationResult registered =
      registry.Register(scope, NodeRefFor(3));
  ASSERT_TRUE(registered.has_value());

  RefRegistry::ResolveResult wrong_space = registry.ResolveInScope(
      *registered, ScopeFor("space-b", "page-a", "frame-a"));
  ASSERT_FALSE(wrong_space.has_value());
  EXPECT_EQ(wrong_space.error().code, RefRegistry::ErrorCode::kSpaceMismatch);

  RefRegistry::ResolveResult wrong_page = registry.ResolveInScope(
      *registered, ScopeFor("space-a", "page-b", "frame-a"));
  ASSERT_FALSE(wrong_page.has_value());
  EXPECT_EQ(wrong_page.error().code, RefRegistry::ErrorCode::kPageMismatch);

  RefRegistry::ResolveResult wrong_frame = registry.ResolveInScope(
      *registered, ScopeFor("space-a", "page-a", "frame-b"));
  ASSERT_FALSE(wrong_frame.has_value());
  EXPECT_EQ(wrong_frame.error().code, RefRegistry::ErrorCode::kFrameMismatch);

  RefRegistry::ResolveResult wrong_document = registry.ResolveInScope(
      *registered, ScopeFor("space-a", "page-a", "frame-a", 5));
  ASSERT_FALSE(wrong_document.has_value());
  EXPECT_EQ(wrong_document.error().code,
            RefRegistry::ErrorCode::kDocumentMismatch);

  RefRegistry::ResolveResult wrong_runtime = registry.ResolveInScope(
      *registered, ScopeFor("space-a", "page-a", "frame-a", 4, 10));
  ASSERT_FALSE(wrong_runtime.has_value());
  EXPECT_EQ(wrong_runtime.error().code,
            RefRegistry::ErrorCode::kRuntimeMismatch);
}

TEST(RefRegistryTest, InvalidatesSnapshotAndReportsStaleReason) {
  RefRegistry registry;
  RefRegistry::Scope scope = ScopeFor();
  RefRegistry::RegistrationResult registered =
      registry.Register(scope, NodeRefFor(3));
  ASSERT_TRUE(registered.has_value());

  registry.InvalidateSnapshot(scope, 3);

  RefRegistry::ResolveResult stale = registry.Resolve(*registered);
  ASSERT_FALSE(stale.has_value());
  EXPECT_EQ(stale.error().code, RefRegistry::ErrorCode::kStaleRef);
  EXPECT_EQ(stale.error().invalidation_reason,
            RefRegistry::InvalidationReason::kSnapshotReplaced);
  EXPECT_EQ(registry.size(), 0u);
}

TEST(RefRegistryTest, MutationOnlyInvalidatesTheAffectedDocumentFrame) {
  RefRegistry registry;
  RefRegistry::Scope scope = ScopeFor();
  RefRegistry::Scope other_frame = ScopeFor("space-a", "page-a", "frame-b");
  RefRegistry::Scope other_document =
      ScopeFor("space-a", "page-a", "frame-a", 5);
  RefRegistry::Ref affected =
      *registry.Register(scope, NodeRefFor(1));
  RefRegistry::Ref other_frame_ref =
      *registry.Register(other_frame, NodeRefFor(2));
  RefRegistry::Ref other_document_ref =
      *registry.Register(other_document, NodeRefFor(3));

  registry.InvalidateMutation(scope);

  EXPECT_EQ(registry.Resolve(affected).error().invalidation_reason,
            RefRegistry::InvalidationReason::kMutation);
  EXPECT_TRUE(registry.Resolve(other_frame_ref).has_value());
  EXPECT_TRUE(registry.Resolve(other_document_ref).has_value());
}

TEST(RefRegistryTest, NavigationAndDetachHaveNarrowScopes) {
  RefRegistry registry;
  RefRegistry::Ref page_frame_a = *registry.Register(
      ScopeFor("space-a", "page-a", "frame-a"), NodeRefFor(1));
  RefRegistry::Ref page_frame_b = *registry.Register(
      ScopeFor("space-a", "page-a", "frame-b"), NodeRefFor(2));
  RefRegistry::Ref other_page = *registry.Register(
      ScopeFor("space-a", "page-b", "frame-a"), NodeRefFor(3));

  registry.InvalidateFrameDetach("space-a", "page-a", "frame-a");

  EXPECT_EQ(registry.Resolve(page_frame_a).error().invalidation_reason,
            RefRegistry::InvalidationReason::kFrameDetached);
  EXPECT_TRUE(registry.Resolve(page_frame_b).has_value());
  EXPECT_TRUE(registry.Resolve(other_page).has_value());

  registry.InvalidateNavigation("space-a", "page-a");
  EXPECT_EQ(registry.Resolve(page_frame_b).error().invalidation_reason,
            RefRegistry::InvalidationReason::kNavigation);
  EXPECT_TRUE(registry.Resolve(other_page).has_value());
}

TEST(RefRegistryTest, PageSpaceAndRuntimeInvalidationRemainDistinct) {
  RefRegistry registry;
  RefRegistry::Ref old_runtime = *registry.Register(
      ScopeFor("space-a", "page-a", "frame-a", 4, 9), NodeRefFor(1));
  RefRegistry::Ref new_runtime = *registry.Register(
      ScopeFor("space-a", "page-a", "frame-a", 4, 10), NodeRefFor(2));
  RefRegistry::Ref other_space = *registry.Register(
      ScopeFor("space-b", "page-a", "frame-a", 4, 9), NodeRefFor(3));

  registry.InvalidateRuntimeReplacement("space-a", 10);
  EXPECT_EQ(registry.Resolve(old_runtime).error().invalidation_reason,
            RefRegistry::InvalidationReason::kRuntimeReplaced);
  EXPECT_TRUE(registry.Resolve(new_runtime).has_value());
  EXPECT_TRUE(registry.Resolve(other_space).has_value());

  registry.InvalidatePageClose("space-a", "page-a");
  EXPECT_EQ(registry.Resolve(new_runtime).error().invalidation_reason,
            RefRegistry::InvalidationReason::kPageClosed);
  EXPECT_TRUE(registry.Resolve(other_space).has_value());

  registry.InvalidateSpaceRemoval("space-b");
  EXPECT_EQ(registry.Resolve(other_space).error().invalidation_reason,
            RefRegistry::InvalidationReason::kSpaceRemoved);
}

}  // namespace

}  // namespace cloud_chrome::automation
