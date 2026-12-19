// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/automation/command_dispatcher.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/test/task_environment.h"
#include "base/test/test_future.h"
#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::automation {

namespace {

spaces::SpaceControlLeaseRegistry::Lease AgentLease(base::Time now) {
  return {.space_id = "space-a",
          .holder = spaces::SpaceControlLeaseRegistry::Holder::kAgent,
          .principal_id = "agent-a",
          .epoch = 1,
          .expires_at = now + base::Minutes(1),
          .runtime_generation = 7};
}

base::DictValue MessageFor(base::Time now, std::string method = "page.snapshot") {
  base::DictValue params;
  params.Set("value", "fixture");

  base::DictValue message;
  message.Set("protocolVersion", "v1");
  message.Set("requestId", "request-a");
  message.Set("spaceId", "space-a");
  message.Set("pageId", "page-a");
  message.Set("expectedEpoch", 1);
  message.Set("expectedRuntimeGeneration", 7);
  message.Set("expectedDocumentGeneration", 2);
  message.Set("method", std::move(method));
  message.Set("params", std::move(params));
  message.Set(
      "deadlineMs",
      static_cast<double>((now + base::Minutes(1))
                              .InMillisecondsSinceUnixEpoch()));
  return message;
}

struct ExecutorState {
  int run_count = 0;
  ActionRouter::CompletionCallback completion;

  void Run(ActionRouter::Action, ActionRouter::CompletionCallback callback) {
    ++run_count;
    completion = std::move(callback);
  }
};

TEST(CommandDispatcherTest, ParsesAuthenticatedScopedEnvelope) {
  const base::Time now = base::Time::Now();
  CommandDispatcher::ParseResult parsed = CommandDispatcher::Parse(
      MessageFor(now), "agent-a", now);
  ASSERT_TRUE(parsed.has_value());
  EXPECT_EQ(parsed->request_id, "request-a");
  EXPECT_EQ(parsed->request.principal_id, "agent-a");
  EXPECT_EQ(parsed->request.space_id, "space-a");
  EXPECT_EQ(parsed->request.page_id, "page-a");
  EXPECT_EQ(parsed->request.expected_epoch, 1u);
  EXPECT_EQ(parsed->request.expected_runtime_generation, 7u);
  ASSERT_TRUE(parsed->request.parameters.FindString("value"));
  EXPECT_EQ(*parsed->request.parameters.FindString("value"), "fixture");
}

TEST(CommandDispatcherTest, RejectsMalformedAndExpiredEnvelope) {
  const base::Time now = base::Time::Now();
  base::DictValue missing_page = MessageFor(now);
  missing_page.Remove("pageId");
  CommandDispatcher::ParseResult missing =
      CommandDispatcher::Parse(std::move(missing_page), "agent-a", now);
  ASSERT_FALSE(missing.has_value());
  EXPECT_EQ(missing.error().code, CommandDispatcher::ErrorCode::kMissingField);

  base::DictValue expired = MessageFor(now);
  expired.Set("deadlineMs", static_cast<double>(now.InMillisecondsSinceUnixEpoch()));
  CommandDispatcher::ParseResult deadline =
      CommandDispatcher::Parse(std::move(expired), "agent-a", now);
  ASSERT_FALSE(deadline.has_value());
  EXPECT_EQ(deadline.error().code,
            CommandDispatcher::ErrorCode::kDeadlineExceeded);
}

TEST(CommandDispatcherTest, PostsToUiAndMapsActionRouterRejection) {
  base::test::TaskEnvironment task_environment;
  const base::Time now = base::Time::Now();
  spaces::SpaceControlLeaseRegistry leases;
  ASSERT_EQ(spaces::SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease(AgentLease(now)));
  RefRegistry refs;
  ExecutorState state;
  ActionRouter router(
      &leases, &refs,
      base::BindRepeating(&ExecutorState::Run, base::Unretained(&state)));
  CommandDispatcher dispatcher(&router,
                               base::SequencedTaskRunner::GetCurrentDefault());

  CommandDispatcher::ParseResult parsed = CommandDispatcher::Parse(
      MessageFor(now, "Target.getTargets"), "agent-a", now);
  ASSERT_TRUE(parsed.has_value());
  base::test::TestFuture<CommandDispatcher::Result> result;
  dispatcher.Dispatch(std::move(*parsed), result.GetCallback());
  task_environment.RunUntilIdle();

  ASSERT_FALSE(result.Get().has_value());
  EXPECT_EQ(result.Get().error().code,
            CommandDispatcher::ErrorCode::kActionRejected);
  ASSERT_TRUE(result.Get().error().action_error);
  EXPECT_EQ(result.Get().error().action_error->code,
            ActionRouter::ErrorCode::kUnsupportedMethod);
  EXPECT_EQ(state.run_count, 0);
}

TEST(CommandDispatcherTest, DispatchesAllowlistedPageActionOnUiSequence) {
  base::test::TaskEnvironment task_environment;
  const base::Time now = base::Time::Now();
  spaces::SpaceControlLeaseRegistry leases;
  ASSERT_EQ(spaces::SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease(AgentLease(now)));
  RefRegistry refs;
  ExecutorState state;
  ActionRouter router(
      &leases, &refs,
      base::BindRepeating(&ExecutorState::Run, base::Unretained(&state)));
  CommandDispatcher dispatcher(&router,
                               base::SequencedTaskRunner::GetCurrentDefault());

  CommandDispatcher::ParseResult parsed =
      CommandDispatcher::Parse(MessageFor(now), "agent-a", now);
  ASSERT_TRUE(parsed.has_value());
  base::test::TestFuture<CommandDispatcher::Result> result;
  dispatcher.Dispatch(std::move(*parsed), result.GetCallback());
  EXPECT_EQ(state.run_count, 0);
  task_environment.RunUntilIdle();
  EXPECT_EQ(state.run_count, 1);

  std::move(state.completion).Run(base::ok());
  ASSERT_TRUE(result.Get().has_value());
}

}  // namespace

}  // namespace cloud_chrome::automation
