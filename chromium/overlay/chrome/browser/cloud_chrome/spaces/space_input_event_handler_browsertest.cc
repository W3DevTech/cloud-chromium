// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/common/chrome_switches.h"
#include "chrome/browser/cloud_chrome/spaces/space_input_event_handler.h"

#include <cstdlib>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/process/launch.h"
#include "base/process/process.h"
#include "base/run_loop.h"
#include "base/task/thread_pool.h"
#include "base/test/bind.h"
#include "base/test/run_until.h"
#include "base/test/test_future.h"
#include "base/threading/scoped_blocking_call.h"
#include "base/threading/thread_restrictions.h"
#include "base/time/time.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_controller.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"
#include "chrome/browser/cloud_chrome/spaces/space_profile_manager.h"
#include "chrome/browser/cloud_chrome/spaces/space_registry.h"
#include "chrome/browser/cloud_chrome/spaces/space_sidebar_controller.h"
#include "chrome/browser/cloud_chrome/spaces/space_window_switcher.h"
#include "base/functional/bind.h"
#include "chrome/browser/global_features.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/tabs/vertical_tab_strip_state_controller.h"
#include "chrome/browser/ui/views/cloud_chrome/space_control_indicator.h"
#include "chrome/browser/ui/views/cloud_chrome/space_selector_view.h"
#include "chrome/browser/ui/views/cloud_chrome/space_sidebar_host_view.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/views/frame/vertical_tab_strip_region_view.h"
#include "chrome/common/pref_names.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "chrome/test/base/interactive_test_utils.h"
#include "components/prefs/pref_service.h"
#include "components/viz/common/frame_sinks/copy_output_result.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/aura/window.h"
#include "ui/aura/window_event_dispatcher.h"
#include "ui/aura/window_tree_host.h"
#include "ui/base/base_window.h"
#include "ui/base/window_open_disposition.h"
#include "ui/events/event.h"
#include "ui/gfx/geometry/size.h"
#include "ui/views/controls/button/button_controller.h"
#include "ui/views/controls/button/label_button.h"
#include "ui/views/focus/focus_manager.h"
#include "ui/views/widget/widget.h"

namespace cloud_chrome::spaces {

namespace {

content::WebContents* WaitForActiveWebContents(
    BrowserWindowInterface* browser_window) {
  if (content::WebContents* contents =
          browser_window->GetTabStripModel()->GetActiveWebContents()) {
    return contents;
  }

  base::test::TestFuture<BrowserWindowInterface*> active_tab_future;
  auto subscription = browser_window->RegisterActiveTabDidChange(
      active_tab_future.GetRepeatingCallback());
  browser_window->OpenGURL(GURL("about:blank"),
                           WindowOpenDisposition::kNewForegroundTab);
  if (!active_tab_future.Wait()) {
    return nullptr;
  }
  return browser_window->GetTabStripModel()->GetActiveWebContents();
}

bool CaptureWithinBounds(content::WebContents* web_contents,
                         const gfx::Size& maximum_size) {
  content::RenderWidgetHostView* view =
      web_contents ? web_contents->GetRenderWidgetHostView() : nullptr;
  if (!view) {
    return false;
  }

  content::WaitForCopyableViewInWebContents(web_contents);

  bool captured = false;
  int captured_width = 0;
  int captured_height = 0;
  base::RunLoop run_loop;
  view->CopyFromSurface(
      gfx::Rect(), maximum_size, base::TimeDelta(),
      base::BindLambdaForTesting(
          [&](const content::CopyFromSurfaceResult& result) {
            if (result.has_value() && !result->bitmap.drawsNothing()) {
              captured = true;
              captured_width = result->bitmap.width();
              captured_height = result->bitmap.height();
            }
            run_loop.Quit();
          }));
  run_loop.Run();

  return captured && captured_width > 0 && captured_height > 0 &&
         captured_width <= maximum_size.width() &&
         captured_height <= maximum_size.height();
}

bool DispatchPhysicalPageEvent(BrowserWindowInterface* browser_window,
                               content::WebContents* web_contents) {
  if (!browser_window || !web_contents || !web_contents->GetNativeView() ||
      !browser_window->GetWindow() ||
      !browser_window->GetWindow()->GetNativeWindow()) {
    return false;
  }

  auto* page_window = static_cast<aura::Window*>(web_contents->GetNativeView());
  auto* browser_native_window = static_cast<aura::Window*>(
      browser_window->GetWindow()->GetNativeWindow());
  aura::WindowEventDispatcher* dispatcher =
      browser_native_window->GetHost()->dispatcher();
  ui::MouseEvent event(ui::EventType::kMousePressed, gfx::Point(), gfx::Point(),
                       base::TimeTicks::Now(), ui::EF_LEFT_MOUSE_BUTTON,
                       ui::EF_LEFT_MOUSE_BUTTON);
  std::ignore = dispatcher->DispatchEvent(page_window, &event);
  return event.handled();
}

bool RunXTestInput(const std::vector<std::string>& arguments) {
  base::ScopedBlockingCall blocking_call(FROM_HERE,
                                         base::BlockingType::WILL_BLOCK);
  base::ScopedAllowBaseSyncPrimitivesForTesting allow_sync_primitives;
  const char* helper_path = std::getenv("CLOUD_CHROME_XTEST_HELPER");
  if (!helper_path || !*helper_path) {
    return false;
  }
  base::CommandLine command{base::FilePath(helper_path)};
  for (const std::string& argument : arguments) {
    command.AppendArg(argument);
  }
  base::Process process = base::LaunchProcess(command, base::LaunchOptions());
  if (!process.IsValid()) {
    return false;
  }
  int exit_code = -1;
  return process.WaitForExit(&exit_code) && exit_code == 0;
}

bool SendXTestInput(std::vector<std::string> arguments) {
  base::test::TestFuture<bool> result;
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_BLOCKING},
      base::BindOnce(&RunXTestInput, std::move(arguments)),
      result.GetCallback());
  return result.Wait() && result.Get();
}

