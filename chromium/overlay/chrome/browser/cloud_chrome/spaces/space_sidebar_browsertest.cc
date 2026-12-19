// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <algorithm>
#include <utility>

#include "chrome/common/chrome_switches.h"
#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/raw_ref.h"
#include "base/test/run_until.h"
#include "base/test/test_future.h"
#include "base/time/time.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_controller.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"
#include "chrome/browser/cloud_chrome/spaces/space_profile_manager.h"
#include "chrome/browser/cloud_chrome/spaces/space_registry.h"
#include "chrome/browser/cloud_chrome/spaces/space_sidebar_controller.h"
#include "chrome/browser/global_features.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/create_browser_window.h"
#include "chrome/browser/ui/tabs/tab_model.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/tabs/vertical_tab_strip_state_controller.h"
#include "chrome/browser/ui/views/cloud_chrome/space_control_indicator.h"
#include "chrome/browser/ui/views/cloud_chrome/space_selector_view.h"
#include "chrome/browser/ui/views/cloud_chrome/space_sidebar_host_view.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/views/frame/vertical_tab_strip_region_view.h"
#include "chrome/browser/ui/views/tabs/dragging/drag_session_data.h"
#include "chrome/browser/ui/views/tabs/dragging/tab_drag_context.h"
#include "chrome/browser/ui/views/tabs/dragging/tab_drag_target.h"
#include "chrome/browser/ui/views/tabs/tab_slot_view.h"
#include "chrome/common/pref_names.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "components/prefs/pref_service.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/accessibility/ax_node_data.h"
#include "ui/base/base_window.h"
#include "ui/base/test/ui_controls.h"
#include "ui/events/event.h"
#include "ui/views/controls/button/button_controller.h"
#include "ui/views/controls/button/label_button.h"
#include "ui/views/controls/resize_area.h"
#include "ui/views/focus/focus_manager.h"
#include "ui/views/view.h"
#include "ui/views/widget/widget.h"
#include "url/gurl.h"

#if BUILDFLAG(IS_MAC)
#include "chrome/browser/cloud_chrome/spaces/space_input_event_handler_mac.h"
#include "chrome/browser/ui/omnibox/omnibox_view.h"
#include "chrome/browser/ui/views/location_bar/location_bar_view.h"
#endif

namespace cloud_chrome::spaces {

namespace {

void RecordCrossSpaceDrop(int* drop_requests,
                          std::string* requested_destination,
                          GURL* requested_url,
                          std::string destination_space_id,
                          GURL url,
                          std::u16string) {
  ++*drop_requests;
  *requested_destination = std::move(destination_space_id);
  *requested_url = std::move(url);
}

class TestSpaceTabDragController final : public TabDragTarget::DragController {
 public:
  TestSpaceTabDragController(const DragSessionData& session,
                             TabDragContext* attached_context)
      : session_(session), attached_context_(attached_context) {}
  ~TestSpaceTabDragController() override = default;

  std::unique_ptr<tabs::TabModel> DetachTabAtForInsertion(int) override {
    return nullptr;
  }
  const DragSessionData& GetSessionData() const override { return *session_; }
  const TabDragContext* GetAttachedContext() const override {
    return attached_context_.get();
  }

