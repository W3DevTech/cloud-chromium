// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/automation/devtools_action_executor.h"

#include <optional>
#include <string>
#include <utility>

#include "base/test/test_future.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::automation {

namespace {

ActionRouter::Action ActionFor(ActionRouter::Method method,
                               base::DictValue parameters) {
  ActionRouter::Request request;
  request.method = "product.method";
  request.space_id = "space-a";
  request.page_id = "page-a";
  request.parameters = std::move(parameters);
  return ActionRouter::Action(method, std::move(request), std::nullopt);
}

TEST(DevToolsActionExecutorTest, TranslatesBoundedNavigationScreenshotAndEval) {
  base::DictValue goto_params;
  goto_params.Set("url", "https://example.test");
  auto navigation = DevToolsActionExecutor::TranslateForTesting(
      ActionFor(ActionRouter::Method::kGoto, std::move(goto_params)));
  ASSERT_TRUE(navigation.has_value());
  EXPECT_EQ(navigation->method, "Page.navigate");
  EXPECT_EQ(*navigation->params.FindString("url"), "https://example.test");

  base::DictValue screenshot_params;
  screenshot_params.Set("format", "jpeg");
  auto screenshot = DevToolsActionExecutor::TranslateForTesting(
      ActionFor(ActionRouter::Method::kScreenshot,
                std::move(screenshot_params)));
  ASSERT_TRUE(screenshot.has_value());
  EXPECT_EQ(screenshot->method, "Page.captureScreenshot");
  EXPECT_EQ(*screenshot->params.FindString("format"), "jpeg");

  base::DictValue evaluate_params;
  evaluate_params.Set("expression", "1 + 1");
  auto evaluate = DevToolsActionExecutor::TranslateForTesting(
      ActionFor(ActionRouter::Method::kEvaluate, std::move(evaluate_params)));
  ASSERT_TRUE(evaluate.has_value());
  EXPECT_EQ(evaluate->method, "Runtime.evaluate");
  EXPECT_TRUE(evaluate->params.FindBool("returnByValue").value_or(false));
}

TEST(DevToolsActionExecutorTest, RejectsUnsafeOrIncompleteMappings) {
  base::DictValue empty_goto;
  auto missing_url = DevToolsActionExecutor::TranslateForTesting(
      ActionFor(ActionRouter::Method::kGoto, std::move(empty_goto)));
  ASSERT_FALSE(missing_url.has_value());
  EXPECT_EQ(missing_url.error().code,
            ActionRouter::ErrorCode::kBackendRejected);

  base::DictValue full_page;
  full_page.Set("fullPage", true);
  auto full_page_result = DevToolsActionExecutor::TranslateForTesting(
      ActionFor(ActionRouter::Method::kScreenshot, std::move(full_page)));
  ASSERT_FALSE(full_page_result.has_value());
  EXPECT_EQ(full_page_result.error().code,
            ActionRouter::ErrorCode::kBackendRejected);

  auto click = DevToolsActionExecutor::TranslateForTesting(
      ActionFor(ActionRouter::Method::kClick, base::DictValue()));
  ASSERT_FALSE(click.has_value());
  EXPECT_EQ(click.error().code, ActionRouter::ErrorCode::kBackendRejected);
}

TEST(DevToolsActionExecutorTest, ReportsMissingTargetResolver) {
  DevToolsActionExecutor executor({});
  base::DictValue params;
  params.Set("url", "https://example.test");
  base::test::TestFuture<ActionRouter::Result> result;
  executor.Execute(ActionFor(ActionRouter::Method::kGoto, std::move(params)),
                   result.GetCallback());

  ASSERT_FALSE(result.Get().has_value());
  EXPECT_EQ(result.Get().error().code,
            ActionRouter::ErrorCode::kExecutorUnavailable);
}

}  // namespace

}  // namespace cloud_chrome::automation