void InstallOsInputFixture(content::WebContents* contents) {
  ASSERT_TRUE(content::NavigateToURL(
      contents,
      GURL("data:text/html,<title>Space input fixture</title><body>")));
  ASSERT_TRUE(content::ExecJs(contents, R"(
    document.body.innerHTML =
        '<button id="target" style="position:fixed;inset:0;' +
        'width:100vw;height:100vh">target</button>';
    window.__osClicks = 0;
    window.__osKeys = [];
    const target = document.getElementById('target');
    target.addEventListener('click', event => {
      if (event.isTrusted) ++window.__osClicks;
    });
    document.addEventListener('keydown', event => {
      if (event.isTrusted) window.__osKeys.push(event.key);
    });
    window.__osInputReport = () =>
        window.__osClicks + '|' + window.__osKeys.join(',');
  )"));
  content::WaitForCopyableViewInWebContents(contents);
}

bool ClickAndTypeInActiveWindow(content::WebContents* contents) {
  content::RenderWidgetHostView* view =
      contents ? contents->GetRenderWidgetHostView() : nullptr;
  if (!view) {
    return false;
  }
  const gfx::Rect bounds = view->GetViewBounds();
  const gfx::Point center = bounds.CenterPoint();
  aura::Window* page_native_window =
      static_cast<aura::Window*>(contents->GetNativeView());
  aura::Window* root_window =
      page_native_window ? page_native_window->GetRootWindow() : nullptr;
  if (!root_window || !root_window->GetHost()) {
    return false;
  }
  const std::string expected_window =
      std::to_string(root_window->GetHost()->GetAcceleratedWidget());
  return SendXTestInput({"click", std::to_string(center.x()),
                         std::to_string(center.y()), expected_window}) &&
         SendXTestInput({"key", "a", expected_window});
}

}  // namespace

class SpaceInputEventHandlerBrowserTest : public InProcessBrowserTest {
 public:
  void SetUpCommandLine(base::CommandLine* command_line) override {
    InProcessBrowserTest::SetUpCommandLine(command_line);
    command_line->AppendSwitch(switches::kEnableCloudBrowsing);
  }

  void SetUpOnMainThread() override {
    InProcessBrowserTest::SetUpOnMainThread();
    // These tests drive several Space windows side by side to check input
    // fencing. Keep the one-visible-Space window switcher out of the way; it
    // is covered by space_layout_browsertest.cc.
    g_browser_process->GetFeatures()
        ->space_browser_service()
        ->window_switcher()
        ->SetEligibilityForTesting(base::BindRepeating(
            [](BrowserWindowInterface*) { return false; }));
  }
};

