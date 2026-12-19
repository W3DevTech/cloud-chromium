// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/run_loop.h"
#include "base/test/test_future.h"
#include "base/time/time.h"
#include "base/values.h"
#include "chrome/browser/cloud_chrome/automation/action_router.h"
#include "chrome/browser/cloud_chrome/automation/ax_action_executor.h"
#include "chrome/browser/cloud_chrome/automation/devtools_action_executor.h"
#include "chrome/browser/cloud_chrome/automation/devtools_client_adapter.h"
#include "chrome/browser/cloud_chrome/automation/ref_lifecycle_observer.h"
#include "chrome/browser/cloud_chrome/automation/ref_registry.h"
#include "chrome/browser/cloud_chrome/automation/snapshot_builder.h"
#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "content/public/browser/browser_accessibility_state.h"
#include "content/public/browser/scoped_accessibility_mode.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "net/test/embedded_test_server/http_request.h"
#include "net/test/embedded_test_server/http_response.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/accessibility/ax_enums.mojom.h"
#include "ui/accessibility/ax_mode.h"

namespace cloud_chrome::automation {

namespace {

using ActionResult = ActionRouter::Result;

std::unique_ptr<net::test_server::HttpResponse> HandleNativeInputPage(
    const net::test_server::HttpRequest& request) {
  if (request.relative_url != "/cloud-input.html") {
    return nullptr;
  }

  auto response = std::make_unique<net::test_server::BasicHttpResponse>();
  response->set_content_type("text/html");
  response->set_content(R"HTML(
    <!doctype html>
    <html><body>
      <label for="name">Name</label>
      <input id="name" aria-label="Name" value="initial">
      <button id="activate" aria-label="Activate">Activate</button>
      <script>
        document.getElementById('activate').addEventListener('click', () => {
          document.body.dataset.clicked = 'yes';
        });
        document.getElementById('name').addEventListener('input', (event) => {
          document.body.dataset.inputValue = event.target.value;
        });
      </script>
    </body></html>
  )HTML");
  return response;
}

ActionRouter::Action MakeAction(ActionRouter::Method method,
                                base::DictValue parameters) {
  ActionRouter::Request request;
  request.parameters = std::move(parameters);
  return ActionRouter::Action(method, std::move(request), std::nullopt);
}

ActionResult ExecuteAndWait(DevToolsActionExecutor* executor,
                            ActionRouter::Action action) {
  std::optional<ActionResult> result;
  base::RunLoop run_loop;
  executor->Execute(
      std::move(action),
      base::BindOnce(
          [](std::optional<ActionResult>* result, base::RunLoop* run_loop,
             ActionResult action_result) {
            *result = std::move(action_result);
            run_loop->Quit();
          },
          &result, &run_loop));
  run_loop.Run();
  return std::move(*result);
}

class DevToolsActionExecutorBrowserTest : public InProcessBrowserTest {};

}  // namespace

IN_PROC_BROWSER_TEST_F(DevToolsActionExecutorBrowserTest,
                       NavigatesCapturesScreenshotAndEvaluates) {
  embedded_test_server()->AddDefaultHandlers(GetChromeTestDataDir());
  ASSERT_TRUE(embedded_test_server()->Start());

  content::WebContents* web_contents =
      browser()->GetTabStripModel()->GetActiveWebContents();
  ASSERT_NE(web_contents, nullptr);

  std::unique_ptr<DevToolsClientAdapter> adapter =
      DevToolsClientAdapter::CreateForTab(web_contents);
  ASSERT_NE(adapter, nullptr);

  DevToolsActionExecutor executor(base::BindRepeating(
      [](DevToolsClientAdapter* adapter,
         const ActionRouter::Request&) { return adapter; },
      adapter.get()));

  const GURL page_url = embedded_test_server()->GetURL("/title1.html");
  base::DictValue goto_params;
  goto_params.Set("url", page_url.spec());
  ActionResult goto_result = ExecuteAndWait(
      &executor, MakeAction(ActionRouter::Method::kGoto,
                            std::move(goto_params)));
  ASSERT_TRUE(goto_result.has_value())
      << (goto_result.has_value() ? "" : goto_result.error().message);
  ASSERT_TRUE(content::WaitForLoadStop(web_contents));
  EXPECT_EQ(web_contents->GetLastCommittedURL(), page_url);

  base::DictValue screenshot_params;
  screenshot_params.Set("format", "png");
  ActionResult screenshot_result = ExecuteAndWait(
      &executor, MakeAction(ActionRouter::Method::kScreenshot,
                            std::move(screenshot_params)));
  ASSERT_TRUE(screenshot_result.has_value())
      << (screenshot_result.has_value() ? ""
                                        : screenshot_result.error().message);

  base::DictValue evaluate_params;
  evaluate_params.Set(
      "expression",
      "document.body.dataset.cloudChromeExecutor = 'passed'; 'evaluated'");
  ActionResult evaluate_result = ExecuteAndWait(
      &executor, MakeAction(ActionRouter::Method::kEvaluate,
                            std::move(evaluate_params)));
  ASSERT_TRUE(evaluate_result.has_value())
      << (evaluate_result.has_value() ? ""
                                      : evaluate_result.error().message);
  EXPECT_EQ(content::EvalJs(web_contents,
                            "document.body.dataset.cloudChromeExecutor")
                .ExtractString(),
            "passed");

  adapter->Close();
}

IN_PROC_BROWSER_TEST_F(DevToolsActionExecutorBrowserTest,
                       PerformsNativeAxClickAndFill) {
  embedded_test_server()->RegisterRequestHandler(
      base::BindRepeating(&HandleNativeInputPage));
  ASSERT_TRUE(embedded_test_server()->Start());

  content::WebContents* web_contents =
      browser()->GetTabStripModel()->GetActiveWebContents();
  ASSERT_NE(web_contents, nullptr);
  const GURL page_url = embedded_test_server()->GetURL("/cloud-input.html");
  ASSERT_TRUE(content::NavigateToURL(web_contents, page_url));

  // RequestAXTreeSnapshot is intentionally one-shot and does not enable the
  // browser-side accessibility tree. Native AX actions need that live tree.
  std::unique_ptr<content::ScopedAccessibilityMode> accessibility_mode =
      content::BrowserAccessibilityState::GetInstance()
          ->CreateScopedModeForWebContents(web_contents,
                                           ui::kAXModeComplete);
  ASSERT_NE(accessibility_mode, nullptr);

  RefRegistry refs;
  RefLifecycleObserver lifecycle(web_contents, &refs, "space-input", 1);
  ASSERT_NE(lifecycle.current_page_id(), std::nullopt);
  const std::optional<RefRegistry::Scope> scope = lifecycle.ScopeForFrame(
      web_contents->GetPrimaryMainFrame());
  ASSERT_TRUE(scope);

  SnapshotBuilder snapshot_builder;
  std::optional<SnapshotBuilder::Result> snapshot_result;
  base::RunLoop snapshot_loop;
  snapshot_builder.Request(
      web_contents, SnapshotBuilder::kMaxNodes, base::Seconds(5),
      SnapshotBuilder::CrossFramePolicy::kSameOriginDirectDescendants,
      base::BindOnce(
          [](std::optional<SnapshotBuilder::Result>* result,
             base::RunLoop* loop, SnapshotBuilder::Result snapshot) {
            *result = std::move(snapshot);
            loop->Quit();
          },
          &snapshot_result, &snapshot_loop));
  snapshot_loop.Run();
  ASSERT_TRUE(snapshot_result);
  ASSERT_TRUE(snapshot_result->has_value())
      << snapshot_result->error().message;

  const SnapshotBuilder::Snapshot& snapshot = snapshot_result->value();
  RefRegistry::SnapshotRegistrationResult registered =
      refs.RegisterSnapshot(*scope, snapshot);
  ASSERT_TRUE(registered.has_value());
  ASSERT_EQ(registered->size(), snapshot.nodes.size());

  std::optional<size_t> button_index;
  std::optional<size_t> input_index;
  for (size_t index = 0; index < snapshot.nodes.size(); ++index) {
    const SnapshotBuilder::Node& node = snapshot.nodes[index];
    if (node.role == ax::mojom::Role::kButton && node.name == "Activate") {
      button_index = index;
    }
    if (node.role == ax::mojom::Role::kTextField && node.name == "Name") {
      input_index = index;
    }
  }
  ASSERT_TRUE(button_index);
  ASSERT_TRUE(input_index);

  spaces::SpaceControlLeaseRegistry leases;
  const base::Time now = base::Time::Now();
  ASSERT_EQ(spaces::SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease({
                .space_id = "space-input",
                .holder = spaces::SpaceControlLeaseRegistry::Holder::kAgent,
                .principal_id = "agent-input",
                .epoch = 1,
                .expires_at = now + base::Minutes(5),
                .runtime_generation = 1,
            }));

  AxActionExecutor executor(base::BindRepeating(
      [](content::WebContents* contents,
         const ActionRouter::Request&) {
        return contents->GetPrimaryMainFrame();
      },
      web_contents));
  ActionRouter router(
      &leases, &refs,
      base::BindRepeating(&AxActionExecutor::Execute,
                          base::Unretained(&executor)));

  auto make_request = [&](std::string method, RefRegistry::Ref ref,
                          base::DictValue params) {
    ActionRouter::Request request;
    request.method = std::move(method);
    request.space_id = scope->space_id;
    request.page_id = scope->page_id;
    request.principal_id = "agent-input";
    request.expected_epoch = 1;
    request.expected_runtime_generation = 1;
    request.deadline = base::Time::Now() + base::Seconds(5);
    request.expected_scope = *scope;
    request.target_ref = ref;
    request.parameters = std::move(params);
    return request;
  };

  base::test::TestFuture<ActionRouter::Result> click_result;
  router.Dispatch(make_request("page.click", (*registered)[*button_index],
                               base::DictValue()),
                  click_result.GetCallback());
  ASSERT_TRUE(click_result.Get().has_value());
  EXPECT_EQ(content::EvalJs(web_contents,
                            "document.body.dataset.clicked || ''")
                .ExtractString(),
            "yes");

  base::DictValue fill_params;
  fill_params.Set("value", "cloud chrome");
  base::test::TestFuture<ActionRouter::Result> fill_result;
  router.Dispatch(make_request("page.fill", (*registered)[*input_index],
                               std::move(fill_params)),
                  fill_result.GetCallback());
  ASSERT_TRUE(fill_result.Get().has_value());
  EXPECT_EQ(content::EvalJs(web_contents,
                            "document.getElementById('name').value")
                .ExtractString(),
            "cloud chrome");
  EXPECT_EQ(content::EvalJs(web_contents,
                            "document.body.dataset.inputValue || ''")
                .ExtractString(),
            "cloud chrome");
}

}  // namespace cloud_chrome::automation
