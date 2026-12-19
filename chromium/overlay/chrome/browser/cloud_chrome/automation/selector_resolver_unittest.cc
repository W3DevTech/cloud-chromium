// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/automation/selector_resolver.h"

#include <tuple>
#include <utility>
#include <vector>

#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::automation {

namespace {

RefRegistry::Scope ScopeFor() {
  return {.space_id = "space-a",
          .page_id = "page-a",
          .frame_id = "frame-a",
          .document_generation = 2,
          .runtime_generation = 5};
}

SelectorResolver::Candidate CandidateFor(
    RefRegistry::Ref ref,
    ax::mojom::Role role,
    std::string name,
    bool visible = true,
    bool hit_testable = true,
    bool input_compatible = true) {
  return {.ref = ref,
          .role = role,
          .name = std::move(name),
          .visible = visible,
          .hit_testable = hit_testable,
          .input_compatible = input_compatible};
}

RefRegistry::Ref RegisterRef(RefRegistry* registry, int32_t node_id) {
  RefRegistry::RegistrationResult result = registry->Register(
      ScopeFor(),
      SnapshotBuilder::NodeRef{.snapshot_generation = 8, .node_id = node_id});
  EXPECT_TRUE(result.has_value());
  return result.has_value() ? *result : RefRegistry::Ref();
}

TEST(SelectorResolverTest, ResolvesExactlyOneRoleAndNameMatch) {
  RefRegistry registry;
  SelectorResolver resolver;
  RefRegistry::Ref button_ref = RegisterRef(&registry, 1);
  RefRegistry::Ref link_ref = RegisterRef(&registry, 2);
  std::vector<SelectorResolver::Candidate> candidates = {
      CandidateFor(button_ref, ax::mojom::Role::kButton, "Continue"),
      CandidateFor(link_ref, ax::mojom::Role::kLink, "Continue"),
  };

  SelectorResolver::Result role_result = resolver.Resolve(
      candidates,
      SelectorResolver::Selector{.kind = SelectorResolver::Selector::Kind::kRole,
                                 .role = ax::mojom::Role::kButton},
      &registry, ScopeFor());
  ASSERT_TRUE(role_result.has_value());
  EXPECT_EQ(role_result->ref, button_ref);

  SelectorResolver::Result name_result = resolver.Resolve(
      candidates,
      SelectorResolver::Selector{.kind = SelectorResolver::Selector::Kind::kName,
                                 .value = "Continue"},
      &registry, ScopeFor());
  ASSERT_FALSE(name_result.has_value());
  EXPECT_EQ(name_result.error().code,
            SelectorResolver::ErrorCode::kAmbiguous);
}

TEST(SelectorResolverTest, ResolvesTextAndRejectsInvalidSelectors) {
  RefRegistry registry;
  SelectorResolver resolver;
  RefRegistry::Ref ref = RegisterRef(&registry, 1);
  std::vector<SelectorResolver::Candidate> candidates = {
      CandidateFor(ref, ax::mojom::Role::kButton, "Save changes"),
  };

  SelectorResolver::Result text_result = resolver.Resolve(
      candidates,
      SelectorResolver::Selector{.kind = SelectorResolver::Selector::Kind::kText,
                                 .value = "changes"},
      &registry, ScopeFor());
  ASSERT_TRUE(text_result.has_value());
  EXPECT_EQ(text_result->ref, ref);

  SelectorResolver::Result invalid_result = resolver.Resolve(
      candidates,
      SelectorResolver::Selector{.kind = SelectorResolver::Selector::Kind::kName},
      &registry, ScopeFor());
  ASSERT_FALSE(invalid_result.has_value());
  EXPECT_EQ(invalid_result.error().code,
            SelectorResolver::ErrorCode::kInvalidSelector);

  SelectorResolver::Result role_name_result = resolver.Resolve(
      candidates,
      SelectorResolver::Selector{.kind = SelectorResolver::Selector::Kind::kRole,
                                 .role = ax::mojom::Role::kButton,
                                 .value = "Save changes"},
      &registry, ScopeFor());
  EXPECT_TRUE(role_name_result.has_value());
}

TEST(SelectorResolverTest, RejectsNoMatchAndAmbiguousCandidates) {
  RefRegistry registry;
  SelectorResolver resolver;
  RefRegistry::Ref first = RegisterRef(&registry, 1);
  RefRegistry::Ref second = RegisterRef(&registry, 2);
  std::vector<SelectorResolver::Candidate> candidates = {
      CandidateFor(first, ax::mojom::Role::kButton, "Save"),
      CandidateFor(second, ax::mojom::Role::kButton, "Save"),
  };

  SelectorResolver::Result no_match = resolver.Resolve(
      candidates,
      SelectorResolver::Selector{.kind = SelectorResolver::Selector::Kind::kName,
                                 .value = "Cancel"},
      &registry, ScopeFor());
  ASSERT_FALSE(no_match.has_value());
  EXPECT_EQ(no_match.error().code, SelectorResolver::ErrorCode::kNoMatch);

  SelectorResolver::Result ambiguous = resolver.Resolve(
      candidates,
      SelectorResolver::Selector{.kind = SelectorResolver::Selector::Kind::kRole,
                                 .role = ax::mojom::Role::kButton},
      &registry, ScopeFor());
  ASSERT_FALSE(ambiguous.has_value());
  EXPECT_EQ(ambiguous.error().code, SelectorResolver::ErrorCode::kAmbiguous);
}

TEST(SelectorResolverTest, RequiresBackendActionabilityFacts) {
  RefRegistry registry;
  SelectorResolver resolver;
  RefRegistry::Ref ref = RegisterRef(&registry, 1);

  for (const auto& [visible, hit_testable, input_compatible,
                    expected_error] :
       std::vector<std::tuple<bool, bool, bool,
                              SelectorResolver::ErrorCode>>{
           {false, true, true, SelectorResolver::ErrorCode::kNotVisible},
           {true, false, true,
            SelectorResolver::ErrorCode::kNotHitTestable},
           {true, true, false,
            SelectorResolver::ErrorCode::kInputIncompatible}}) {
    std::vector<SelectorResolver::Candidate> candidates = {
        CandidateFor(ref, ax::mojom::Role::kButton, "Continue", visible,
                     hit_testable, input_compatible),
    };
    SelectorResolver::Result result = resolver.Resolve(
        candidates,
        SelectorResolver::Selector{.kind = SelectorResolver::Selector::Kind::kRole,
                                   .role = ax::mojom::Role::kButton},
        &registry, ScopeFor());
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error().code, expected_error);
  }
}

TEST(SelectorResolverTest, RejectsStaleOrOutOfScopeRefsBeforeActionability) {
  RefRegistry registry;
  SelectorResolver resolver;
  RefRegistry::Ref ref = RegisterRef(&registry, 1);
  std::vector<SelectorResolver::Candidate> candidates = {
      CandidateFor(ref, ax::mojom::Role::kButton, "Continue"),
  };

  registry.InvalidateSnapshot(ScopeFor(), 8);
  SelectorResolver::Result stale = resolver.Resolve(
      candidates,
      SelectorResolver::Selector{.kind = SelectorResolver::Selector::Kind::kRole,
                                 .role = ax::mojom::Role::kButton},
      &registry, ScopeFor());
  ASSERT_FALSE(stale.has_value());
  ASSERT_EQ(stale.error().code, SelectorResolver::ErrorCode::kRefRejected);
  ASSERT_TRUE(stale.error().ref_error);
  EXPECT_EQ(stale.error().ref_error->code, RefRegistry::ErrorCode::kStaleRef);
}

}  // namespace

}  // namespace cloud_chrome::automation