IN_PROC_BROWSER_TEST_F(SpaceInputEventHandlerBrowserTest,
                       OSDispatchedInputIsGatedPerSpace) {
  if (!std::getenv("CLOUD_CHROME_XTEST_HELPER")) {
    GTEST_SKIP() << "Requires the isolated-X11 XTest helper";
  }

  SpaceProfileManager profile_manager(g_browser_process->profile_manager());
  base::test::TestFuture<Profile*> profile_a_future;
  profile_manager.EnsureProfile("space-os-input-a",
                                profile_a_future.GetCallback());
  Profile* profile_a = profile_a_future.Get();
  ASSERT_NE(profile_a, nullptr);
  base::test::TestFuture<Profile*> profile_b_future;
  profile_manager.EnsureProfile("space-os-input-b",
                                profile_b_future.GetCallback());
  Profile* profile_b = profile_b_future.Get();
  ASSERT_NE(profile_b, nullptr);

  SpaceControlLeaseRegistry leases;
  SpaceRegistry registry(&leases);
  SpaceBrowserController browser_controller(&registry);

  base::test::TestFuture<BrowserWindowInterface*> window_a_future;
  browser_controller.CreateWindowForSpace("space-os-input-a", profile_a,
                                          window_a_future.GetCallback());
  BrowserWindowInterface* window_a = window_a_future.Get();
  ASSERT_NE(window_a, nullptr);
  base::test::TestFuture<BrowserWindowInterface*> window_b_future;
  browser_controller.CreateWindowForSpace("space-os-input-b", profile_b,
                                          window_b_future.GetCallback());
  BrowserWindowInterface* window_b = window_b_future.Get();
  ASSERT_NE(window_b, nullptr);

  const base::Time expiry = base::Time::Now() + base::Minutes(5);
  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease({
                .space_id = "space-os-input-a",
                .holder = SpaceControlLeaseRegistry::Holder::kHuman,
                .principal_id = "human-os-input-a",
                .epoch = 1,
                .expires_at = expiry,
                .runtime_generation = 1,
            }));
  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease({
                .space_id = "space-os-input-b",
                .holder = SpaceControlLeaseRegistry::Holder::kAgent,
                .principal_id = "agent-os-input-b",
                .epoch = 1,
                .expires_at = expiry,
                .runtime_generation = 1,
            }));

  content::WebContents* contents_a = WaitForActiveWebContents(window_a);
  content::WebContents* contents_b = WaitForActiveWebContents(window_b);
  ASSERT_NE(contents_a, nullptr);
  ASSERT_NE(contents_b, nullptr);
  window_a->GetWindow()->Show();
  window_b->GetWindow()->Show();
  ASSERT_TRUE(base::test::RunUntil([&] {
    auto* view_a = contents_a->GetRenderWidgetHostView();
    auto* view_b = contents_b->GetRenderWidgetHostView();
    return window_a->GetWindow()->IsVisible() &&
           window_b->GetWindow()->IsVisible() && view_a && view_b &&
           view_a->IsShowing() && view_b->IsShowing() &&
           view_a->IsSurfaceAvailableForCopy() &&
           view_b->IsSurfaceAvailableForCopy() &&
           !view_a->GetViewBounds().IsEmpty() &&
           !view_b->GetViewBounds().IsEmpty();
  }));
  InstallOsInputFixture(contents_a);
  InstallOsInputFixture(contents_b);

  window_b->GetWindow()->Activate();
  ASSERT_TRUE(base::test::RunUntil([&] {
    auto* view = contents_b->GetRenderWidgetHostView();
    return window_b->GetWindow()->IsActive() && view && view->IsShowing() &&
           view->IsSurfaceAvailableForCopy();
  }));
  contents_b->GetRenderWidgetHostView()->Focus();
  ASSERT_TRUE(ClickAndTypeInActiveWindow(contents_b));
  EXPECT_EQ(
      "0|",
      content::EvalJs(contents_b, "window.__osInputReport()").ExtractString());

  window_a->GetWindow()->Activate();
  ASSERT_TRUE(base::test::RunUntil([&] {
    auto* view = contents_a->GetRenderWidgetHostView();
    return window_a->GetWindow()->IsActive() && view && view->IsShowing() &&
           view->IsSurfaceAvailableForCopy();
  }));
  contents_a->GetRenderWidgetHostView()->Focus();
  ASSERT_TRUE(ClickAndTypeInActiveWindow(contents_a));
  EXPECT_EQ(
      "1|a",
      content::EvalJs(contents_a, "window.__osInputReport()").ExtractString());
  ASSERT_TRUE(window_a->GetWindow()->IsActive());

  // The non-focused B page remains independently actionable while A owns OS
  // focus. This is a browser-test-side page operation, not authenticated agent
  // dispatch through the product endpoint.
  ASSERT_TRUE(content::ExecJs(
      contents_b, "document.body.dataset.backgroundAction = 'completed'"));
  EXPECT_EQ(
      "completed",
      content::EvalJs(contents_b, "document.body.dataset.backgroundAction")
          .ExtractString());
  EXPECT_TRUE(window_a->GetWindow()->IsActive());

  CloseBrowserSynchronously(window_b);
  CloseBrowserSynchronously(window_a);
}