 private:
  raw_ref<const DragSessionData> session_;
  raw_ptr<TabDragContext> attached_context_;
};

}  // namespace

class SpaceSidebarBrowserTest : public InProcessBrowserTest {
 public:
  void SetUpCommandLine(base::CommandLine* command_line) override {
    InProcessBrowserTest::SetUpCommandLine(command_line);
    command_line->AppendSwitch(switches::kEnableCloudBrowsing);
  }
 protected:
  void CheckSpacePresentation(const char* space_id,
                              int expected_width,
                              bool expected_collapsed,
                              bool configure) {
    SpaceProfileManager manager(g_browser_process->profile_manager());
    base::test::TestFuture<Profile*> profile_future;
    manager.EnsureProfile(space_id, profile_future.GetCallback());
    Profile* profile = profile_future.Get();
    ASSERT_NE(profile, nullptr);
    auto* service = g_browser_process->GetFeatures()->space_browser_service();
    base::test::TestFuture<BrowserWindowInterface*> window_future;
    service->browser_controller()->CreateWindowForSpace(
        space_id, profile, window_future.GetCallback());
    auto* window = window_future.Get();
    ASSERT_NE(window, nullptr);
    window->GetWindow()->Show();
    ASSERT_TRUE(
        base::test::RunUntil([&] { return window->GetWindow()->IsActive(); }));
    auto* tabs = tabs::VerticalTabStripStateController::From(window);
    ASSERT_NE(tabs, nullptr);
    ASSERT_TRUE(tabs->ShouldDisplayVerticalTabs());
    if (configure) {
      tabs->SetUncollapsedWidth(expected_width);
      tabs->RequestCollapse(expected_collapsed);
    }
    ASSERT_TRUE(base::test::RunUntil([&] {
      return tabs->IsCollapsed() == expected_collapsed &&
             tabs->GetUncollapsedWidth() == expected_width;
    }));
    RunScheduledLayouts();
    auto* view = BrowserView::GetBrowserViewForBrowser(window);
    ASSERT_NE(view, nullptr);
    auto* region = view->vertical_tab_strip_region_view_for_testing();
    ASSERT_NE(region, nullptr);
    auto* sidebar = static_cast<::cloud_chrome::views::SpaceSidebarHostView*>(
        region->product_sidebar_view_for_testing());
    ASSERT_NE(sidebar, nullptr);
    EXPECT_EQ(expected_collapsed, sidebar->compact_mode_for_testing());
    EXPECT_NE(
        nullptr,
        sidebar->selector_for_testing()->space_button_for_testing(space_id));
    if (configure) {
      base::test::TestFuture<void> saved;
      profile->GetPrefs()->CommitPendingWrite(saved.GetCallback());
      ASSERT_TRUE(saved.Wait());
    }
    CloseBrowserSynchronously(window);
    service->registry()->RemoveSpace(space_id);
  }
};

// Disabled with the Space layout (Labs -> Cloud browsing): this covers the
// former Space selector rail, which the full-height sidebar and the Spaces
// overview replace. See space_layout_browsertest.cc for the new layout.
IN_PROC_BROWSER_TEST_F(SpaceSidebarBrowserTest,
                       DISABLED_PRE_RestoresPerSpaceSidebarPresentation) {
  CheckSpacePresentation("sidebar-restore-a", 254, true, true);
  CheckSpacePresentation("sidebar-restore-b", 310, false, true);
}

// Disabled with the Space layout (Labs -> Cloud browsing): this covers the
// former Space selector rail, which the full-height sidebar and the Spaces
// overview replace. See space_layout_browsertest.cc for the new layout.
IN_PROC_BROWSER_TEST_F(SpaceSidebarBrowserTest,
                       DISABLED_RestoresPerSpaceSidebarPresentation) {
  CheckSpacePresentation("sidebar-restore-b", 310, false, false);
  CheckSpacePresentation("sidebar-restore-a", 254, true, false);
}

// Disabled with the Space layout (Labs -> Cloud browsing): this covers the
// former Space selector rail, which the full-height sidebar and the Spaces
// overview replace. See space_layout_browsertest.cc for the new layout.
IN_PROC_BROWSER_TEST_F(SpaceSidebarBrowserTest,
                       DISABLED_SpaceWindowsUseVerticalTabNavigationByDefault) {
  ui_controls::EnableUIControls();
  base::ScopedClosureRunner reset_ui_controls(
      base::BindOnce(&ui_controls::ResetUIControlsIfEnabled));

  SpaceProfileManager profile_manager(g_browser_process->profile_manager());

  base::test::TestFuture<Profile*> vertical_profile_future;
  profile_manager.EnsureProfile("space-vertical-tabs",
                                vertical_profile_future.GetCallback());
  Profile* vertical_profile = vertical_profile_future.Get();
  ASSERT_NE(vertical_profile, nullptr);
  ASSERT_TRUE(vertical_profile->GetPrefs()
                  ->FindPreference(prefs::kVerticalTabsEnabled)
                  ->IsDefaultValue());

  auto* space_service =
      g_browser_process->GetFeatures()->space_browser_service();
  ASSERT_NE(space_service, nullptr);
  SpaceBrowserController* browser_controller =
      space_service->browser_controller();
  ASSERT_NE(browser_controller, nullptr);

  base::test::TestFuture<BrowserWindowInterface*> vertical_window_future;
  browser_controller->CreateWindowForSpace(
      "space-vertical-tabs", vertical_profile,
      vertical_window_future.GetCallback());
  BrowserWindowInterface* vertical_window = vertical_window_future.Get();
  ASSERT_NE(vertical_window, nullptr);

  auto* vertical_tabs =
      tabs::VerticalTabStripStateController::From(vertical_window);
  ASSERT_NE(vertical_tabs, nullptr);
  EXPECT_TRUE(vertical_tabs->ShouldDisplayVerticalTabs());

  BrowserView* browser_view =
      BrowserView::GetBrowserViewForBrowser(vertical_window);
  ASSERT_NE(browser_view, nullptr);
  RunScheduledLayouts();
  EXPECT_TRUE(browser_view->ShouldDrawVerticalTabStrip());

  VerticalTabStripRegionView* region_view =
      browser_view->vertical_tab_strip_region_view_for_testing();
  ASSERT_NE(region_view, nullptr);
  EXPECT_TRUE(region_view->GetVisible());

  ASSERT_NE(region_view->product_sidebar_view_for_testing(), nullptr);
  auto* production_sidebar =
      static_cast<::cloud_chrome::views::SpaceSidebarHostView*>(
          region_view->product_sidebar_view_for_testing());
  ASSERT_NE(production_sidebar, nullptr);
  ASSERT_TRUE(base::test::RunUntil([&]() {
    return production_sidebar->selector_for_testing()
               ->space_button_count_for_testing() == 1u;
  }));
  auto* production_space_button =
      production_sidebar->selector_for_testing()->space_button_for_testing(
          "space-vertical-tabs");
  ASSERT_NE(production_space_button, nullptr);
  EXPECT_TRUE(production_space_button->GetViewAccessibility().IsAccessibilityFocusable());
  EXPECT_EQ(u"Space space-vertical-tabs",
            production_space_button->GetViewAccessibility().GetCachedName());
  EXPECT_FALSE(production_sidebar->compact_mode_for_testing());

  production_space_button->button_controller()->NotifyClick();
  ASSERT_TRUE(base::test::RunUntil([&]() {
    return production_space_button->GetState() ==
           ::views::Button::STATE_PRESSED;
  }));

  const int changed_width = vertical_tabs->GetUncollapsedWidth() + 20;
  vertical_tabs->SetUncollapsedWidth(changed_width);
  EXPECT_EQ(changed_width, vertical_tabs->GetUncollapsedWidth());

  auto* resize_area = region_view->resize_area_for_testing();
  ASSERT_NE(resize_area, nullptr);
  EXPECT_EQ(ax::mojom::Role::kSlider,
            resize_area->GetViewAccessibility().GetCachedRole());
  auto* sidebar_widget = production_sidebar->GetWidget();
  ASSERT_NE(sidebar_widget, nullptr);
  const auto press = [sidebar_widget](ui::KeyboardCode key) {
    base::test::TestFuture<void> key_processed;
    return ui_controls::SendKeyPressNotifyWhenDone(
               sidebar_widget->GetNativeWindow(), key,
               /*control=*/false, /*shift=*/false, /*alt=*/false,
               /*command=*/false, key_processed.GetCallback()) &&
           key_processed.Wait();
  };
  resize_area->RequestFocus();
  ASSERT_NE(sidebar_widget->GetFocusManager(), nullptr);
  EXPECT_EQ(static_cast<::views::View*>(resize_area),
            sidebar_widget->GetFocusManager()->GetFocusedView());
  const int width_before_keyboard_resize = vertical_tabs->GetUncollapsedWidth();
  EXPECT_TRUE(press(ui::VKEY_RIGHT));
  ASSERT_TRUE(base::test::RunUntil([&]() {
    return vertical_tabs->GetUncollapsedWidth() >
           width_before_keyboard_resize;
  }));
  const int keyboard_resized_width = vertical_tabs->GetUncollapsedWidth();
  ASSERT_TRUE(press(ui::VKEY_LEFT));
  ASSERT_TRUE(base::test::RunUntil([&]() {
    return vertical_tabs->GetUncollapsedWidth() < keyboard_resized_width;
  }));
  const int keyboard_shrunk_width = vertical_tabs->GetUncollapsedWidth();
  ASSERT_TRUE(press(ui::VKEY_RIGHT));
  ASSERT_TRUE(base::test::RunUntil([&]() {
    return vertical_tabs->GetUncollapsedWidth() > keyboard_shrunk_width;
  }));
  EXPECT_EQ(keyboard_resized_width, vertical_tabs->GetUncollapsedWidth());

  const int width_before_collapse = vertical_tabs->GetUncollapsedWidth();
  vertical_tabs->RequestCollapse(true);
  ASSERT_TRUE(base::test::RunUntil(
      [&]() { return vertical_tabs->IsCollapsed(); }));
  EXPECT_TRUE(production_sidebar->compact_mode_for_testing());
  EXPECT_TRUE(
      production_sidebar->selector_for_testing()->compact_mode_for_testing());
  EXPECT_EQ(u"Space space-vertical-tabs", production_space_button->GetText());
  EXPECT_EQ(u"Space space-vertical-tabs",
            production_space_button->GetTooltipText());
  EXPECT_EQ(u"Space space-vertical-tabs",
            production_space_button->GetViewAccessibility().GetCachedName());
  EXPECT_EQ(u"Space navigation (collapsed)",
            production_sidebar->GetViewAccessibility().GetCachedName());
  vertical_tabs->RequestCollapse(false);
  ASSERT_TRUE(
      base::test::RunUntil([&]() { return !vertical_tabs->IsCollapsed(); }));
  EXPECT_FALSE(production_sidebar->compact_mode_for_testing());
  EXPECT_FALSE(
      production_sidebar->selector_for_testing()->compact_mode_for_testing());
  EXPECT_TRUE(production_space_button->GetTooltipText().empty());
  EXPECT_EQ(width_before_collapse, vertical_tabs->GetUncollapsedWidth());

  base::test::TestFuture<Profile*> horizontal_profile_future;
  profile_manager.EnsureProfile("space-horizontal-tabs",
                                horizontal_profile_future.GetCallback());
  Profile* horizontal_profile = horizontal_profile_future.Get();
  ASSERT_NE(horizontal_profile, nullptr);
  horizontal_profile->GetPrefs()->SetBoolean(prefs::kVerticalTabsEnabled,
                                             false);

  base::test::TestFuture<BrowserWindowInterface*> horizontal_window_future;
  browser_controller->CreateWindowForSpace(
      "space-horizontal-tabs", horizontal_profile,
      horizontal_window_future.GetCallback());
  BrowserWindowInterface* horizontal_window = horizontal_window_future.Get();
  ASSERT_NE(horizontal_window, nullptr);

  auto* horizontal_tabs =
      tabs::VerticalTabStripStateController::From(horizontal_window);
  ASSERT_NE(horizontal_tabs, nullptr);
  EXPECT_FALSE(horizontal_tabs->ShouldDisplayVerticalTabs());
  BrowserView* horizontal_browser_view =
      BrowserView::GetBrowserViewForBrowser(horizontal_window);
  ASSERT_NE(horizontal_browser_view, nullptr);
  EXPECT_FALSE(horizontal_browser_view->ShouldDrawVerticalTabStrip());

  // Keyboard navigation stays within the selector and survives a published
  // lease update. Enter then activates the chosen profile-bound window.
  auto* selector = production_sidebar->selector_for_testing();
  ASSERT_TRUE(base::test::RunUntil(
      [&]() { return selector->space_button_count_for_testing() == 2u; }));
  auto* horizontal_button =
      selector->space_button_for_testing("space-horizontal-tabs");
  ASSERT_NE(horizontal_button, nullptr);
  ASSERT_EQ(production_space_button,
            selector->space_button_for_testing("space-vertical-tabs"));
  vertical_window->GetWindow()->Show();
  ASSERT_TRUE(base::test::RunUntil(
      [&]() { return vertical_window->GetWindow()->IsActive(); }));
  const auto* vertical_contents =
      vertical_window->GetTabStripModel()->GetActiveWebContents();
  const auto* horizontal_contents =
      horizontal_window->GetTabStripModel()->GetActiveWebContents();
  EXPECT_EQ(sidebar_widget, selector->GetWidget());
  auto* widget = sidebar_widget;
  auto* focus_manager = widget->GetFocusManager();
  ASSERT_NE(focus_manager, nullptr);
  production_space_button->RequestFocus();
  EXPECT_EQ(production_space_button, focus_manager->GetFocusedView());

  auto second_contents = content::WebContents::Create(
      content::WebContents::CreateParams(vertical_profile));
  content::WebContents* second_contents_ptr = second_contents.get();
  vertical_window->GetTabStripModel()->AppendWebContents(
      std::move(second_contents), /*foreground=*/false);
  RunScheduledLayouts();
  const auto find_unselected_tab = [&](auto&& self,
                                       ::views::View* parent) -> ::views::View* {
    for (::views::View* child : parent->children()) {
      ui::AXNodeData data;
      child->GetViewAccessibility().GetAccessibleNodeData(&data);
      if (data.role == ax::mojom::Role::kTab &&
          data.HasBoolAttribute(ax::mojom::BoolAttribute::kSelected) &&
          !data.GetBoolAttribute(ax::mojom::BoolAttribute::kSelected)) {
        return child;
      }
      if (::views::View* nested = self(self, child)) {
        return nested;
      }
    }
    return nullptr;
  };
  auto* unselected_tab =
      find_unselected_tab(find_unselected_tab, region_view->GetTabStripView());
  ASSERT_NE(unselected_tab, nullptr);
  EXPECT_TRUE(unselected_tab->GetViewAccessibility().IsAccessibilityFocusable());
  EXPECT_EQ(::views::View::FocusBehavior::ALWAYS,
            unselected_tab->GetFocusBehavior());
  unselected_tab->RequestFocus();
  EXPECT_EQ(unselected_tab, focus_manager->GetFocusedView());
  EXPECT_TRUE(press(ui::VKEY_RETURN));
  ASSERT_TRUE(base::test::RunUntil([&]() {
    return vertical_window->GetTabStripModel()->GetActiveWebContents() ==
           second_contents_ptr;
  }));
  vertical_window->GetTabStripModel()->ActivateTabAt(0);
  ASSERT_EQ(vertical_contents,
            vertical_window->GetTabStripModel()->GetActiveWebContents());

  // The next keys navigate Space rows after the local tab activation above.
  production_space_button->RequestFocus();
  ASSERT_EQ(production_space_button, focus_manager->GetFocusedView());
  EXPECT_TRUE(press(ui::VKEY_HOME));
  EXPECT_EQ(horizontal_button, focus_manager->GetFocusedView());
  EXPECT_TRUE(press(ui::VKEY_DOWN));
  EXPECT_EQ(production_space_button, focus_manager->GetFocusedView());
  EXPECT_TRUE(press(ui::VKEY_UP));
  EXPECT_EQ(horizontal_button, focus_manager->GetFocusedView());
  EXPECT_TRUE(press(ui::VKEY_END));
  EXPECT_EQ(production_space_button, focus_manager->GetFocusedView());
  EXPECT_TRUE(press(ui::VKEY_UP));
  EXPECT_EQ(horizontal_button, focus_manager->GetFocusedView());

  horizontal_window->GetWindow()->Hide();
  ASSERT_FALSE(horizontal_window->GetWindow()->IsVisible());
  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            space_service->control_leases()->ApplyAuthoritativeLease({
                .space_id = "space-horizontal-tabs",
                .holder = SpaceControlLeaseRegistry::Holder::kAgent,
                .principal_id = "sidebar-test-agent",
                .epoch = 1,
                .expires_at = base::Time::Now() + base::Minutes(5),
                .runtime_generation = 1,
            }));
  ASSERT_TRUE(base::test::RunUntil([&]() {
    return horizontal_button->GetText() ==
           u"Space space-horizontal-tabs (agent control)";
  }));
  ASSERT_FALSE(horizontal_window->GetWindow()->IsVisible());
  EXPECT_EQ(horizontal_button,
            selector->space_button_for_testing("space-horizontal-tabs"));
  EXPECT_EQ(horizontal_button, focus_manager->GetFocusedView());
  EXPECT_EQ(u"Space space-horizontal-tabs (agent control)",
            horizontal_button->GetViewAccessibility().GetCachedName());
  EXPECT_TRUE(press(ui::VKEY_RETURN));
  ASSERT_TRUE(base::test::RunUntil([&]() {
    return horizontal_window->GetWindow()->IsVisible() &&
           horizontal_window->GetWindow()->IsActive();
  }));
  EXPECT_EQ(::cloud_chrome::views::SpaceControlIndicator::State::kAgentControl,
            production_sidebar->control_indicator_for_testing()->state());
  EXPECT_EQ(vertical_contents,
            vertical_window->GetTabStripModel()->GetActiveWebContents());
  EXPECT_EQ(horizontal_contents,
            horizontal_window->GetTabStripModel()->GetActiveWebContents());

