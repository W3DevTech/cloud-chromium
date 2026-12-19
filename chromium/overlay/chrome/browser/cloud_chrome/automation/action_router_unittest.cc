// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/automation/action_router.h"

#include <string>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/test/test_future.h"
#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::automation {

namespace {

RefRegistry::Scope ScopeFor() {
  return {.space_id = "space-a",
          .page_id = "page-a",
          .frame_id = "frame-a",
          .document_generation = 2,
          .runtime_generation = 7};
}

spaces::SpaceControlLeaseRegistry::Lease AgentLease(uint64_t epoch,
                                                     base::Time now) {
  return {.space_id = "space-a",
          .holder = spaces::SpaceControlLeaseRegistry::Holder::kAgent,
          .principal_id = "agent-a",
          .epoch = epoch,
          .expires_at = now + base::Minutes(1),
          .runtime_generation = 7};
}

RefRegistry::Ref RegisterRef(RefRegistry* registry) {
  RefRegistry::RegistrationResult result = registry->Register(
      ScopeFor(), SnapshotBuilder::NodeRef{.snapshot_generation = 9,
                                           .node_id = 11});
  EXPECT_TRUE(result.has_value());
  return result.has_value() ? *result : RefRegistry::Ref();
}

struct ExecutorState {
  std::vector<ActionRouter::CompletionCallback> completions;
  std::vector<ActionRouter::Method> dispatched;
  size_t execution_count = 0;

  void Run(ActionRouter::Action action,
           ActionRouter::CompletionCallback callback) {
    dispatched.push_back(action.method);
    ++execution_count;
    completions.push_back(std::move(callback));
  }
};

ActionRouter::Request RequestFor(std::string method,
                                 std::optional<RefRegistry::Ref> ref =
                                     std::nullopt) {
  ActionRouter::Request request;
  request.method = std::move(method);
  request.space_id = "space-a";
  request.page_id = "page-a";
  request.principal_id = "agent-a";
  request.expected_epoch = 1;
  request.expected_runtime_generation = 7;
  request.deadline = base::Time::Now() + base::Minutes(1);
  request.expected_scope = ScopeFor();
  request.target_ref = std::move(ref);
  return request;
}

TEST(ActionRouterTest, AllowlistRequiresAgentLeaseAndScopedTarget) {
  const base::Time now = base::Time::Now();
  spaces::SpaceControlLeaseRegistry leases;
  ASSERT_EQ(spaces::SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease(AgentLease(1, now)));
  RefRegistry refs;
  const RefRegistry::Ref ref = RegisterRef(&refs);
  ActionRouter router(&leases, &refs, {});

  ActionRouter::AuthorizationResult result =
      router.Authorize(RequestFor("page.click", ref), now);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->method, ActionRouter::Method::kClick);
  ASSERT_TRUE(result->target);
  EXPECT_EQ(result->target->ref, ref);

  ActionRouter::AuthorizationResult browser_command =
      router.Authorize(RequestFor("Target.getTargets"), now);
  ASSERT_FALSE(browser_command.has_value());
  EXPECT_EQ(browser_command.error().code,
            ActionRouter::ErrorCode::kUnsupportedMethod);
}

TEST(ActionRouterTest, RejectsMissingTargetAndStaleRef) {
  const base::Time now = base::Time::Now();
  spaces::SpaceControlLeaseRegistry leases;
  ASSERT_EQ(spaces::SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease(AgentLease(1, now)));
  RefRegistry refs;
  const RefRegistry::Ref ref = RegisterRef(&refs);
  ActionRouter router(&leases, &refs, {});

  ActionRouter::AuthorizationResult missing_target =
      router.Authorize(RequestFor("page.click"), now);
  ASSERT_FALSE(missing_target.has_value());
  EXPECT_EQ(missing_target.error().code,
            ActionRouter::ErrorCode::kTargetRequired);

  refs.InvalidateSnapshot(ScopeFor(), 9);
  ActionRouter::AuthorizationResult stale =
      router.Authorize(RequestFor("page.click", ref), now);
  ASSERT_FALSE(stale.has_value());
  EXPECT_EQ(stale.error().code, ActionRouter::ErrorCode::kTargetRejected);
  ASSERT_TRUE(stale.error().ref_error);
  EXPECT_EQ(stale.error().ref_error->code, RefRegistry::ErrorCode::kStaleRef);
}

TEST(ActionRouterTest, RechecksLeaseBeforeQueuedPageAction) {
  const base::Time now = base::Time::Now();
  spaces::SpaceControlLeaseRegistry leases;
  ASSERT_EQ(spaces::SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease(AgentLease(1, now)));
  RefRegistry refs;
  const RefRegistry::Ref ref = RegisterRef(&refs);

  ExecutorState state;
  ActionRouter::Executor executor = base::BindRepeating(
      &ExecutorState::Run, base::Unretained(&state));
  ActionRouter router(&leases, &refs, std::move(executor));

  base::test::TestFuture<ActionRouter::Result> first_result;
  base::test::TestFuture<ActionRouter::Result> second_result;
  router.Dispatch(RequestFor("page.click", ref), first_result.GetCallback());
  router.Dispatch(RequestFor("page.fill", ref), second_result.GetCallback());
  ASSERT_EQ(state.dispatched.size(), 1u);
  ASSERT_EQ(state.completions.size(), 1u);

  ASSERT_EQ(spaces::SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease(AgentLease(2, now)));
  std::move(state.completions.front()).Run(base::ok());

  ASSERT_TRUE(first_result.Get().has_value());
  ASSERT_FALSE(second_result.Get().has_value());
  EXPECT_EQ(second_result.Get().error().code,
            ActionRouter::ErrorCode::kLeaseStale);
  EXPECT_EQ(state.dispatched.size(), 1u);
  EXPECT_EQ(router.queued_action_count(), 0u);
}

TEST(ActionRouterTest, AllowsDifferentPagesToRunIndependently) {
  const base::Time now = base::Time::Now();
  spaces::SpaceControlLeaseRegistry leases;
  ASSERT_EQ(spaces::SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease(AgentLease(1, now)));
  RefRegistry refs;
  const RefRegistry::Ref ref = RegisterRef(&refs);

  ExecutorState state;
  ActionRouter::Executor executor = base::BindRepeating(
      &ExecutorState::Run, base::Unretained(&state));
  ActionRouter router(&leases, &refs, std::move(executor));

  ActionRouter::Request first = RequestFor("page.click", ref);
  ActionRouter::Request second = RequestFor("page.snapshot");
  second.page_id = "page-b";
  router.Dispatch(std::move(first), ActionRouter::CompletionCallback());
  router.Dispatch(std::move(second), ActionRouter::CompletionCallback());

  EXPECT_EQ(state.execution_count, 2u);
  EXPECT_EQ(router.queued_action_count(), 2u);
  std::move(state.completions[0]).Run(base::ok());
  std::move(state.completions[1]).Run(base::ok());
  EXPECT_EQ(router.queued_action_count(), 0u);
}

}  // namespace

}  // namespace cloud_chrome::automation