IN_PROC_BROWSER_TEST_F(SpaceInputEventHandlerBrowserTest,
                       BlocksPhysicalPageInputButLeavesBrowserChromeAvailable) {
  BrowserWindowInterface* browser_window = browser();
  ASSERT_NE(browser_window, nullptr);

  SpaceControlLeaseRegistry leases;
  SpaceRegistry registry(&leases);
  ASSERT_EQ(SpaceRegistry::BindResult::kBound,
            registry.BindProfile("space-input", browser_window->GetProfile()));
  ASSERT_EQ(SpaceRegistry::BindResult::kBound,
            registry.BindBrowserWindow("space-input", browser_window));
  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease({
                .space_id = "space-input",
                .holder = SpaceControlLeaseRegistry::Holder::kAgent,
                .principal_id = "agent-input",
                .epoch = 1,
                .expires_at = base::Time::Now() + base::Minutes(5),
                .runtime_generation = 1,
            }));

  content::WebContents* contents =
      browser_window->GetTabStripModel()->GetActiveWebContents();
  ASSERT_NE(contents, nullptr);
  auto* page_window = static_cast<aura::Window*>(contents->GetNativeView());
  auto* browser_native_window = static_cast<aura::Window*>(
      browser_window->GetWindow()->GetNativeWindow());
  ASSERT_NE(page_window, nullptr);
  ASSERT_NE(browser_native_window, nullptr);
  ASSERT_NE(page_window, browser_native_window);

  SpaceInputEventTargetResolver resolver(browser_window);
  EXPECT_EQ(SpaceInputEventTargetResolver::TargetKind::kPageContent,
            resolver.Resolve(page_window));
  EXPECT_EQ(SpaceInputEventTargetResolver::TargetKind::kBrowserChrome,
            resolver.Resolve(browser_native_window));

  aura::WindowEventDispatcher* dispatcher =
      browser_native_window->GetHost()->dispatcher();

  ui::MouseEvent physical_page_event(ui::EventType::kMousePressed, gfx::Point(),
                                     gfx::Point(), base::TimeTicks::Now(),
                                     ui::EF_LEFT_MOUSE_BUTTON,
                                     ui::EF_LEFT_MOUSE_BUTTON);
  std::ignore = dispatcher->DispatchEvent(page_window, &physical_page_event);
  EXPECT_TRUE(physical_page_event.handled());

  ui::MouseEvent physical_chrome_event(
      ui::EventType::kMousePressed, gfx::Point(), gfx::Point(),
      base::TimeTicks::Now(), ui::EF_LEFT_MOUSE_BUTTON,
      ui::EF_LEFT_MOUSE_BUTTON);
  std::ignore =
      dispatcher->DispatchEvent(browser_native_window, &physical_chrome_event);
  EXPECT_FALSE(physical_chrome_event.handled());

  // The synthesized bit is not an authentication mechanism and cannot bypass
  // the page-input fence. Agent commands must use the explicit
  // principal/epoch/runtime-generation path instead.
  ui::MouseEvent synthesized_page_event(
      ui::EventType::kMousePressed, gfx::Point(), gfx::Point(),
      base::TimeTicks::Now(), ui::EF_LEFT_MOUSE_BUTTON | ui::EF_IS_SYNTHESIZED,
      ui::EF_LEFT_MOUSE_BUTTON);
  std::ignore = dispatcher->DispatchEvent(page_window, &synthesized_page_event);
  EXPECT_TRUE(synthesized_page_event.handled());
}