  // Selecting a visible Space must still bring its existing window forward.
  vertical_window->GetWindow()->Show();
  ASSERT_TRUE(base::test::RunUntil([&] {
    return vertical_window->GetWindow()->IsActive() &&
           !horizontal_window->GetWindow()->IsActive() &&
           horizontal_window->GetWindow()->IsVisible();
  }));
  ASSERT_TRUE(base::test::RunUntil([&] {
    return production_sidebar->control_indicator_for_testing()->state() ==
           ::cloud_chrome::views::SpaceControlIndicator::State::
               kExpiredOrUnowned;
  }));
  horizontal_button->button_controller()->NotifyClick();
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return horizontal_window->GetWindow()->IsActive(); }));
  EXPECT_EQ(horizontal_window, space_service->registry()->GetBrowserWindow(
                                   "space-horizontal-tabs"));
  EXPECT_EQ(horizontal_contents,
            horizontal_window->GetTabStripModel()->GetActiveWebContents());

  CloseBrowserSynchronously(horizontal_window);
  CloseBrowserSynchronously(vertical_window);
  space_service->registry()->RemoveSpace("space-horizontal-tabs");
  space_service->registry()->RemoveSpace("space-vertical-tabs");
}

#if BUILDFLAG(IS_MAC)
IN_PROC_BROWSER_TEST_F(SpaceSidebarBrowserTest,
                       MacAgentInputGateIsScopedToPageAndSpaceWindows) {
  ui_controls::EnableUIControls();
  auto* service = g_browser_process->GetFeatures()->space_browser_service();
  ASSERT_NE(service, nullptr);
  SpaceProfileManager profile_manager(g_browser_process->profile_manager());

  base::test::TestFuture<Profile*> owner_profile_future;
  profile_manager.EnsureProfile("mac-input-owner",
                                owner_profile_future.GetCallback());
  Profile* owner_profile = owner_profile_future.Get();
  ASSERT_NE(owner_profile, nullptr);
  base::test::TestFuture<Profile*> independent_profile_future;
  profile_manager.EnsureProfile("mac-input-independent",
                                independent_profile_future.GetCallback());
  Profile* independent_profile = independent_profile_future.Get();
  ASSERT_NE(independent_profile, nullptr);

  base::test::TestFuture<BrowserWindowInterface*> owner_window_future;
  service->browser_controller()->CreateWindowForSpace(
      "mac-input-owner", owner_profile, owner_window_future.GetCallback());
  BrowserWindowInterface* owner_window = owner_window_future.Get();
  ASSERT_NE(owner_window, nullptr);
  ASSERT_NE(service->registry()->Find("mac-input-owner"), nullptr);
  ASSERT_NE(
      service->registry()->Find("mac-input-owner")->mac_input_event_handler,
      nullptr);
  EXPECT_TRUE(service->registry()
                  ->Find("mac-input-owner")
                  ->mac_input_event_handler->is_attached_for_testing());
  base::test::TestFuture<BrowserWindowInterface*> independent_window_future;
  service->browser_controller()->CreateWindowForSpace(
      "mac-input-independent", independent_profile,
      independent_window_future.GetCallback());
  BrowserWindowInterface* independent_window = independent_window_future.Get();
  ASSERT_NE(independent_window, nullptr);

  const base::Time expiry = base::Time::Now() + base::Minutes(5);
  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            service->control_leases()->ApplyAuthoritativeLease({
                .space_id = "mac-input-owner",
                .holder = SpaceControlLeaseRegistry::Holder::kAgent,
                .principal_id = "mac-input-agent",
                .epoch = 1,
                .expires_at = expiry,
                .runtime_generation = 1,
            }));
  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            service->control_leases()->ApplyAuthoritativeLease({
                .space_id = "mac-input-independent",
                .holder = SpaceControlLeaseRegistry::Holder::kHuman,
                .principal_id = "mac-input-human",
                .epoch = 1,
                .expires_at = expiry,
                .runtime_generation = 1,
            }));

  const GURL input_url(
      "data:text/html,<input id='field'><button id='page-click' "
      "style='position:fixed;inset:0;border:0' "
      "onclick='window.clickCount++'>page</button><script>window.clickCount=0"
      "</script>");
  const auto prepare_input = [&](BrowserWindowInterface* window) {
    content::WebContents* contents =
        window->GetTabStripModel()->GetActiveWebContents();
    EXPECT_NE(contents, nullptr);
    if (!contents) {
      return static_cast<content::WebContents*>(nullptr);
    }
    content::NavigationController::LoadURLParams params(input_url);
    contents->GetController().LoadURLWithParams(std::move(params));
    EXPECT_TRUE(content::WaitForLoadStop(contents));
    // Route native keyboard input to the page before selecting the DOM field.
    contents->Focus();
    EXPECT_TRUE(
        content::ExecJs(contents, "document.getElementById('field').focus()"));
    return contents;
  };

  owner_window->GetWindow()->Show();
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return owner_window->GetWindow()->IsActive(); }));
  content::WebContents* owner_contents = prepare_input(owner_window);
  ASSERT_NE(owner_contents, nullptr);
  ASSERT_TRUE(base::test::RunUntil([&] {
    auto* render_view = owner_contents->GetRenderWidgetHostView();
    return render_view && render_view->HasFocus();
  }));
  EXPECT_TRUE(content::EvalJs(owner_contents,
                              "document.hasFocus() && "
                              "document.activeElement.id === 'field'")
                  .ExtractBool());
  base::test::TestFuture<void> owner_key_sent;
  ASSERT_TRUE(ui_controls::SendKeyPressNotifyWhenDone(
      owner_window->GetWindow()->GetNativeWindow(), ui::VKEY_A,
      /*control=*/false, /*shift=*/false, /*alt=*/false, /*command=*/false,
      owner_key_sent.GetCallback()));
  ASSERT_TRUE(owner_key_sent.Wait());
  EXPECT_EQ("", content::EvalJs(owner_contents,
                                "document.getElementById('field').value")
                    .ExtractString());

  const auto send_page_click = [](BrowserWindowInterface* window,
                                  content::WebContents* contents) {
    const gfx::Point click_point = contents->GetContainerBounds().CenterPoint();
    base::test::TestFuture<void> moved;
    EXPECT_TRUE(ui_controls::SendMouseMoveNotifyWhenDone(
        click_point.x(), click_point.y(), moved.GetCallback(),
        window->GetWindow()->GetNativeWindow()));
    EXPECT_TRUE(moved.Wait());
    base::test::TestFuture<void> clicked;
    EXPECT_TRUE(ui_controls::SendMouseEventsNotifyWhenDone(
        ui_controls::LEFT, ui_controls::UP | ui_controls::DOWN,
        clicked.GetCallback(), ui_controls::kNoAccelerator,
        window->GetWindow()->GetNativeWindow()));
    EXPECT_TRUE(clicked.Wait());
  };
  send_page_click(owner_window, owner_contents);
  EXPECT_EQ(0,
            content::EvalJs(owner_contents, "window.clickCount").ExtractInt());

  BrowserView* owner_view = BrowserView::GetBrowserViewForBrowser(owner_window);
  ASSERT_NE(owner_view, nullptr);
  OmniboxView* omnibox = owner_view->GetLocationBarView()->GetOmniboxView();
  ASSERT_NE(omnibox, nullptr);
  omnibox->SetUserText(std::u16string());
  omnibox->SetFocus(/*is_user_initiated=*/true);
  ASSERT_TRUE(ui_controls::SendKeyPress(
      owner_window->GetWindow()->GetNativeWindow(), ui::VKEY_X,
      /*control=*/false, /*shift=*/false, /*alt=*/false, /*command=*/false));
  EXPECT_EQ(u"x", omnibox->GetText());

  VerticalTabStripRegionView* owner_region =
      owner_view->vertical_tab_strip_region_view_for_testing();
  ASSERT_NE(owner_region, nullptr);
  RunScheduledLayouts();
  ASSERT_TRUE(owner_region->GetVisible());
  ASSERT_TRUE(owner_region->IsDrawn());
  auto* owner_sidebar =
      static_cast<::cloud_chrome::views::SpaceSidebarHostView*>(
          owner_region->product_sidebar_view_for_testing());
  ASSERT_NE(owner_sidebar, nullptr);
  auto* independent_button =
      owner_sidebar->selector_for_testing()->space_button_for_testing(
          "mac-input-independent");
  ASSERT_NE(independent_button, nullptr);
  ASSERT_TRUE(independent_button->IsDrawn());
  const gfx::Point independent_button_center =
      independent_button->GetBoundsInScreen().CenterPoint();
  ASSERT_TRUE(ui_controls::SendMouseMove(
      independent_button_center.x(), independent_button_center.y(),
      owner_window->GetWindow()->GetNativeWindow()));
  ASSERT_TRUE(ui_controls::SendMouseClick(
      ui_controls::LEFT, owner_window->GetWindow()->GetNativeWindow()));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return independent_window->GetWindow()->IsActive(); }));

  BrowserWindowCreateParams child_params(*owner_profile,
                                         /*from_user_gesture=*/false);
  child_params.should_trigger_session_restore = false;
  base::test::TestFuture<BrowserWindowInterface*> child_future;
  CreateBrowserWindow(std::move(child_params), child_future.GetCallback());
  BrowserWindowInterface* child_window = child_future.Get();
  ASSERT_NE(child_window, nullptr);
  // SP-05: this same-profile window is a Space of its own. It gets its own id
  // and its own input handler; the owner Space's agent lease cannot gate it.
  std::optional<std::string> child_space_id;
  ASSERT_TRUE(base::test::RunUntil([&] {
    child_space_id =
        service->registry()->GetSpaceForBrowserWindow(child_window);
    return child_space_id &&
           *child_space_id != std::string("mac-input-owner") &&
           service->registry()->GetBrowserWindow(*child_space_id) ==
               child_window;
  }));
  const SpaceRegistry::Binding* owner_binding =
      service->registry()->Find("mac-input-owner");
  ASSERT_NE(owner_binding, nullptr);
  EXPECT_FALSE(owner_binding->child_windows.contains(child_window));
  const SpaceRegistry::Binding* child_binding =
      service->registry()->Find(*child_space_id);
  ASSERT_NE(child_binding, nullptr);
  ASSERT_NE(child_binding->mac_input_event_handler, nullptr);
  EXPECT_TRUE(
      child_binding->mac_input_event_handler->is_attached_for_testing());
  child_window->GetTabStripModel()->AppendWebContents(
      content::WebContents::Create(
          content::WebContents::CreateParams(owner_profile)),
      /*foreground=*/true);
  child_window->GetWindow()->Show();
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return child_window->GetWindow()->IsActive(); }));
  content::WebContents* child_contents = prepare_input(child_window);
  ASSERT_NE(child_contents, nullptr);
  ASSERT_TRUE(base::test::RunUntil([&] {
    auto* render_view = child_contents->GetRenderWidgetHostView();
    return render_view && render_view->HasFocus();
  }));
  EXPECT_TRUE(content::EvalJs(child_contents,
                              "document.hasFocus() && "
                              "document.activeElement.id === 'field'")
                  .ExtractBool());
  base::test::TestFuture<void> child_key_sent;
  ASSERT_TRUE(ui_controls::SendKeyPressNotifyWhenDone(
      child_window->GetWindow()->GetNativeWindow(), ui::VKEY_A,
      /*control=*/false, /*shift=*/false, /*alt=*/false, /*command=*/false,
      child_key_sent.GetCallback()));
  ASSERT_TRUE(child_key_sent.Wait());
  // SP-05: the owner Space's agent lease does not gate this window's Space, so
  // its page input is human input and reaches the page.
  EXPECT_EQ("a", content::EvalJs(child_contents,
                                 "document.getElementById('field').value")
                     .ExtractString());
  send_page_click(child_window, child_contents);
  EXPECT_EQ(1,
            content::EvalJs(child_contents, "window.clickCount").ExtractInt());

  independent_window->GetWindow()->Show();
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return independent_window->GetWindow()->IsActive(); }));
  content::WebContents* independent_contents =
      prepare_input(independent_window);
  ASSERT_NE(independent_contents, nullptr);
  ASSERT_TRUE(base::test::RunUntil([&] {
    auto* render_view = independent_contents->GetRenderWidgetHostView();
    return render_view && render_view->HasFocus();
  }));
  EXPECT_TRUE(content::EvalJs(independent_contents,
                              "document.hasFocus() && "
                              "document.activeElement.id === 'field'")
                  .ExtractBool());
  base::test::TestFuture<void> independent_key_sent;
  ASSERT_TRUE(ui_controls::SendKeyPressNotifyWhenDone(
      independent_window->GetWindow()->GetNativeWindow(), ui::VKEY_A,
      /*control=*/false, /*shift=*/false, /*alt=*/false, /*command=*/false,
      independent_key_sent.GetCallback()));
  ASSERT_TRUE(independent_key_sent.Wait());
  EXPECT_EQ("a", content::EvalJs(independent_contents,
                                 "document.getElementById('field').value")
                     .ExtractString());
  send_page_click(independent_window, independent_contents);
  EXPECT_EQ(
      1,
      content::EvalJs(independent_contents, "window.clickCount").ExtractInt());

  CloseBrowserSynchronously(child_window);
  CloseBrowserSynchronously(independent_window);
  CloseBrowserSynchronously(owner_window);
  service->registry()->RemoveSpace("mac-input-independent");
  service->registry()->RemoveSpace("mac-input-owner");
  ui_controls::ResetUIControlsIfEnabled();
}
#endif  // BUILDFLAG(IS_MAC)