IN_PROC_BROWSER_TEST_F(SpaceInputEventHandlerBrowserTest,
                       KeepsHumanPageInputAvailableWhileFencingAgentSpace) {
  SpaceProfileManager profile_manager(g_browser_process->profile_manager());

  base::test::TestFuture<Profile*> human_profile_future;
  profile_manager.EnsureProfile("space-concurrent-human",
                                human_profile_future.GetCallback());
  Profile* human_profile = human_profile_future.Get();
  ASSERT_NE(human_profile, nullptr);

  base::test::TestFuture<Profile*> agent_profile_future;
  profile_manager.EnsureProfile("space-concurrent-agent",
                                agent_profile_future.GetCallback());
  Profile* agent_profile = agent_profile_future.Get();
  ASSERT_NE(agent_profile, nullptr);

  SpaceControlLeaseRegistry leases;
  SpaceRegistry registry(&leases);
  SpaceBrowserController browser_controller(&registry);

  base::test::TestFuture<BrowserWindowInterface*> human_window_future;
  browser_controller.CreateWindowForSpace("space-concurrent-human",
                                          human_profile,
                                          human_window_future.GetCallback());
  BrowserWindowInterface* human_window = human_window_future.Get();
  ASSERT_NE(human_window, nullptr);

  base::test::TestFuture<BrowserWindowInterface*> agent_window_future;
  browser_controller.CreateWindowForSpace("space-concurrent-agent",
                                          agent_profile,
                                          agent_window_future.GetCallback());
  BrowserWindowInterface* agent_window = agent_window_future.Get();
  ASSERT_NE(agent_window, nullptr);
  EXPECT_NE(human_window, agent_window);
  human_window->GetWindow()->Show();
  agent_window->GetWindow()->Show();
  ASSERT_TRUE(base::test::RunUntil([&] {
    return human_window->GetWindow()->IsVisible() &&
           agent_window->GetWindow()->IsVisible();
  }));
  content::WebContents* human_contents = WaitForActiveWebContents(human_window);
  content::WebContents* agent_contents = WaitForActiveWebContents(agent_window);
  ASSERT_NE(human_contents, nullptr);
  ASSERT_NE(agent_contents, nullptr);
  ASSERT_TRUE(content::NavigateToURL(
      human_contents, GURL("data:text/html,<title>Human input</title><body>")));
  ASSERT_TRUE(content::NavigateToURL(
      agent_contents, GURL("data:text/html,<title>Agent input</title><body>")));
  ASSERT_TRUE(base::test::RunUntil([&] {
    auto* human_view = human_contents->GetRenderWidgetHostView();
    auto* agent_view = agent_contents->GetRenderWidgetHostView();
    return human_view && agent_view && human_view->IsShowing() &&
           agent_view->IsShowing() && human_view->GetNativeView() &&
           agent_view->GetNativeView() &&
           human_view->GetNativeView()->GetRootWindow() &&
           agent_view->GetNativeView()->GetRootWindow();
  }));

  const base::Time lease_expiry = base::Time::Now() + base::Minutes(5);
  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease({
                .space_id = "space-concurrent-human",
                .holder = SpaceControlLeaseRegistry::Holder::kHuman,
                .principal_id = "human-concurrent",
                .epoch = 1,
                .expires_at = lease_expiry,
                .runtime_generation = 1,
            }));
  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease({
                .space_id = "space-concurrent-agent",
                .holder = SpaceControlLeaseRegistry::Holder::kAgent,
                .principal_id = "agent-concurrent",
                .epoch = 1,
                .expires_at = lease_expiry,
                .runtime_generation = 1,
            }));

  auto dispatch_physical_page_event = [](BrowserWindowInterface* window) {
    content::WebContents* contents = WaitForActiveWebContents(window);
    EXPECT_NE(contents, nullptr);
    if (!contents) {
      return false;
    }
    content::RenderWidgetHostView* view = contents->GetRenderWidgetHostView();
    EXPECT_TRUE(base::test::RunUntil([&] {
      return window->GetWindow()->IsVisible() && view && view->IsShowing() &&
             view->GetNativeView() && view->GetNativeView()->GetRootWindow();
    }));

    auto* page_window = static_cast<aura::Window*>(contents->GetNativeView());
    auto* browser_native_window =
        static_cast<aura::Window*>(window->GetWindow()->GetNativeWindow());
    EXPECT_NE(page_window, nullptr);
    EXPECT_NE(browser_native_window, nullptr);
    if (!page_window || !browser_native_window) {
      return false;
    }

    aura::WindowEventDispatcher* dispatcher =
        browser_native_window->GetHost()->dispatcher();
    ui::MouseEvent event(ui::EventType::kMousePressed, gfx::Point(),
                         gfx::Point(), base::TimeTicks::Now(),
                         ui::EF_LEFT_MOUSE_BUTTON, ui::EF_LEFT_MOUSE_BUTTON);
    std::ignore = dispatcher->DispatchEvent(page_window, &event);
    return event.handled();
  };

  // Dispatch through each window's real Aura dispatcher in both directions.
  // The result must be scoped to the Space owning that browser window.
  EXPECT_FALSE(dispatch_physical_page_event(human_window));
  EXPECT_TRUE(dispatch_physical_page_event(agent_window));
  EXPECT_FALSE(dispatch_physical_page_event(human_window));
  EXPECT_TRUE(dispatch_physical_page_event(agent_window));

  CloseBrowserSynchronously(agent_window);
  CloseBrowserSynchronously(human_window);
}

IN_PROC_BROWSER_TEST_F(SpaceInputEventHandlerBrowserTest,
                       ConcurrentSpacesKeepCapturePopupAndTeardownScoped) {
  SpaceProfileManager profile_manager(g_browser_process->profile_manager());

  base::test::TestFuture<Profile*> space_a_profile_future;
  profile_manager.EnsureProfile("space-capture-a",
                                space_a_profile_future.GetCallback());
  Profile* space_a_profile = space_a_profile_future.Get();
  ASSERT_NE(space_a_profile, nullptr);

  base::test::TestFuture<Profile*> space_b_profile_future;
  profile_manager.EnsureProfile("space-capture-b",
                                space_b_profile_future.GetCallback());
  Profile* space_b_profile = space_b_profile_future.Get();
  ASSERT_NE(space_b_profile, nullptr);

  SpaceControlLeaseRegistry leases;
  SpaceRegistry registry(&leases);
  SpaceBrowserController browser_controller(&registry);

  base::test::TestFuture<BrowserWindowInterface*> space_a_window_future;
  browser_controller.CreateWindowForSpace("space-capture-a", space_a_profile,
                                          space_a_window_future.GetCallback());
  BrowserWindowInterface* space_a_window = space_a_window_future.Get();
  ASSERT_NE(space_a_window, nullptr);

  base::test::TestFuture<BrowserWindowInterface*> space_b_window_future;
  browser_controller.CreateWindowForSpace("space-capture-b", space_b_profile,
                                          space_b_window_future.GetCallback());
  BrowserWindowInterface* space_b_window = space_b_window_future.Get();
  ASSERT_NE(space_b_window, nullptr);
  space_a_window->GetWindow()->Show();
  space_b_window->GetWindow()->Show();
  ASSERT_TRUE(base::test::RunUntil([&] {
    return space_a_window->GetWindow()->IsVisible() &&
           space_b_window->GetWindow()->IsVisible();
  }));

  const base::Time lease_expiry = base::Time::Now() + base::Minutes(5);
  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease({
                .space_id = "space-capture-a",
                .holder = SpaceControlLeaseRegistry::Holder::kHuman,
                .principal_id = "human-capture-a",
                .epoch = 1,
                .expires_at = lease_expiry,
                .runtime_generation = 1,
            }));
  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease({
                .space_id = "space-capture-b",
                .holder = SpaceControlLeaseRegistry::Holder::kAgent,
                .principal_id = "agent-capture-b",
                .epoch = 1,
                .expires_at = lease_expiry,
                .runtime_generation = 1,
            }));

  content::WebContents* space_a_contents =
      WaitForActiveWebContents(space_a_window);
  content::WebContents* space_b_contents =
      WaitForActiveWebContents(space_b_window);
  ASSERT_NE(space_a_contents, nullptr);
  ASSERT_NE(space_b_contents, nullptr);
  ASSERT_TRUE(content::NavigateToURL(
      space_a_contents, GURL("data:text/html,<h1>Space A</h1>")));
  ASSERT_TRUE(content::NavigateToURL(
      space_b_contents, GURL("data:text/html,<h1>Space B</h1>")));
  ASSERT_TRUE(base::test::RunUntil([&] {
    auto* view_a = space_a_contents->GetRenderWidgetHostView();
    auto* view_b = space_b_contents->GetRenderWidgetHostView();
    return view_a && view_b && view_a->IsShowing() && view_b->IsShowing() &&
           view_a->IsSurfaceAvailableForCopy() &&
           view_b->IsSurfaceAvailableForCopy();
  }));

  constexpr gfx::Size kCaptureMaximumSize(64, 64);
  EXPECT_TRUE(CaptureWithinBounds(space_a_contents, kCaptureMaximumSize));
  EXPECT_TRUE(CaptureWithinBounds(space_b_contents, kCaptureMaximumSize));
  EXPECT_FALSE(DispatchPhysicalPageEvent(space_a_window, space_a_contents));
  EXPECT_TRUE(DispatchPhysicalPageEvent(space_b_window, space_b_contents));

  const int space_b_tab_count_before_popup =
      space_b_window->GetTabStripModel()->count();
  content::WebContents* popup = nullptr;
  {
    // Keep this observer scoped to the page-created same-window tab. New
    // browser windows are intentionally not adopted by SpaceRegistry yet.
    content::WebContentsAddedObserver popup_observer;
    ASSERT_TRUE(content::ExecJs(space_b_contents,
                                "window.open('about:blank', '_blank')"));
    popup = popup_observer.GetWebContents();
  }
  ASSERT_NE(popup, nullptr);
  ASSERT_TRUE(content::WaitForLoadStop(popup));

  EXPECT_EQ(static_cast<content::BrowserContext*>(space_b_profile),
            popup->GetBrowserContext());
  ASSERT_NE(TabStripModel::kNoTab,
            space_b_window->GetTabStripModel()->GetIndexOfWebContents(popup));
  EXPECT_EQ(TabStripModel::kNoTab,
            space_a_window->GetTabStripModel()->GetIndexOfWebContents(popup));
  EXPECT_TRUE(DispatchPhysicalPageEvent(space_b_window, popup));
  EXPECT_FALSE(DispatchPhysicalPageEvent(space_a_window, space_a_contents));

  content::WebContentsDestroyedWatcher popup_destroyed(popup);
  space_b_window->GetTabStripModel()->CloseWebContents(
      popup, TabCloseTypes::CLOSE_USER_GESTURE);
  popup_destroyed.Wait();
  EXPECT_EQ(space_b_tab_count_before_popup,
            space_b_window->GetTabStripModel()->count());

  CloseBrowserSynchronously(space_b_window);
  EXPECT_EQ(nullptr, registry.GetBrowserWindow("space-capture-b"));
  ASSERT_TRUE(content::ExecJs(
      space_a_contents, "document.body.dataset.teardown = 'space-b-closed';"));
  EXPECT_FALSE(DispatchPhysicalPageEvent(space_a_window, space_a_contents));

  CloseBrowserSynchronously(space_a_window);
}