// Disabled with the Space layout (Labs -> Cloud browsing): this covers the
// former Space selector rail, which the full-height sidebar and the Spaces
// overview replace. See space_layout_browsertest.cc for the new layout.
IN_PROC_BROWSER_TEST_F(SpaceSidebarBrowserTest,
                       DISABLED_SidebarCreatesAndReopensPersistentLocalSpace) {
  auto* service = g_browser_process->GetFeatures()->space_browser_service();
  ASSERT_NE(service, nullptr);
  const int original_tab_count = browser()->GetTabStripModel()->count();
  const base::FilePath original_profile_path =
      browser()->GetProfile()->GetPath();
  const auto* vertical_pref =
      browser()->GetProfile()->GetPrefs()->FindPreference(
          prefs::kVerticalTabsEnabled);
  ASSERT_NE(vertical_pref, nullptr);
  EXPECT_TRUE(browser()->GetProfile()->GetPrefs()->GetBoolean(
      prefs::kVerticalTabsEnabled));
  EXPECT_TRUE(vertical_pref->IsDefaultValue());
  auto* current_vertical_tabs =
      tabs::VerticalTabStripStateController::From(browser());
  ASSERT_NE(current_vertical_tabs, nullptr);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return current_vertical_tabs->ShouldDisplayVerticalTabs(); }));
  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser());
  ASSERT_NE(browser_view, nullptr);
  auto* region = browser_view->vertical_tab_strip_region_view_for_testing();
  ASSERT_NE(region, nullptr);
  RunScheduledLayouts();
  ASSERT_TRUE(region->GetVisible());
  ASSERT_TRUE(region->IsDrawn());
  auto* sidebar = static_cast<::cloud_chrome::views::SpaceSidebarHostView*>(
      region->product_sidebar_view_for_testing());
  ASSERT_NE(sidebar, nullptr);
  auto* selector = sidebar->selector_for_testing();
  ASSERT_NE(selector, nullptr);
  auto* create = selector->create_button_for_testing();
  ASSERT_NE(create, nullptr);
  ASSERT_TRUE(create->GetVisible());
  ASSERT_TRUE(create->IsDrawn());
  EXPECT_TRUE(create->GetViewAccessibility().IsAccessibilityFocusable());
  EXPECT_EQ(u"Create local Space",
            create->GetViewAccessibility().GetCachedName());

  const auto previous_spaces = service->registry()->GetSpaceIds();
  auto* widget = selector->GetWidget();
  ASSERT_NE(widget, nullptr);
  create->RequestFocus();
  ASSERT_EQ(create, widget->GetFocusManager()->GetFocusedView());
  ui_controls::EnableUIControls();
  base::ScopedClosureRunner reset_ui_controls(
      base::BindOnce(&ui_controls::ResetUIControlsIfEnabled));
  base::test::TestFuture<void> activated;
  ASSERT_TRUE(ui_controls::SendKeyPressNotifyWhenDone(
      widget->GetNativeWindow(), ui::VKEY_SPACE,
      /*control=*/false, /*shift=*/false, /*alt=*/false, /*command=*/false,
      activated.GetCallback()));
  ASSERT_TRUE(activated.Wait());
  ASSERT_TRUE(base::test::RunUntil([&] {
    for (const std::string& id : service->registry()->GetSpaceIds()) {
      if (id.starts_with("local-") &&
          std::find(previous_spaces.begin(), previous_spaces.end(), id) ==
              previous_spaces.end() &&
          service->registry()->GetBrowserWindow(id)) {
        return true;
      }
    }
    return false;
  }));

  std::string created_id;
  for (const std::string& id : service->registry()->GetSpaceIds()) {
    if (id.starts_with("local-") &&
        std::find(previous_spaces.begin(), previous_spaces.end(), id) ==
            previous_spaces.end()) {
      created_id = id;
      break;
    }
  }
  ASSERT_FALSE(created_id.empty());
  ASSERT_TRUE(base::test::RunUntil([&] {
    return selector->space_button_for_testing(created_id) != nullptr;
  }));
  auto* created_space_button = selector->space_button_for_testing(created_id);
  EXPECT_TRUE(
      created_space_button->GetViewAccessibility().GetCachedName().starts_with(
          u"Local Space "));
  BrowserWindowInterface* created =
      service->registry()->GetBrowserWindow(created_id);
  ASSERT_NE(created, nullptr);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return created->GetWindow()->IsVisible() &&
           created->GetWindow()->IsActive();
  }));
  Profile* created_profile = service->registry()->GetProfile(created_id);
  ASSERT_NE(created_profile, nullptr);
  EXPECT_FALSE(created_profile->IsOffTheRecord());
  EXPECT_NE(original_profile_path, created_profile->GetPath());
  ASSERT_NE(created->GetTabStripModel(), nullptr);
  EXPECT_NE(created->GetTabStripModel()->GetActiveWebContents(), nullptr);
  EXPECT_EQ(1, created->GetTabStripModel()->count());
  EXPECT_EQ(original_tab_count, browser()->GetTabStripModel()->count());

  CloseBrowserSynchronously(created);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return service->registry()->GetBrowserWindow(created_id) == nullptr;
  }));
  auto* reopen_button = selector->space_button_for_testing(created_id);
  ASSERT_NE(reopen_button, nullptr);
  reopen_button->button_controller()->NotifyClick();
  ASSERT_TRUE(base::test::RunUntil([&] {
    BrowserWindowInterface* reopened =
        service->registry()->GetBrowserWindow(created_id);
    return reopened && reopened->GetWindow()->IsVisible() &&
           reopened->GetWindow()->IsActive() &&
           reopened->GetTabStripModel()->GetActiveWebContents() &&
           reopened->GetTabStripModel()->count() == 1;
  }));

  const base::ListValue& catalog =
      g_browser_process->local_state()->GetList("cloud_chrome.local_spaces");
  EXPECT_TRUE(std::any_of(
      catalog.begin(), catalog.end(), [&](const base::Value& value) {
        const base::DictValue* entry = value.GetIfDict();
        const std::string* id = entry ? entry->FindString("id") : nullptr;
        return id && *id == created_id && entry->FindString("name") != nullptr;
      }));
  CloseBrowserSynchronously(service->registry()->GetBrowserWindow(created_id));
  service->RemoveLocalSpace(created_id);
}

// Disabled with the Space layout (Labs -> Cloud browsing): this covers the
// former Space selector rail, which the full-height sidebar and the Spaces
// overview replace. See space_layout_browsertest.cc for the new layout.
IN_PROC_BROWSER_TEST_F(SpaceSidebarBrowserTest,
                       DISABLED_CrossSpaceDropRequestsUrlReopenWithoutAdoptingTab) {
  auto* service = g_browser_process->GetFeatures()->space_browser_service();
  ASSERT_NE(service, nullptr);
  auto create_local_space = [&]() {
    const std::vector<std::string> existing_ids =
        service->registry()->GetSpaceIds();
    service->CreateLocalSpace();
    std::string created_id;
    const bool ready = base::test::RunUntil([&] {
      for (const std::string& id : service->registry()->GetSpaceIds()) {
        if (id.starts_with("local-") &&
            std::find(existing_ids.begin(), existing_ids.end(), id) ==
                existing_ids.end() &&
            service->registry()->GetBrowserWindow(id) &&
            service->registry()->GetProfile(id)) {
          created_id = id;
          return true;
        }
      }
      return false;
    });
    return ready ? created_id : std::string();
  };
  const std::string source_space_id = create_local_space();
  ASSERT_FALSE(source_space_id.empty());
  const std::string destination_space_id = create_local_space();
  ASSERT_FALSE(destination_space_id.empty());
  Profile* source_profile = service->registry()->GetProfile(source_space_id);
  ASSERT_NE(source_profile, nullptr);
  BrowserWindowInterface* source_window =
      service->registry()->GetBrowserWindow(source_space_id);
  ASSERT_NE(source_window, nullptr);
  BrowserWindowInterface* destination_window =
      service->registry()->GetBrowserWindow(destination_space_id);
  ASSERT_NE(destination_window, nullptr);

  source_window->GetWindow()->Show();
  destination_window->GetWindow()->Show();

  BrowserView* source_view =
      BrowserView::GetBrowserViewForBrowser(source_window);
  BrowserView* destination_view =
      BrowserView::GetBrowserViewForBrowser(destination_window);
  ASSERT_NE(source_view, nullptr);
  ASSERT_NE(destination_view, nullptr);
  auto* destination_region =
      destination_view->vertical_tab_strip_region_view_for_testing();
  ASSERT_NE(destination_region, nullptr);
  auto* destination_sidebar =
      static_cast<::cloud_chrome::views::SpaceSidebarHostView*>(
          destination_region->product_sidebar_view_for_testing());
  ASSERT_NE(destination_sidebar, nullptr);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return destination_sidebar->selector_for_testing()
               ->space_button_for_testing(destination_space_id) != nullptr;
  }));
  auto* destination_button =
      destination_sidebar->selector_for_testing()->space_button_for_testing(
          destination_space_id);
  ASSERT_NE(destination_button, nullptr);
  RunScheduledLayouts();
  const gfx::Point destination_point =
      destination_button->GetBoundsInScreen().CenterPoint();
  EXPECT_EQ(std::optional<std::string>(destination_space_id),
            destination_sidebar->SpaceIdAtPointInScreen(destination_point));
  EXPECT_EQ(std::optional<std::string>(source_space_id),
            service->GetLocalSpaceForWindow(source_window));

  content::WebContents* source_contents =
      source_window->GetTabStripModel()->GetActiveWebContents();
  ASSERT_NE(source_contents, nullptr);
  embedded_test_server()->AddDefaultHandlers(GetChromeTestDataDir());
  ASSERT_TRUE(embedded_test_server()->Start());
  const GURL source_url = embedded_test_server()->GetURL("/title1.html");
  ASSERT_TRUE(content::NavigateToURL(source_contents, source_url));
  ASSERT_EQ(source_url, source_contents->GetLastCommittedURL());

  {
    TabDragContext* source_context =
        source_view->tab_strip_view()->GetDragContext();
    ASSERT_NE(source_context, nullptr);
    ::views::View* source_slot =
        source_context->GetTabForContents(source_contents);
    ASSERT_NE(source_slot, nullptr);
    DragSessionData session;
    session.source_view_index_ = 0;
    session.tab_drag_data_.emplace_back(source_context, source_slot);
    // The real drag controller populates this when it detaches the tab view.
    // This focused target test supplies the drag session directly.
    session.tab_drag_data_.back().attached_view = source_slot;
    ASSERT_EQ(1, session.num_dragging_tabs());
    ASSERT_TRUE(session.dragging_groups.empty());
    TestSpaceTabDragController drag_controller(session, source_context);

    int drop_requests = 0;
    std::string requested_destination;
    GURL requested_url;
    destination_sidebar->SetCrossSpaceDropCallbackForTesting(
        base::BindRepeating(&RecordCrossSpaceDrop,
                            base::Unretained(&drop_requests),
                            base::Unretained(&requested_destination),
                            base::Unretained(&requested_url)));

    TabDragTarget* destination_target =
        destination_view->GetCrossSpaceTabDragTarget(destination_point);
    ASSERT_NE(destination_target, nullptr);
    EXPECT_EQ(source_context, destination_target->OnTabDragUpdated(
                                  drag_controller, destination_point));
    ASSERT_TRUE(destination_target->CanDropTab());
    destination_target->HandleTabDrop(drag_controller);
    EXPECT_EQ(1, drop_requests);
    EXPECT_EQ(destination_space_id, requested_destination);
    EXPECT_EQ(source_url, requested_url);
    EXPECT_EQ(source_contents,
              source_window->GetTabStripModel()->GetActiveWebContents());
    EXPECT_EQ(1, destination_window->GetTabStripModel()->count());

    auto* source_region =
        source_view->vertical_tab_strip_region_view_for_testing();
    ASSERT_NE(source_region, nullptr);
    auto* source_sidebar =
        static_cast<::cloud_chrome::views::SpaceSidebarHostView*>(
            source_region->product_sidebar_view_for_testing());
    ASSERT_NE(source_sidebar, nullptr);
    auto* source_button =
        source_sidebar->selector_for_testing()->space_button_for_testing(
            source_space_id);
    ASSERT_NE(source_button, nullptr);
    RunScheduledLayouts();
    auto* source_sidebar_destination_button =
        source_sidebar->selector_for_testing()->space_button_for_testing(
            destination_space_id);
    ASSERT_NE(source_sidebar_destination_button, nullptr);
    RunScheduledLayouts();
    source_sidebar->SetCrossSpaceDropCallbackForTesting(base::BindRepeating(
        &RecordCrossSpaceDrop, base::Unretained(&drop_requests),
        base::Unretained(&requested_destination),
        base::Unretained(&requested_url)));
    const gfx::Point source_tab_point =
        source_slot->GetBoundsInScreen().CenterPoint();
    const gfx::Point source_sidebar_destination_point =
        source_sidebar_destination_button->GetBoundsInScreen().CenterPoint();
    EXPECT_TRUE(source_view->IsPointInVisibleCrossSpaceSidebarBounds(
        source_sidebar_destination_point));
    const gfx::Point sidebar_gap_point(
        source_sidebar_destination_point.x(),
        (source_sidebar_destination_point.y() + source_tab_point.y()) / 2);
    EXPECT_TRUE(source_view->IsPointInVisibleCrossSpaceSidebarBounds(
        sidebar_gap_point));
    gfx::Rect source_sidebar_bounds = source_sidebar->GetVisibleBounds();
    ::views::View::ConvertRectToScreen(source_sidebar, &source_sidebar_bounds);
    EXPECT_FALSE(source_view->IsPointInVisibleCrossSpaceSidebarBounds(
        gfx::Point(source_sidebar_bounds.right() + 1,
                   sidebar_gap_point.y())));

    // Sample the real external margin between the product sidebar child and
    // Chromium's tab-strip child. The point must select the source sidebar
    // target, which keeps the tab attached without making the gap droppable.
    ::views::View* source_tab_strip = source_region->GetTabStripView();
    ASSERT_NE(source_tab_strip, nullptr);
    const gfx::Rect source_sidebar_layout_bounds =
        source_sidebar->GetBoundsInScreen();
    const gfx::Rect source_tab_strip_bounds =
        source_tab_strip->GetBoundsInScreen();
    const int corridor_left = std::max(source_sidebar_layout_bounds.x(),
                                       source_tab_strip_bounds.x());
    const int corridor_right = std::min(source_sidebar_layout_bounds.right(),
                                        source_tab_strip_bounds.right());
    ASSERT_LT(corridor_left, corridor_right);
    ASSERT_LT(source_sidebar_layout_bounds.bottom(),
              source_tab_strip_bounds.y());
    const int margin_x = corridor_left + (corridor_right - corridor_left) / 2;
    TabDragTarget* margin_target =
        source_view->GetCrossSpaceTabDragTargetForSidebar();
    ASSERT_NE(margin_target, nullptr);
    for (int y = source_sidebar_layout_bounds.bottom();
         y < source_tab_strip_bounds.y(); ++y) {
      const gfx::Point margin_point(margin_x, y);
      EXPECT_TRUE(source_view->IsPointInVisibleCrossSpaceSidebarBounds(
          margin_point));
      EXPECT_EQ(source_context,
                margin_target->OnTabDragUpdated(drag_controller, margin_point));
      EXPECT_FALSE(margin_target->CanDropTab());
      EXPECT_FALSE(margin_target->ShouldMoveAttachedTabs());
    }
    EXPECT_FALSE(source_view->IsPointInVisibleCrossSpaceSidebarBounds(
        gfx::Point(margin_x, source_tab_strip_bounds.y())));
    TabDragTarget* source_sidebar_target =
        source_view->GetCrossSpaceTabDragTarget(
            source_sidebar_destination_point);
    ASSERT_NE(source_sidebar_target, nullptr);
    EXPECT_EQ(source_context,
              source_sidebar_target->OnTabDragUpdated(
                  drag_controller, source_sidebar_destination_point));
    ASSERT_TRUE(source_sidebar_target->CanDropTab());
    source_sidebar_target->HandleTabDrop(drag_controller);
    EXPECT_EQ(2, drop_requests);
    EXPECT_EQ(destination_space_id, requested_destination);
    EXPECT_EQ(source_url, requested_url);
    EXPECT_EQ(source_contents,
              source_window->GetTabStripModel()->GetActiveWebContents());

    // A real drag crosses a gap between the tab chip and Space rows. The
    // sidebar target must keep the tab attached without making the gap
    // eligible for a cross-Space reopen.
    TabDragTarget* sidebar_gap_target =
        source_view->GetCrossSpaceTabDragTargetForSidebar();
    ASSERT_NE(sidebar_gap_target, nullptr);
    EXPECT_EQ(source_context,
              sidebar_gap_target->OnTabDragUpdated(drag_controller,
                                                    sidebar_gap_point));
    EXPECT_FALSE(sidebar_gap_target->CanDropTab());
    EXPECT_FALSE(sidebar_gap_target->ShouldMoveAttachedTabs());
    EXPECT_EQ(2, drop_requests);
    sidebar_gap_target->OnTabDragExited(gfx::Point(
        source_sidebar_bounds.right() + 1, sidebar_gap_point.y()));
    EXPECT_TRUE(sidebar_gap_target->ShouldMoveAttachedTabs());

    const gfx::Point source_point =
        source_button->GetBoundsInScreen().CenterPoint();
    TabDragTarget* same_space_target =
        source_view->GetCrossSpaceTabDragTarget(source_point);
    ASSERT_NE(same_space_target, nullptr);
    EXPECT_EQ(source_context,
              same_space_target->OnTabDragUpdated(drag_controller,
                                                    source_point));
    EXPECT_FALSE(same_space_target->CanDropTab());
    EXPECT_FALSE(same_space_target->ShouldMoveAttachedTabs());
    EXPECT_EQ(2, drop_requests);
    EXPECT_EQ(source_url, source_contents->GetLastCommittedURL());
  }

  CloseBrowserSynchronously(destination_window);
  CloseBrowserSynchronously(source_window);
  service->RemoveLocalSpace(destination_space_id);
  service->RemoveLocalSpace(source_space_id);
}

}  // namespace cloud_chrome::spaces