IN_PROC_BROWSER_TEST_F(SpaceInputEventHandlerBrowserTest,
                       SidebarSnapshotSortsAndSelectsExistingSpaceWindow) {
  SpaceProfileManager profile_manager(g_browser_process->profile_manager());

  base::test::TestFuture<Profile*> profile_a_future;
  profile_manager.EnsureProfile("space-sidebar-a",
                                profile_a_future.GetCallback());
  Profile* profile_a = profile_a_future.Get();
  ASSERT_NE(profile_a, nullptr);

  base::test::TestFuture<Profile*> profile_b_future;
  profile_manager.EnsureProfile("space-sidebar-b",
                                profile_b_future.GetCallback());
  Profile* profile_b = profile_b_future.Get();
  ASSERT_NE(profile_b, nullptr);

  SpaceControlLeaseRegistry leases;
  SpaceRegistry registry(&leases);
  SpaceBrowserController browser_controller(&registry);

  base::test::TestFuture<BrowserWindowInterface*> window_b_future;
  browser_controller.CreateWindowForSpace("space-sidebar-b", profile_b,
                                          window_b_future.GetCallback());
  BrowserWindowInterface* window_b = window_b_future.Get();
  ASSERT_NE(window_b, nullptr);

  base::test::TestFuture<BrowserWindowInterface*> window_a_future;
  browser_controller.CreateWindowForSpace("space-sidebar-a", profile_a,
                                          window_a_future.GetCallback());
  BrowserWindowInterface* window_a = window_a_future.Get();
  ASSERT_NE(window_a, nullptr);

  SpaceSidebarController sidebar(&registry, &leases);
  int notification_count = 0;
  auto notification_subscription = sidebar.RegisterOnChanged(
      base::BindLambdaForTesting([&]() { ++notification_count; }));

  const base::Time lease_expiry = base::Time::Now() + base::Minutes(5);
  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease({
                .space_id = "space-sidebar-a",
                .holder = SpaceControlLeaseRegistry::Holder::kHuman,
                .principal_id = "human-sidebar",
                .epoch = 1,
                .expires_at = lease_expiry,
                .runtime_generation = 1,
            }));
  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease({
                .space_id = "space-sidebar-b",
                .holder = SpaceControlLeaseRegistry::Holder::kAgent,
                .principal_id = "agent-sidebar",
                .epoch = 1,
                .expires_at = lease_expiry,
                .runtime_generation = 1,
            }));

  const std::vector<SpaceSidebarController::SpaceEntry> snapshot =
      sidebar.GetSnapshot();
  ASSERT_EQ(2u, snapshot.size());
  EXPECT_EQ("space-sidebar-a", snapshot[0].space_id);
  EXPECT_EQ("space-sidebar-b", snapshot[1].space_id);
  EXPECT_TRUE(snapshot[0].has_profile);
  EXPECT_TRUE(snapshot[0].has_browser_window);
  EXPECT_EQ(SpaceControlLeaseRegistry::Holder::kHuman,
            snapshot[0].lease_holder);
  EXPECT_TRUE(snapshot[0].lease_active);
  EXPECT_FALSE(snapshot[0].lease_expired);
  EXPECT_EQ(SpaceControlLeaseRegistry::Holder::kAgent,
            snapshot[1].lease_holder);
  EXPECT_TRUE(snapshot[1].lease_active);
  EXPECT_FALSE(snapshot[1].lease_expired);

  content::WebContents* window_b_contents = WaitForActiveWebContents(window_b);
  ASSERT_NE(window_b_contents, nullptr);
  const int window_b_tab_count = window_b->GetTabStripModel()->count();

  EXPECT_EQ(SpaceSidebarController::SelectionResult::kSelected,
            sidebar.SelectSpace("space-sidebar-b"));
  EXPECT_EQ(profile_b, sidebar.GetSelectedProfile());
  EXPECT_EQ(window_b, sidebar.GetSelectedBrowserWindow());
  EXPECT_EQ(window_b_contents,
            window_b->GetTabStripModel()->GetActiveWebContents());
  EXPECT_EQ(window_b_tab_count, window_b->GetTabStripModel()->count());
  EXPECT_TRUE(sidebar.GetSnapshot()[1].selected);

  ::cloud_chrome::views::SpaceSelectorView selector(&sidebar);
  ASSERT_EQ(2u, selector.space_button_count_for_testing());
  ASSERT_NE(nullptr, selector.space_button_for_testing("space-sidebar-a"));
  ASSERT_NE(nullptr, selector.space_button_for_testing("space-sidebar-b"));
  EXPECT_EQ(u"Space space-sidebar-a (human control)",
            selector.space_button_for_testing("space-sidebar-a")->GetText());
  EXPECT_EQ(u"Space space-sidebar-b (agent control)",
            selector.space_button_for_testing("space-sidebar-b")->GetText());

  ::cloud_chrome::views::SpaceControlIndicator control_indicator(&sidebar);
  EXPECT_EQ(::cloud_chrome::views::SpaceControlIndicator::State::kAgentControl,
            control_indicator.state());
  EXPECT_EQ(u"Agent control", control_indicator.status_text());

  BrowserView* browser_view_b = BrowserView::GetBrowserViewForBrowser(window_b);
  ASSERT_NE(browser_view_b, nullptr);
  VerticalTabStripRegionView* region_view =
      browser_view_b->vertical_tab_strip_region_view_for_testing();
  ASSERT_NE(region_view, nullptr);
  region_view->SetProductSidebarView(
      std::make_unique<::cloud_chrome::views::SpaceSidebarHostView>(&sidebar));
  ASSERT_NE(region_view->product_sidebar_view_for_testing(), nullptr);
  auto* host_view = static_cast<::cloud_chrome::views::SpaceSidebarHostView*>(
      region_view->product_sidebar_view_for_testing());
  ASSERT_NE(region_view->GetTabStripView(), nullptr);
  // The sidebar and the tab strip share the region's content area.
  ::views::View* content_area =
      region_view->product_sidebar_view_for_testing()->parent();
  ASSERT_NE(content_area, nullptr);
  ASSERT_EQ(content_area, region_view->GetTabStripView()->parent());
  const std::optional<size_t> product_sidebar_index =
      content_area->GetIndexOf(region_view->product_sidebar_view_for_testing());
  const std::optional<size_t> tab_strip_index =
      content_area->GetIndexOf(region_view->GetTabStripView());
  ASSERT_TRUE(product_sidebar_index.has_value());
  ASSERT_TRUE(tab_strip_index.has_value());
  EXPECT_EQ(product_sidebar_index.value() + 1, tab_strip_index.value());
  EXPECT_EQ(
      2u, host_view->selector_for_testing()->space_button_count_for_testing());
  EXPECT_EQ(::cloud_chrome::views::SpaceControlIndicator::State::kAgentControl,
            host_view->control_indicator_for_testing()->state());

  host_view->SetCompactPresentation(true);
  EXPECT_TRUE(host_view->compact_mode_for_testing());
  EXPECT_TRUE(host_view->selector_for_testing()->compact_mode_for_testing());
  EXPECT_TRUE(
      host_view->control_indicator_for_testing()->compact_mode_for_testing());
  auto* compact_space_button =
      host_view->selector_for_testing()->space_button_for_testing(
          "space-sidebar-a");
  ASSERT_NE(compact_space_button, nullptr);
  EXPECT_EQ(u"Space space-sidebar-a (human control)",
            compact_space_button->GetText());
  EXPECT_EQ(u"Space space-sidebar-a (human control)",
            compact_space_button->GetTooltipText());
  EXPECT_EQ(u"Space space-sidebar-a (human control)",
            compact_space_button->GetViewAccessibility().GetCachedName());
  EXPECT_EQ(u"Agent control",
            host_view->control_indicator_for_testing()->status_text());
  EXPECT_EQ(u"Agent control", host_view->control_indicator_for_testing()
                                  ->GetViewAccessibility()
                                  .GetCachedName());
  host_view->SetCompactPresentation(false);
  EXPECT_FALSE(host_view->compact_mode_for_testing());
  EXPECT_FALSE(host_view->selector_for_testing()->compact_mode_for_testing());
  EXPECT_FALSE(
      host_view->control_indicator_for_testing()->compact_mode_for_testing());
  EXPECT_TRUE(compact_space_button->GetTooltipText().empty());

  EXPECT_EQ(SpaceSidebarController::SelectionResult::kUnknownSpace,
            sidebar.SelectSpace("space-sidebar-unknown"));
  EXPECT_EQ(window_b, sidebar.GetSelectedBrowserWindow());

  EXPECT_EQ(3, notification_count);
  registry.RemoveSpace("space-sidebar-b");
  EXPECT_EQ(5, notification_count);
  base::RunLoop().RunUntilIdle();
  EXPECT_EQ(1u, selector.space_button_count_for_testing());
  EXPECT_EQ(nullptr, selector.space_button_for_testing("space-sidebar-b"));
  EXPECT_EQ(::cloud_chrome::views::SpaceControlIndicator::State::kNoSelection,
            control_indicator.state());
  base::RunLoop().RunUntilIdle();
  EXPECT_EQ(
      1u, host_view->selector_for_testing()->space_button_count_for_testing());
  EXPECT_EQ(::cloud_chrome::views::SpaceControlIndicator::State::kNoSelection,
            host_view->control_indicator_for_testing()->state());
  region_view->SetProductSidebarView(
      std::make_unique<::cloud_chrome::views::SpaceSidebarHostView>(&sidebar));
  auto* replacement_host_view =
      static_cast<::cloud_chrome::views::SpaceSidebarHostView*>(
          region_view->product_sidebar_view_for_testing());
  ASSERT_NE(replacement_host_view, nullptr);
  EXPECT_EQ(1u, replacement_host_view->selector_for_testing()
                    ->space_button_count_for_testing());
  region_view->SetProductSidebarView(nullptr);
  EXPECT_EQ(nullptr, region_view->product_sidebar_view_for_testing());
  EXPECT_FALSE(sidebar.GetSelectedSpaceId().has_value());
  EXPECT_EQ(nullptr, sidebar.GetSelectedProfile());
  EXPECT_EQ(nullptr, sidebar.GetSelectedBrowserWindow());
  ASSERT_EQ(1u, sidebar.GetSnapshot().size());
  EXPECT_FALSE(sidebar.GetSnapshot()[0].selected);

  CloseBrowserSynchronously(window_b);
  CloseBrowserSynchronously(window_a);
}

}  // namespace cloud_chrome::spaces
