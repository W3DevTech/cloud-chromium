// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Browser tests for the Cloud Chromium Space layout (Labs -> Cloud browsing):
// the full-height sidebar, the collapsed state, the toolbar Spaces button and
// overview, cross-profile Space switching, new Spaces, Alt+S quick switch, and
// the first-run landing page.
//
// Set CC_SPACE_TEST_PAUSE_MS to hold each visible step on screen so a screen
// recorder (for example ffmpeg x11grab under Xvfb) can capture it.

#include <algorithm>
#include <set>
#include <string>
#include <vector>

#include "base/command_line.h"
#include "base/environment.h"
#include "base/functional/bind.h"
#include "base/files/file_path.h"
#include "base/i18n/rtl.h"
#include "base/memory/weak_ptr.h"
#include "base/run_loop.h"
#include "base/strings/string_number_conversions.h"
#include "base/task/single_thread_task_runner.h"
#include "base/test/icu_test_util.h"
#include "base/test/run_until.h"
#include "base/test/test_future.h"
#include "base/threading/thread_restrictions.h"
#include "base/time/time.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/app/vector_icons/vector_icons.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/cloud_browsing.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"
#include "chrome/browser/cloud_chrome/spaces/space_input_gate.h"
#include "chrome/browser/cloud_chrome/spaces/space_registry.h"
#include "chrome/browser/cloud_chrome/spaces/space_window_switcher.h"
#include "chrome/browser/cloud_chrome/status/cloud_status_provider.h"
#include "chrome/browser/first_run/first_run.h"
#include "chrome/browser/global_features.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/profiles/profile_test_util.h"
#include "chrome/browser/ui/actions/chrome_action_id.h"
#include "chrome/browser/ui/browser.h"
#include "chrome/browser/ui/browser_actions.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_live_tab_context.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/create_browser_window.h"
#include "chrome/browser/ui/startup/startup_browser_creator.h"
#include "chrome/browser/ui/startup/startup_browser_creator_impl.h"
#include "chrome/browser/ui/startup/startup_types.h"
#include "chrome/browser/ui/tabs/split_tab_metrics.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_model.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/tabs/vertical_tab_strip_state_controller.h"
#include "chrome/browser/ui/views/cloud_chrome/space_overview_view.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/views/frame/multi_contents_view.h"
#include "chrome/browser/ui/views/frame/vertical_tab_strip_region_view.h"
#include "chrome/browser/ui/views/tabs/common/pinned_tab_container_view.h"
#include "chrome/browser/ui/views/tabs/common/tab_collection_animating_layout_manager.h"
#include "chrome/browser/ui/views/tabs/common/tab_strip_view.h"
#include "chrome/browser/ui/views/tabs/common/tab_view.h"
#include "chrome/browser/ui/views/tabs/shared/tab_strip_combo_button.h"
#include "chrome/browser/ui/views/tabs/vertical/vertical_tab_strip_top_container.h"
#include "chrome/browser/ui/views/tabs/dragging/drag_session_data.h"
#include "chrome/browser/ui/views/tabs/dragging/tab_drag_context.h"
#include "chrome/browser/ui/views/tabs/dragging/tab_drag_target.h"
#include "chrome/browser/ui/views/tabs/tab_slot_view.h"
#include "chrome/browser/ui/views/toolbar/toolbar_button.h"
#include "chrome/browser/ui/view_ids.h"
#include "chrome/browser/ui/views/toolbar/toolbar_view.h"
#include "chrome/common/chrome_switches.h"
#include "chrome/common/pref_names.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "chrome/test/base/ui_test_utils.h"
#include "components/prefs/pref_service.h"
#include "components/sessions/core/session_types.h"
#include "components/split_tabs/split_tab_visual_data.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "content/public/test/test_navigation_observer.h"
#include "content/public/test/url_loader_interceptor.h"
#include "net/base/net_errors.h"
#include "net/test/embedded_test_server/controllable_http_response.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/skia/include/core/SkPath.h"
#include "third_party/skia/include/core/SkRRect.h"
#include "ui/actions/actions.h"
#include "ui/base/accelerators/accelerator.h"
#include "ui/base/base_window.h"
#include "ui/base/models/image_model.h"
#include "ui/base/page_transition_types.h"
#include "ui/compositor/compositor.h"
#include "ui/compositor/layer.h"
#include "ui/events/event.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/views/controls/textfield/textfield.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/gfx/geometry/size.h"
#include "ui/views/controls/button/button.h"
#include "ui/views/controls/button/label_button.h"
#include "ui/views/controls/scroll_view.h"
#include "ui/views/layout/proposed_layout.h"
#include "ui/views/view_utils.h"
#include "url/gurl.h"

namespace cloud_chrome::spaces {

namespace {

using ::cloud_chrome::views::SpaceOverviewView;

// Holds the current state on screen for CC_SPACE_TEST_PAUSE_MS milliseconds
// so recordings show each step. A no-op by default.
void PauseForRecording() {
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  std::optional<std::string> value = env->GetVar("CC_SPACE_TEST_PAUSE_MS");
  int ms = 0;
  if (!value || !base::StringToInt(*value, &ms) || ms <= 0) {
    return;
  }
  base::RunLoop loop;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, loop.QuitClosure(), base::Milliseconds(ms));
  loop.Run();
}

void FindTabViews(::views::View* root, std::vector<TabView*>& tabs) {
  if (auto* tab = ::views::AsViewClass<TabView>(root)) {
    tabs.push_back(tab);
    return;
  }
  for (::views::View* child : root->children()) {
    FindTabViews(child, tabs);
  }
}

PinnedTabContainerView* FindPinnedContainer(::views::View* root) {
  if (auto* container = ::views::AsViewClass<PinnedTabContainerView>(root)) {
    return container;
  }
  for (::views::View* child : root->children()) {
    if (PinnedTabContainerView* found = FindPinnedContainer(child)) {
      return found;
    }
  }
  return nullptr;
}

// Must stay in sync with kSpaceContentCardInset / kSpaceContentCardCornerRadius
// in browser_view_tabbed_layout_impl.cc.
constexpr int kSpaceContentCardInset = 8;
constexpr float kSpaceContentCardCornerRadius = 10.0f;

// Collapses the Space sidebar with the platform shortcut and waits for the
// animation to finish.
void CollapseSpaceSidebar(BrowserView* view) {
  tabs::VerticalTabStripStateController* controller =
      tabs::VerticalTabStripStateController::From(view->browser());
  ASSERT_TRUE(controller);
#if !BUILDFLAG(IS_MAC)
  EXPECT_TRUE(view->HandleSpaceLayoutAccelerator(
      ui::Accelerator(ui::VKEY_B, ui::EF_CONTROL_DOWN | ui::EF_ALT_DOWN)));
#else
  controller->RequestCollapse(true);
#endif
  ASSERT_TRUE(base::test::RunUntil([&] {
    return controller->IsCollapsed() &&
           view->vertical_tab_strip_region_view_for_testing()->width() == 0;
  }));
}

// SP-04: a stand-in drag controller for invoking the overview's tile drop
// target directly (the real controller also detaches and attaches views; this
// only supplies the drag session, the attached context and a model-level
// detach).
class TestSpaceTabDragController final : public TabDragTarget::DragController {
 public:
  TestSpaceTabDragController(DragSessionData& session,
                             TabDragContext* attached_context)
      : session_(session), attached_context_(attached_context) {}
  ~TestSpaceTabDragController() override = default;

  std::unique_ptr<tabs::TabModel> DetachTabAtForInsertion(int drag_idx) override {
    DragSessionData& session = *session_;
    if (drag_idx < 0 ||
        drag_idx >= static_cast<int>(session.tab_drag_data_.size())) {
      return nullptr;
    }
    TabStripModel* model = attached_context_->GetTabStripModel();
    const int index = model->GetIndexOfWebContents(
        session.tab_drag_data_[drag_idx].contents);
    if (index == TabStripModel::kNoTab) {
      return nullptr;
    }
    // As the real controller does: drop the reference to the slot view before
    // the model detaches (and destroys) it.
    session.tab_drag_data_[drag_idx].attached_view = nullptr;
    return model->DetachTabAtForInsertion(index);
  }
  const DragSessionData& GetSessionData() const override { return *session_; }
  const TabDragContext* GetAttachedContext() const override {
    return attached_context_.get();
  }

 private:
  raw_ref<DragSessionData> session_;
  raw_ptr<TabDragContext> attached_context_;
};

// The center of the tile at `index` in screen coordinates.
gfx::Point TileCenterInScreen(SpaceOverviewView* overview, size_t index) {
  ::views::View* tile = overview->tile_view_for_testing(index);
  EXPECT_NE(tile, nullptr);
  return tile->GetBoundsInScreen().CenterPoint();
}

// A one-tab drag session over `contents`, as the real controller builds it
// when a tab is picked up from the tab strip view.
DragSessionData MakeSingleTabDragSession(BrowserWindowInterface* window,
                                         content::WebContents* contents) {
  TabDragContext* context =
      BrowserView::GetBrowserViewForBrowser(window)
          ->tab_strip_view()
          ->GetDragContext();
  EXPECT_NE(context, nullptr);
  ::views::View* slot = context->GetTabForContents(contents);
  EXPECT_NE(slot, nullptr);
  DragSessionData session;
  session.source_view_index_ = 0;
  session.tab_drag_data_.emplace_back(context, slot);
  // The real drag controller populates this when it detaches the tab view;
  // this test helper supplies the drag session directly.
  session.tab_drag_data_.back().attached_view = slot;
  EXPECT_EQ(1, session.num_dragging_tabs());
  return session;
}

// Runs queued tasks (the transfer's posted settle/erase) so a close that must
// not happen has had every chance to happen.
void PumpTasks() {
  for (int i = 0; i < 3; ++i) {
    base::RunLoop loop;
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, loop.QuitClosure());
    loop.Run();
  }
}

// Drives `controller`'s drag session onto the overview tile at `tile_index` and
// drops it. Returns whether the tile accepted the drop.
bool DropOnOverviewTile(SpaceOverviewView* overview,
                        TabDragTarget::DragController& controller,
                        size_t tile_index) {
  const gfx::Point point = TileCenterInScreen(overview, tile_index);
  TabDragTarget* target = overview->GetTabDragTarget(point);
  if (!target || target->OnTabDragUpdated(controller, point) !=
                     controller.GetAttachedContext() ||
      !target->CanDropTab()) {
    return false;
  }
  target->HandleTabDrop(controller);
  return true;
}

// Loads `url` into `contents` through `response`'s (first) controlled request,
// so that the caller can hold a later request for the same path in flight.
void LoadSourceThroughControlledResponse(
    content::WebContents* contents,
    net::test_server::ControllableHttpResponse* response,
    const GURL& url) {
  content::TestNavigationObserver observer(contents);
  contents->GetController().LoadURL(url, content::Referrer(),
                                    ui::PAGE_TRANSITION_TYPED, std::string());
  response->WaitForRequest();
  response->Send(net::HTTP_OK, "text/html", "<html><body>source</body></html>");
  response->Done();
  observer.Wait();
}

}  // namespace

// Spaces are on by default: with no switch and the preferences untouched, a
// normal window uses the Space layout, and Labs (cloud browsing) stays off.
class SpaceLayoutDefaultBrowserTest : public InProcessBrowserTest {
 protected:
  void SetUpCommandLine(base::CommandLine* command_line) override {
    InProcessBrowserTest::SetUpCommandLine(command_line);
    command_line->AppendSwitch(switches::kSpacesFollowPrefForTesting);
  }
};

IN_PROC_BROWSER_TEST_F(SpaceLayoutDefaultBrowserTest, SpacesAreOnByDefault) {
  Profile* profile = browser()->GetProfile();
  EXPECT_TRUE(profile->GetPrefs()->GetBoolean(prefs::kCloudChromeSpacesEnabled));
  EXPECT_FALSE(
      profile->GetPrefs()->GetBoolean(prefs::kCloudChromeBrowsingEnabled));
  EXPECT_TRUE(IsSpaceLayoutEnabled(profile));
  EXPECT_FALSE(IsCloudBrowsingEnabled(profile));

  BrowserView* view = BrowserView::GetBrowserViewForBrowser(browser());
  EXPECT_TRUE(view->IsSpaceLayout());
  EXPECT_TRUE(view->toolbar()->spaces_button_for_testing());
}

// Each Space has its own profile, so CloudChromium starts in the last-used
// profile instead of showing "Who's using CloudChromium?" on every launch.
IN_PROC_BROWSER_TEST_F(SpaceLayoutDefaultBrowserTest,
                       ProfilePickerIsNotShownAtStartupByDefault) {
  EXPECT_FALSE(g_browser_process->local_state()->GetBoolean(
      prefs::kBrowserShowProfilePickerOnStartup));
}

// The Space sidebar's collapse button uses the sidebar icon, like the
// toolbar's "Show sidebar" button, not Chromium's menu icon.
IN_PROC_BROWSER_TEST_F(SpaceLayoutDefaultBrowserTest,
                       CollapseButtonUsesSidebarIcon) {
  actions::ActionItem* collapse = actions::ActionManager::Get().FindAction(
      kActionToggleCollapseVertical,
      BrowserActions::From(browser())->root_action_item());
  ASSERT_TRUE(collapse);
  const ui::ImageModel image = collapse->GetImage();
  ASSERT_TRUE(image.IsVectorIcon());
  EXPECT_EQ(&kDockToLeftIcon, image.GetVectorIcon().vector_icon());
}

// Turning the Spaces preference off applies to windows created afterwards:
// the open window keeps its layout until it is closed, as with a relaunch.
IN_PROC_BROWSER_TEST_F(SpaceLayoutDefaultBrowserTest,
                       SpacesPrefOffGivesNewWindowsTheStockLayout) {
  Profile* profile = browser()->GetProfile();
  ASSERT_TRUE(BrowserView::GetBrowserViewForBrowser(browser())->IsSpaceLayout());
  profile->GetPrefs()->SetBoolean(prefs::kCloudChromeSpacesEnabled, false);
  EXPECT_FALSE(IsSpaceLayoutEnabled(profile));

  BrowserWindowInterface* stock = CreateBrowser(profile);
  ASSERT_TRUE(stock);
  EXPECT_FALSE(BrowserView::GetBrowserViewForBrowser(stock)->IsSpaceLayout());
  EXPECT_TRUE(BrowserView::GetBrowserViewForBrowser(browser())->IsSpaceLayout());
}

// Spaces off (--disable-spaces): the stock window. No forced vertical tabs, no
// Space buttons.
class SpaceLayoutSpacesOffBrowserTest : public InProcessBrowserTest {
 protected:
  void SetUpCommandLine(base::CommandLine* command_line) override {
    InProcessBrowserTest::SetUpCommandLine(command_line);
    command_line->AppendSwitch(switches::kDisableSpaces);
  }
};

// SP-03 (spaces layout spec §5): without the Space layout, Ctrl+Shift+W keeps
// the stock behaviour: the window closes directly, no confirmation dialog.
IN_PROC_BROWSER_TEST_F(SpaceLayoutSpacesOffBrowserTest,
                       CloseWindowIsStockWithoutConfirmation) {
  BrowserWindowInterface* window = browser();
  base::WeakPtr<BrowserWindowInterface> weak_window = window->GetWeakPtr();
  ASSERT_TRUE(AddTabAtIndex(1, GURL("about:blank"), ui::PAGE_TRANSITION_TYPED));
  ASSERT_EQ(2, window->GetTabStripModel()->count());
  chrome::ExecuteCommand(window, IDC_CLOSE_WINDOW);
  ui_test_utils::WaitForBrowserToClose(window);
  EXPECT_FALSE(weak_window);
}

IN_PROC_BROWSER_TEST_F(SpaceLayoutSpacesOffBrowserTest, WindowIsStock) {
  BrowserView* view = BrowserView::GetBrowserViewForBrowser(browser());
  PauseForRecording();
  EXPECT_FALSE(view->IsSpaceLayout());
  auto* controller = tabs::VerticalTabStripStateController::From(browser());
  ASSERT_TRUE(controller);
  EXPECT_FALSE(controller->IsSpaceLayout());
  EXPECT_FALSE(controller->ShouldDisplayVerticalTabs());
  EXPECT_FALSE(view->toolbar()->spaces_button_for_testing());
  EXPECT_FALSE(view->toolbar()->space_sidebar_toggle_for_testing());

  // The Space shortcuts are not registered: Alt+S is left alone.
  EXPECT_FALSE(view->HandleSpaceLayoutAccelerator(
      ui::Accelerator(ui::VKEY_S, ui::EF_ALT_DOWN)));
  EXPECT_FALSE(view->IsSpacesOverviewOpen());

  // The stock vertical tab strip has no Space look or header button.
  controller->SetVerticalTabsEnabled(true);
  ASSERT_TRUE(AddTabAtIndex(1, GURL("about:blank"), ui::PAGE_TRANSITION_TYPED));
  VerticalTabStripRegionView* sidebar =
      view->vertical_tab_strip_region_view_for_testing();
  std::vector<TabView*> tabs;
  ASSERT_TRUE(base::test::RunUntil([&] {
    view->GetWidget()->LayoutRootViewIfNecessary();
    tabs.clear();
    FindTabViews(sidebar, tabs);
    return tabs.size() == 2u && tabs[1]->height() == 30;
  }));
  EXPECT_FALSE(sidebar->cloud_status_button_for_testing());
}

// Spaces off: no contents card, and the leading-edge peek strip does not exist.
IN_PROC_BROWSER_TEST_F(SpaceLayoutSpacesOffBrowserTest, ContentsAreStock) {
  BrowserView* view = BrowserView::GetBrowserViewForBrowser(browser());
  MultiContentsView* contents = view->multi_contents_view();
  view->GetWidget()->LayoutRootViewIfNecessary();
  EXPECT_TRUE(contents->GetBackgroundRadii().IsEmpty());
  EXPECT_EQ(view->width(), contents->bounds().right());
  EXPECT_EQ(view->height(), contents->bounds().bottom());
  EXPECT_EQ(0, contents->bounds().x());
  EXPECT_FALSE(view->space_sidebar_peek_strip_for_testing());
}

// Spaces off: the new tab command keeps the upstream placement (appended after
// the last tab).
IN_PROC_BROWSER_TEST_F(SpaceLayoutSpacesOffBrowserTest, NewTabKeepsStockPlacement) {
  TabStripModel* model = browser()->tab_strip_model();
  ASSERT_TRUE(
      AddTabAtIndex(0, GURL("about:blank"), ui::PAGE_TRANSITION_TYPED));
  model->SetTabPinned(0, true);
  chrome::NewTab(browser(), NewTabTypes::kNewTabCommand);
  EXPECT_EQ(model->count() - 1, model->active_index());
}

class SpaceLayoutBrowserTest : public InProcessBrowserTest {
 protected:
  void SetUpCommandLine(base::CommandLine* command_line) override {
    InProcessBrowserTest::SetUpCommandLine(command_line);
    command_line->AppendSwitch(switches::kEnableCloudBrowsing);
  }

  SpaceWindowSwitcher* switcher() {
    return g_browser_process->GetFeatures()
        ->space_browser_service()
        ->window_switcher();
  }

  BrowserView* view_for(BrowserWindowInterface* window) {
    return BrowserView::GetBrowserViewForBrowser(window);
  }

  // Creates a Space in `profile` and waits until it is the visible Space.
  BrowserWindowInterface* CreateSpace(Profile* profile) {
    base::test::TestFuture<BrowserWindowInterface*> created;
    switcher()->CreateSpace(profile, created.GetCallback());
    BrowserWindowInterface* window = created.Get();
    EXPECT_TRUE(window);
    EXPECT_TRUE(base::test::RunUntil(
        [&] { return switcher()->visible_space() == window; }));
    return window;
  }

  // Creates a persisted local Space, waits for its window and returns the id.
  std::string CreateLocalSpaceWindow() {
    SpaceBrowserService* service =
        g_browser_process->GetFeatures()->space_browser_service();
    const std::vector<std::string> before = service->registry()->GetSpaceIds();
    service->CreateLocalSpace();
    std::string created_id;
    EXPECT_TRUE(base::test::RunUntil([&] {
      for (const std::string& id : service->registry()->GetSpaceIds()) {
        if (id.starts_with("local-") &&
            std::ranges::find(before, id) == before.end() &&
            service->registry()->GetBrowserWindow(id)) {
          created_id = id;
          return true;
        }
      }
      return false;
    }));
    return created_id;
  }

  SpaceOverviewView* OpenOverview(BrowserWindowInterface* window) {
    BrowserView* view = view_for(window);
    view->ToggleSpacesOverview();
    EXPECT_TRUE(base::test::RunUntil([&] {
      SpaceOverviewView* overview = view->spaces_overview_for_testing();
      return overview && overview->GetVisible() &&
             !overview->is_animating_for_testing();
    }));
    return view->spaces_overview_for_testing();
  }

  void WaitForOverviewClosed(BrowserWindowInterface* window) {
    BrowserView* view = view_for(window);
    EXPECT_TRUE(
        base::test::RunUntil([&] { return !view->IsSpacesOverviewOpen(); }));
  }

  // Exactly one Space window is on screen.
  int VisibleSpaceCount() {
    int visible = 0;
    for (BrowserWindowInterface* space : switcher()->GetSpaces()) {
      if (space->GetWindow()->IsVisible()) {
        ++visible;
      }
    }
    return visible;
  }

  // The shared tail of the cross-profile drop tests: makes `a` the visible
  // Space, opens its overview, and drops the dragged `contents` on the tile of
  // the Space `b`. Returns `b`'s tab strip.
  TabStripModel* DropTransferredTab(BrowserWindowInterface* a,
                                    BrowserWindowInterface* b,
                                    content::WebContents* contents,
                                    size_t destination_tile_index) {
    switcher()->SwitchTo(a);
    EXPECT_TRUE(
        base::test::RunUntil([&] { return switcher()->visible_space() == a; }));
    SpaceOverviewView* overview = OpenOverview(a);
    EXPECT_TRUE(overview);
    view_for(a)->GetWidget()->LayoutRootViewIfNecessary();
    EXPECT_EQ(b, overview->GetTileWindowAtPointInScreen(
                     TileCenterInScreen(overview, destination_tile_index)));
    DragSessionData session = MakeSingleTabDragSession(a, contents);
    TestSpaceTabDragController drag(
        session, view_for(a)->tab_strip_view()->GetDragContext());
    EXPECT_TRUE(DropOnOverviewTile(overview, drag, destination_tile_index));
    return b->GetTabStripModel();
  }

  // A fresh second profile, so each cross-profile test gets its own Space.
  Profile* CreateSecondProfile() {
    ProfileManager* profile_manager = g_browser_process->profile_manager();
    base::FilePath path = profile_manager->GenerateNextProfileDirectoryPath();
    return &profiles::testing::CreateProfileSync(profile_manager, path);
  }

  // Adds a second tab to `window` and navigates it to `url`.
  content::WebContents* AddNavigatedTab(BrowserWindowInterface* window,
                                        const GURL& url) {
    EXPECT_TRUE(AddTabAtIndexToBrowser(window, 1, GURL("about:blank"),
                                       ui::PAGE_TRANSITION_TYPED));
    content::WebContents* contents =
        window->GetTabStripModel()->GetWebContentsAt(1);
    EXPECT_TRUE(content::NavigateToURL(contents, url));
    return contents;
  }
};

IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest, ExpandedSidebarAndToolbar) {
  BrowserView* view = view_for(browser());
  PauseForRecording();
  ASSERT_TRUE(view->IsSpaceLayout());
  auto* controller = tabs::VerticalTabStripStateController::From(browser());
  EXPECT_TRUE(controller->IsSpaceLayout());
  EXPECT_TRUE(controller->ShouldDisplayVerticalTabs());
  EXPECT_FALSE(controller->IsCollapsed());

  // The sidebar is full height: it starts at the top of the window, beside the
  // toolbar rather than below it.
  VerticalTabStripRegionView* sidebar = view->vertical_tab_strip_region_view_for_testing();
  ASSERT_TRUE(sidebar);
  EXPECT_TRUE(sidebar->space_layout());
  EXPECT_GT(sidebar->width(), 0);
  const gfx::Rect toolbar_bounds =
      ::views::View::ConvertRectToTarget(view->toolbar()->parent(), view,
                                         view->toolbar()->bounds());
  EXPECT_LE(sidebar->y(), toolbar_bounds.y());
  EXPECT_GE(toolbar_bounds.x(), sidebar->bounds().right() - 1);

  // The toolbar keeps the app menu and ends with the round Spaces button.
  ToolbarButton* spaces = view->toolbar()->spaces_button_for_testing();
  ASSERT_TRUE(spaces);
  EXPECT_TRUE(spaces->GetVisible());
  for (::views::View* child : view->toolbar()->children()) {
    if (child != spaces && child->GetVisible()) {
      EXPECT_LE(child->bounds().right(), spaces->x()) << child->GetClassName();
    }
  }
  ::views::View* app_menu = view->toolbar()->GetViewByID(VIEW_ID_APP_MENU);
  ASSERT_TRUE(app_menu);
  EXPECT_LT(app_menu->x(), spaces->x());

  // The sidebar toggle in the toolbar only shows while collapsed.
  ToolbarButton* toggle = view->toolbar()->space_sidebar_toggle_for_testing();
  ASSERT_TRUE(toggle);
  EXPECT_FALSE(toggle->GetVisible());
}

IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest,
                       CollapseHidesSidebarAndShowsToolbarToggle) {
  BrowserView* view = view_for(browser());
  auto* controller = tabs::VerticalTabStripStateController::From(browser());
  ToolbarButton* toggle = view->toolbar()->space_sidebar_toggle_for_testing();
  ASSERT_TRUE(toggle);

#if !BUILDFLAG(IS_MAC)
  // Ctrl+Alt+B collapses.
  EXPECT_TRUE(view->HandleSpaceLayoutAccelerator(
      ui::Accelerator(ui::VKEY_B, ui::EF_CONTROL_DOWN | ui::EF_ALT_DOWN)));
#else
  controller->RequestCollapse(true);
#endif
  ASSERT_TRUE(base::test::RunUntil([&] {
    return controller->IsCollapsed() &&
           view->vertical_tab_strip_region_view_for_testing()->width() == 0;
  }));
  // No icon rail: nothing of the sidebar remains visible or clickable.
  VerticalTabStripRegionView* sidebar =
      view->vertical_tab_strip_region_view_for_testing();
  EXPECT_EQ(0, sidebar->GetCollapsedWidth());
  ASSERT_TRUE(sidebar->layer());
  EXPECT_TRUE(sidebar->layer()->GetMasksToBounds());
  EXPECT_FALSE(sidebar->GetCanProcessEventsWithinSubtree());
  EXPECT_TRUE(toggle->GetVisible());
  view->toolbar()->DeprecatedLayoutImmediately();
  EXPECT_LT(toggle->x(), view->toolbar()->width() / 4);
  PauseForRecording();

  // The toolbar toggle brings the sidebar back.
  toggle->button_controller()->NotifyClick();
  ASSERT_TRUE(base::test::RunUntil([&] {
    return !controller->IsCollapsed() &&
           view->vertical_tab_strip_region_view_for_testing()->width() > 0;
  }));
  EXPECT_FALSE(toggle->GetVisible());
  PauseForRecording();
}

IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest, ContentsAreARoundedCard) {
  BrowserView* view = view_for(browser());
  MultiContentsView* contents = view->multi_contents_view();
  VerticalTabStripRegionView* sidebar =
      view->vertical_tab_strip_region_view_for_testing();
  PauseForRecording();

  // Expanded: the web contents are a rounded card flush against the sidebar,
  // inset from the trailing and bottom window edges, on the toolbar colour
  // behind them.
  EXPECT_EQ(gfx::RoundedCornersF(kSpaceContentCardCornerRadius),
            contents->GetBackgroundRadii());
  EXPECT_EQ(view->width() - kSpaceContentCardInset, contents->bounds().right());
  EXPECT_EQ(view->height() - kSpaceContentCardInset,
            contents->bounds().bottom());
  EXPECT_GE(contents->bounds().x(), sidebar->bounds().right() - 1);
  EXPECT_GT(contents->bounds().height(), 0);

  // Collapsed: the leading edge is inset too; the sidebar takes no width.
  CollapseSpaceSidebar(view);
  view->GetWidget()->LayoutRootViewIfNecessary();
  EXPECT_EQ(gfx::RoundedCornersF(kSpaceContentCardCornerRadius),
            contents->GetBackgroundRadii());
  EXPECT_EQ(kSpaceContentCardInset, contents->bounds().x());
  EXPECT_EQ(view->width() - kSpaceContentCardInset, contents->bounds().right());
}

IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest, ContentsCardRemovedInFullscreen) {
  BrowserView* view = view_for(browser());
  MultiContentsView* contents = view->multi_contents_view();
  ASSERT_EQ(gfx::RoundedCornersF(kSpaceContentCardCornerRadius),
            contents->GetBackgroundRadii());

  // Fullscreen must keep the stock edge-to-edge contents: no inset, no
  // rounding.
  chrome::ToggleFullscreenMode(browser());
  ASSERT_TRUE(base::test::RunUntil([&] {
    view->GetWidget()->LayoutRootViewIfNecessary();
    return view->IsFullscreen() && contents->GetBackgroundRadii().IsEmpty() &&
           contents->bounds().right() == view->width() &&
           contents->bounds().bottom() == view->height();
  }));

  // Leaving fullscreen restores the card.
  chrome::ToggleFullscreenMode(browser());
  ASSERT_TRUE(base::test::RunUntil([&] {
    view->GetWidget()->LayoutRootViewIfNecessary();
    return !view->IsFullscreen() &&
           contents->GetBackgroundRadii() ==
               gfx::RoundedCornersF(kSpaceContentCardCornerRadius) &&
           contents->bounds().bottom() == view->height() - kSpaceContentCardInset;
  }));
}

IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest,
                       NewTabButtonIsPinnedToTheBottomAndAppends) {
  BrowserView* view = view_for(browser());
  TabStripModel* model = browser()->tab_strip_model();

  // Two pinned tiles at the top of the sidebar, unpinned tabs below.
  for (int i = 0; i < 3; ++i) {
    ASSERT_TRUE(
        AddTabAtIndex(0, GURL("about:blank"), ui::PAGE_TRANSITION_TYPED));
  }
  model->SetTabPinned(0, true);
  model->SetTabPinned(1, true);

  VerticalTabStripRegionView* sidebar =
      view->vertical_tab_strip_region_view_for_testing();
  auto* tab_strip =
      ::views::AsViewClass<TabStripView>(sidebar->GetTabStripView());
  ASSERT_TRUE(tab_strip);
  ::views::View* button = tab_strip->space_new_tab_button_for_testing();
  ASSERT_TRUE(button);
  ::views::ScrollView* pinned_scroll =
      tab_strip->GetPinnedTabsScrollViewForTesting();
  ::views::ScrollView* unpinned_scroll =
      tab_strip->GetUnpinnedTabsScrollViewForTesting();

  // With a short list the button is at the bottom of the sidebar, not right
  // below the tabs, also while the first-run hint card is showing.
  auto button_at_bottom = [&] {
    view->GetWidget()->LayoutRootViewIfNecessary();
    const int room_below =
        sidebar->height() - ::views::View::ConvertRectToTarget(
                                tab_strip, sidebar, button->bounds())
                                .bottom();
    return button->height() == 34 &&
           button->bounds().bottom() == tab_strip->height() &&
           room_below >= 0 && room_below <= 32;
  };
  ASSERT_TRUE(base::test::RunUntil(button_at_bottom));
  EXPECT_TRUE(button->GetVisible());
  EXPECT_GE(unpinned_scroll->bounds().y(), pinned_scroll->bounds().bottom());
  EXPECT_GT(button->bounds().y(), unpinned_scroll->bounds().bottom() + 100);
  // The button is clickable; the empty room above it still moves the window.
  EXPECT_FALSE(
      sidebar->IsPositionInWindowCaption(::views::View::ConvertPointToTarget(
          tab_strip, sidebar, button->bounds().CenterPoint())));
  EXPECT_TRUE(
      sidebar->IsPositionInWindowCaption(::views::View::ConvertPointToTarget(
          tab_strip, sidebar,
          gfx::Point(button->bounds().CenterPoint().x(), button->y() - 50))));
  PauseForRecording();

  // A short window squeezes the list, not the button.
  const gfx::Size window_size = view->GetWidget()->GetSize();
  view->GetWidget()->SetSize(gfx::Size(window_size.width(), 440));
  EXPECT_TRUE(base::test::RunUntil([&] {
    return view->GetWidget()->GetSize().height() == 440 && button_at_bottom();
  })) << "button " << button->bounds().ToString() << " strip "
      << tab_strip->bounds().ToString() << " sidebar " << sidebar->height();
  EXPECT_LE(unpinned_scroll->bounds().bottom(), button->y());
  view->GetWidget()->SetSize(window_size);
  ASSERT_TRUE(base::test::RunUntil(button_at_bottom));

  // New tabs go to the bottom of the list, from the command and the button.
  chrome::NewTab(browser(), NewTabTypes::kNewTabCommand);
  EXPECT_EQ(model->count() - 1, model->active_index());
  auto* button_as_button = ::views::AsViewClass<::views::Button>(button);
  ASSERT_TRUE(button_as_button);
  model->ActivateTabAt(2);
  const int count_before = model->count();
  button_as_button->button_controller()->NotifyClick();
  ASSERT_TRUE(
      base::test::RunUntil([&] { return model->count() == count_before + 1; }));
  EXPECT_EQ(model->count() - 1, model->active_index());

  // A long list scrolls above the button, which stays put.
  ASSERT_TRUE(base::test::RunUntil(button_at_bottom));
  const gfx::Rect button_bounds = button->bounds();
  for (int i = 0; i < 30; ++i) {
    chrome::NewTab(browser(), NewTabTypes::kNewTabCommand);
  }
  ASSERT_TRUE(base::test::RunUntil([&] {
    view->GetWidget()->LayoutRootViewIfNecessary();
    return unpinned_scroll->contents()->height() > unpinned_scroll->height();
  }));
  EXPECT_EQ(button_bounds, button->bounds());
  EXPECT_LE(unpinned_scroll->bounds().bottom(), button->y());
  unpinned_scroll->ScrollToPosition(unpinned_scroll->vertical_scroll_bar(), 0);
  view->GetWidget()->LayoutRootViewIfNecessary();
  EXPECT_EQ(button_bounds, button->bounds());
  PauseForRecording();
}

// Space sidebar rows are 34px pills; pinned tiles keep their stock shape.
IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest, TabRowsArePills) {
  ASSERT_TRUE(AddTabAtIndex(0, GURL("about:blank"), ui::PAGE_TRANSITION_TYPED));
  ASSERT_TRUE(AddTabAtIndex(0, GURL("about:blank"), ui::PAGE_TRANSITION_TYPED));
  TabStripModel* model = browser()->tab_strip_model();
  model->SetTabPinned(0, true);
  // A grouped tab and a split pair are rows like any other.
  ASSERT_TRUE(AddTabAtIndex(1, GURL("about:blank"), ui::PAGE_TRANSITION_TYPED));
  ASSERT_TRUE(AddTabAtIndex(1, GURL("about:blank"), ui::PAGE_TRANSITION_TYPED));
  model->AddToNewGroup({1});
  model->ActivateTabAt(2);
  model->AddToNewSplit({3}, split_tabs::SplitTabVisualData(),
                       split_tabs::SplitTabCreatedSource::kTabContextMenu);
  BrowserView* view = view_for(browser());
  ::views::View* sidebar = view->vertical_tab_strip_region_view_for_testing();

  std::vector<TabView*> tabs;
  ASSERT_TRUE(base::test::RunUntil([&] {
    view->GetWidget()->LayoutRootViewIfNecessary();
    tabs.clear();
    FindTabViews(sidebar, tabs);
    return tabs.size() == 5u && std::ranges::all_of(tabs, [](TabView* tab) {
             // Pinned tiles are sized by the grid.
             return tab->pinned() || tab->height() == 34;
           });
  }));
  for (TabView* tab : tabs) {
    const float radius = tab->pinned() ? 8 : 17;
    SkRRect shape;
    ASSERT_TRUE(tab->clip_path().isRRect(&shape));
    EXPECT_NEAR(radius, shape.radii(SkRRect::kUpperLeft_Corner).x(), 0.01f);
    if (tab->layer()) {
      EXPECT_EQ(gfx::RoundedCornersF(radius),
                tab->layer()->rounded_corner_radii());
    }
  }
}

IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest,
                       CollapsedSidebarPeeksOnEdgeHover) {
  BrowserView* view = view_for(browser());
  VerticalTabStripRegionView* sidebar =
      view->vertical_tab_strip_region_view_for_testing();
  MultiContentsView* contents = view->multi_contents_view();

  CollapseSpaceSidebar(view);
  view->GetWidget()->LayoutRootViewIfNecessary();
  ::views::View* strip = view->space_sidebar_peek_strip_for_testing();
  ASSERT_TRUE(strip);
  EXPECT_TRUE(strip->GetVisible());
  const gfx::Rect contents_before = contents->bounds();
  EXPECT_EQ(kSpaceContentCardInset, contents_before.x());
  PauseForRecording();

  // Hovering the leading edge opens the peek after the rest delay.
  ui::MouseEvent hover(ui::EventType::kMouseEntered, gfx::Point(),
                       gfx::Point(), base::TimeTicks::Now(), ui::EF_NONE,
                       ui::EF_NONE);
  strip->OnMouseEntered(hover);
  ASSERT_TRUE(
      base::test::RunUntil([&] { return sidebar->space_peek_active(); }));
  view->GetWidget()->LayoutRootViewIfNecessary();
  // The sidebar overlays the contents without relaying them out; the window
  // layout width is unchanged.
  EXPECT_GT(sidebar->width(), 0);
  EXPECT_TRUE(tabs::VerticalTabStripStateController::From(browser())
                  ->IsCollapsed());
  EXPECT_EQ(contents_before, contents->bounds());
  PauseForRecording();

  // The peeked header keeps its buttons apart, the cloud button beside the
  // collapse button.
  ::views::View* cloud = sidebar->cloud_status_button_for_testing();
  ::views::View* collapse = sidebar->GetTopContainer()->GetCollapseButton();
  ASSERT_TRUE(cloud);
  EXPECT_TRUE(cloud->IsDrawn());
  EXPECT_EQ(cloud->y(), collapse->y());
  EXPECT_FALSE(cloud->bounds().Intersects(collapse->bounds()));
  EXPECT_FALSE(cloud->bounds().Intersects(
      sidebar->GetTopContainer()->GetComboButton()->bounds()));

  // Moving off the sidebar hides the peek and restores the collapsed state.
  sidebar->OnMouseExited(hover);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return !sidebar->space_peek_active(); }));
  view->GetWidget()->LayoutRootViewIfNecessary();
  EXPECT_EQ(0, sidebar->width());
  EXPECT_EQ(contents_before, contents->bounds());
}

IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest, PinnedTabsUseFourColumnGrid) {
  // Five pinned tabs: four tiles on the first row, one on the second.
  for (int i = 0; i < 5; ++i) {
    ASSERT_TRUE(AddTabAtIndex(0, GURL("about:blank"),
                              ui::PAGE_TRANSITION_TYPED));
  }
  TabStripModel* model = browser()->tab_strip_model();
  for (int i = 0; i < 5; ++i) {
    model->SetTabPinned(i, true);
  }
  BrowserView* view = view_for(browser());
  view->GetWidget()->LayoutRootViewIfNecessary();
  PinnedTabContainerView* pinned =
      FindPinnedContainer(view->vertical_tab_strip_region_view_for_testing());
  ASSERT_TRUE(pinned);
  PauseForRecording();

  // The pinned container's layout manager animates between layouts; the layout
  // its target manager proposes for the scroll viewport's width (the width the
  // container is given) is the settled result.
  const ::views::ProposedLayout layout =
      static_cast<TabCollectionAnimatingLayoutManager*>(
          pinned->GetLayoutManager())
          ->target_layout_manager()
          ->GetProposedLayout(
              gfx::Size(pinned->parent()->width(), pinned->height()));
  std::set<int> first_row_x;
  std::set<int> rows;
  int first_row_y = -1;
  for (const auto& child : layout.child_layouts) {
    if (!child.visible) {
      continue;
    }
    rows.insert(child.bounds.y());
    if (first_row_y < 0 || child.bounds.y() < first_row_y) {
      first_row_y = child.bounds.y();
    }
  }
  for (const auto& child : layout.child_layouts) {
    if (child.visible && child.bounds.y() == first_row_y) {
      first_row_x.insert(child.bounds.x());
    }
  }
  EXPECT_EQ(4u, first_row_x.size());
  EXPECT_EQ(2u, rows.size());
}

// Regression: committing a name used to make the overview rebuild its grid
// from inside the tile, which freed the tile (and the tile list being walked
// when Esc leaves edit mode) and crashed on macOS.
IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest, RenamingASpaceDoesNotCrash) {
  SpaceOverviewView* overview = OpenOverview(browser());
  ASSERT_TRUE(overview);

  // Enter commits the name and keeps edit mode on.
  overview->SetEditMode(true);
  ::views::Textfield* field = overview->tile_name_field_for_testing(0);
  ASSERT_TRUE(field);
  field->SetText(u"Work");
  static_cast<::views::View*>(field)->OnKeyPressed(ui::KeyEvent(
      ui::EventType::kKeyPressed, ui::VKEY_RETURN, ui::EF_NONE));
  EXPECT_EQ(u"Work", switcher()->GetName(browser()));
  EXPECT_EQ(1u, overview->tile_count_for_testing());

  // Esc leaves edit mode and commits every tile's pending name.
  field = overview->tile_name_field_for_testing(0);
  ASSERT_TRUE(field);
  field->SetText(u"Personal");
  overview->OnKeyPressed(ui::KeyEvent(ui::EventType::kKeyPressed,
                                      ui::VKEY_ESCAPE, ui::EF_NONE));
  EXPECT_FALSE(overview->edit_mode_for_testing());
  EXPECT_EQ(u"Personal", switcher()->GetName(browser()));
  EXPECT_EQ(1u, overview->tile_count_for_testing());
  EXPECT_EQ(browser(), overview->tile_window_for_testing(0));
}

IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest, OverviewOpensAndCloses) {
  SpaceOverviewView* overview = OpenOverview(browser());
  ASSERT_TRUE(overview);
  EXPECT_EQ(1u, overview->tile_count_for_testing());
  EXPECT_EQ(browser(), overview->tile_window_for_testing(0));
  EXPECT_EQ(u"1 Space", overview->header_for_testing()->GetText());
  ASSERT_TRUE(overview->add_tile_for_testing());
  EXPECT_EQ(view_for(browser())->GetLocalBounds(), overview->bounds());
  PauseForRecording();

  // Esc zooms back into the current Space.
  overview->OnKeyPressed(ui::KeyEvent(ui::EventType::kKeyPressed,
                                      ui::VKEY_ESCAPE, ui::EF_NONE));
  WaitForOverviewClosed(browser());
  EXPECT_EQ(browser(), switcher()->visible_space());

  // The toolbar Spaces button toggles it too.
  OpenOverview(browser());
  view_for(browser())->ToggleSpacesOverview();
  WaitForOverviewClosed(browser());
}

// The profile pill overlaps the "+" tile's corner and has to be above it: the
// grid paints to its own layer, which used to cover the pill.
IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest,
                       ProfilePillIsAboveTheGridAndInsideTheWindow) {
  SpaceOverviewView* overview = OpenOverview(browser());
  ASSERT_TRUE(overview);
  ::views::View* add_tile = overview->add_tile_for_testing();
  ::views::LabelButton* pill = overview->profile_pill_for_testing();
  ASSERT_TRUE(add_tile);
  ASSERT_TRUE(pill);
  pill->SetVisible(true);

  ui::Layer* grid_layer = add_tile->parent()->layer();
  ASSERT_TRUE(grid_layer);
  ASSERT_TRUE(pill->layer());
  ASSERT_EQ(grid_layer->parent(), pill->layer()->parent());
  const auto& layers = pill->layer()->parent()->children();
  EXPECT_LT(std::ranges::find(layers, grid_layer),
            std::ranges::find(layers, pill->layer()));
  EXPECT_FALSE(pill->layer()->fills_bounds_opaquely());

  const std::u16string long_name = std::u16string(120, u'W') + u" \u2304";
  for (const char* locale : {"en_US", "he"}) {
    base::test::ScopedRestoreICUDefaultLocale scoped_locale(locale);
    EXPECT_EQ(std::string(locale) == "he", base::i18n::IsRTL());
    for (const std::u16string& name :
         {std::u16string(u"Ann \u2304"), long_name}) {
      SCOPED_TRACE(std::string(locale) + " " +
                   base::NumberToString(name.size()));
      pill->SetText(name);
      // 2, 2 and 4 columns: the "+" tile at and away from the window's edge.
      for (int width : {500, 700, 1200}) {
        SCOPED_TRACE(width);
        overview->SetSize(gfx::Size(width, overview->height()));
        overview->InvalidateLayout();
        overview->DeprecatedLayoutImmediately();

        // All of it is inside the window.
        EXPECT_TRUE(overview->GetLocalBounds().Contains(pill->bounds()))
            << pill->bounds().ToString() << " in "
            << overview->GetLocalBounds().ToString();
        // A long name does not reach the tile before the "+" tile.
        EXPECT_GE(pill->x(), add_tile->parent()->x() + add_tile->x());
        // It still overlaps the "+" tile it belongs to, as drawn.
        EXPECT_TRUE(pill->GetBoundsInScreen().Intersects(
            add_tile->GetBoundsInScreen()));
        // A click anywhere along it reaches the pill, also over the tile.
        const gfx::Rect local = pill->GetLocalBounds();
        for (int x : {2, local.width() / 2, local.width() - 3}) {
          for (int y : {2, local.height() / 2, local.height() - 3}) {
            gfx::Point point(x, y);
            ::views::View::ConvertPointToTarget(pill, overview, &point);
            ::views::View* hit = overview->GetEventHandlerForPoint(point);
            EXPECT_TRUE(hit && pill->Contains(hit)) << point.ToString();
          }
        }
      }
    }
  }
}

// The pointer can leave the pill where it reaches past the "+" tile, without
// entering the tile again. The pill used to stay on screen then.
IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest,
                       ProfilePillHidesWhenThePointerLeavesIt) {
  SpaceOverviewView* overview = OpenOverview(browser());
  ASSERT_TRUE(overview);
  ::views::LabelButton* pill = overview->profile_pill_for_testing();
  // The real pointer is over neither the tile nor the pill.
  ASSERT_FALSE(overview->add_tile_for_testing()->IsMouseHovered());
  pill->SetVisible(true);
  ASSERT_FALSE(pill->IsMouseHovered());

  pill->SetState(::views::Button::STATE_HOVERED);
  pill->SetState(::views::Button::STATE_NORMAL);
  EXPECT_TRUE(base::test::RunUntil([&] { return !pill->GetVisible(); }));
}

IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest,
                       PlusTileCreatesSpaceAndSwapsWindow) {
  BrowserWindowInterface* first = browser();
  const gfx::Rect first_bounds = first->GetWindow()->GetBounds();
  SpaceOverviewView* overview = OpenOverview(first);
  ASSERT_TRUE(overview);
  PauseForRecording();

  overview->CreateSpaceInProfile(nullptr);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return switcher()->GetSpaces().size() == 2u &&
           switcher()->visible_space() != first;
  }));
  BrowserWindowInterface* second = switcher()->visible_space();
  WaitForOverviewClosed(first);
  EXPECT_EQ(first->GetProfile(), second->GetProfile());
  EXPECT_EQ(1, second->GetTabStripModel()->count());
  EXPECT_TRUE(base::test::RunUntil([&] { return VisibleSpaceCount() == 1; }));
  EXPECT_FALSE(first->GetWindow()->IsVisible());
  EXPECT_EQ(first_bounds, second->GetWindow()->GetBounds());
  PauseForRecording();

  // The overview from the new Space lists both, in creation order.
  overview = OpenOverview(second);
  ASSERT_TRUE(overview);
  ASSERT_EQ(2u, overview->tile_count_for_testing());
  EXPECT_EQ(first, overview->tile_window_for_testing(0));
  EXPECT_EQ(second, overview->tile_window_for_testing(1));
  PauseForRecording();
  overview->Pick(first);
  ASSERT_TRUE(
      base::test::RunUntil([&] { return switcher()->visible_space() == first; }));
  EXPECT_TRUE(base::test::RunUntil([&] { return VisibleSpaceCount() == 1; }));
  EXPECT_FALSE(second->GetWindow()->IsVisible());
}

IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest, CrossProfileSpaceSwitch) {
  ProfileManager* profile_manager = g_browser_process->profile_manager();
  base::FilePath path = profile_manager->GenerateNextProfileDirectoryPath();
  Profile& work = profiles::testing::CreateProfileSync(profile_manager, path);

  BrowserWindowInterface* personal_space = browser();
  const gfx::Rect frame = personal_space->GetWindow()->GetBounds();

  // The "Create Space with" menu lists every profile.
  SpaceOverviewView* overview = OpenOverview(personal_space);
  ASSERT_TRUE(overview);
  EXPECT_GE(overview->GetCreateMenuProfileNamesForTesting().size(), 2u);
  PauseForRecording();
  overview->CreateSpaceForProfilePath(path);
  ASSERT_TRUE(base::test::RunUntil([&] {
    BrowserWindowInterface* visible = switcher()->visible_space();
    return visible && visible->GetProfile() == &work;
  }));
  BrowserWindowInterface* work_space = switcher()->visible_space();
  WaitForOverviewClosed(personal_space);

  // One window on screen, at the same frame.
  EXPECT_TRUE(base::test::RunUntil([&] { return VisibleSpaceCount() == 1; }));
  EXPECT_FALSE(personal_space->GetWindow()->IsVisible());
  EXPECT_EQ(frame, work_space->GetWindow()->GetBounds());
  PauseForRecording();

  // The overview lists Spaces from both profiles.
  overview = OpenOverview(work_space);
  ASSERT_TRUE(overview);
  ASSERT_EQ(2u, overview->tile_count_for_testing());
  std::set<Profile*> profiles;
  for (size_t i = 0; i < overview->tile_count_for_testing(); ++i) {
    profiles.insert(overview->tile_window_for_testing(i)->GetProfile());
  }
  EXPECT_EQ(2u, profiles.size());
  PauseForRecording();

  // Switching back swaps the windows again.
  overview->Pick(personal_space);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return switcher()->visible_space() == personal_space; }));
  EXPECT_TRUE(base::test::RunUntil([&] { return VisibleSpaceCount() == 1; }));
  EXPECT_FALSE(work_space->GetWindow()->IsVisible());
  EXPECT_EQ(frame, personal_space->GetWindow()->GetBounds());
  PauseForRecording();
}

IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest, AltSQuickSwitch) {
  BrowserWindowInterface* a = browser();
  BrowserWindowInterface* b = CreateSpace(a->GetProfile());
  BrowserWindowInterface* c = CreateSpace(a->GetProfile());
  switcher()->SwitchTo(a);
  ASSERT_TRUE(
      base::test::RunUntil([&] { return switcher()->visible_space() == a; }));

  BrowserView* view = view_for(a);
  const ui::Accelerator alt_s(ui::VKEY_S, ui::EF_ALT_DOWN);
  const ui::Accelerator alt_shift_s(ui::VKEY_S,
                                    ui::EF_ALT_DOWN | ui::EF_SHIFT_DOWN);

  // Alt+S opens the overview with the next Space highlighted.
  ASSERT_TRUE(view->HandleSpaceLayoutAccelerator(alt_s));
  SpaceOverviewView* overview = view->spaces_overview_for_testing();
  ASSERT_TRUE(overview);
  EXPECT_TRUE(overview->in_quick_switch());
  ASSERT_EQ(3u, overview->tile_count_for_testing());
  EXPECT_EQ(1u, overview->highlighted_index_for_testing());
  PauseForRecording();

  // S again moves on; Shift+S goes back; it wraps around.
  overview->OnKeyPressed(
      ui::KeyEvent(ui::EventType::kKeyPressed, ui::VKEY_S, ui::EF_ALT_DOWN));
  EXPECT_EQ(2u, overview->highlighted_index_for_testing());
  overview->OnKeyPressed(
      ui::KeyEvent(ui::EventType::kKeyPressed, ui::VKEY_S, ui::EF_ALT_DOWN));
  EXPECT_EQ(0u, overview->highlighted_index_for_testing());
  ASSERT_TRUE(view->HandleSpaceLayoutAccelerator(alt_shift_s));
  EXPECT_EQ(2u, overview->highlighted_index_for_testing());
  PauseForRecording();

  // Releasing Alt switches to the highlighted Space.
  overview->OnKeyReleased(
      ui::KeyEvent(ui::EventType::kKeyReleased, ui::VKEY_MENU, ui::EF_NONE));
  ASSERT_TRUE(
      base::test::RunUntil([&] { return switcher()->visible_space() == c; }));
  WaitForOverviewClosed(a);
  EXPECT_TRUE(base::test::RunUntil([&] { return VisibleSpaceCount() == 1; }));
  PauseForRecording();

  // Esc cancels a quick switch and stays put.
  BrowserView* c_view = view_for(c);
  ASSERT_TRUE(c_view->HandleSpaceLayoutAccelerator(alt_s));
  overview = c_view->spaces_overview_for_testing();
  ASSERT_TRUE(overview);
  overview->OnKeyPressed(ui::KeyEvent(ui::EventType::kKeyPressed,
                                      ui::VKEY_ESCAPE, ui::EF_NONE));
  WaitForOverviewClosed(c);
  EXPECT_EQ(c, switcher()->visible_space());
  EXPECT_NE(b, switcher()->visible_space());
}

IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest, AgentSpaceStaysLiveWhileHidden) {
  BrowserWindowInterface* agent_space = browser();
  // An ordinary local Space is not kept live by the production policy.
  EXPECT_FALSE(g_browser_process->GetFeatures()
                   ->space_browser_service()
                   ->ShouldKeepSpaceLive(agent_space));

  // Treat the first Space as one an agent works in.
  switcher()->SetKeepLiveCallback(base::BindRepeating(
      [](BrowserWindowInterface* agent, BrowserWindowInterface* window) {
        return window == agent;
      },
      base::Unretained(agent_space)));
  content::WebContents* agent_page =
      agent_space->GetTabStripModel()->GetActiveWebContents();
  ASSERT_TRUE(agent_page);
  EXPECT_FALSE(agent_page->IsBeingVisiblyCaptured());

  // Swapping it away hides the window but keeps its page rendering.
  BrowserWindowInterface* other_space = CreateSpace(agent_space->GetProfile());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return !agent_space->GetWindow()->IsVisible(); }));
  EXPECT_TRUE(switcher()->IsKeptLive(agent_space));
  EXPECT_TRUE(agent_page->IsBeingVisiblyCaptured());
  // The page itself still sees a visible document while its window is hidden.
  EXPECT_EQ("visible", content::EvalJs(agent_page, "document.visibilityState"));

  // A tab the agent opens while hidden is kept live too.
  ASSERT_TRUE(AddTabAtIndexToBrowser(agent_space, 1, GURL("about:blank"),
                                     ui::PAGE_TRANSITION_TYPED));
  content::WebContents* second_page =
      agent_space->GetTabStripModel()->GetWebContentsAt(1);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return second_page->IsBeingVisiblyCaptured(); }));

  // An ordinary Space hidden behind it is not kept live.
  switcher()->SwitchTo(agent_space);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return switcher()->visible_space() == agent_space; }));
  EXPECT_FALSE(switcher()->IsKeptLive(agent_space));
  EXPECT_FALSE(agent_page->IsBeingVisiblyCaptured());
  EXPECT_FALSE(switcher()->IsKeptLive(other_space));
  content::WebContents* other_page =
      other_space->GetTabStripModel()->GetActiveWebContents();
  EXPECT_FALSE(other_page->IsBeingVisiblyCaptured());
  ASSERT_TRUE(base::test::RunUntil([&] {
    return content::EvalJs(other_page, "document.visibilityState") == "hidden";
  }));
}

// The production policy: a local Space held by an agent lease stays live while
// hidden and stops being kept live once the lease runs out.
IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest, AgentLeaseKeepsLocalSpaceLive) {
  SpaceBrowserService* service =
      g_browser_process->GetFeatures()->space_browser_service();
  switcher();  // Installs the production keep-live policy.
  const size_t before = switcher()->GetSpaces().size();
  service->CreateLocalSpace();
  BrowserWindowInterface* agent_space = nullptr;
  ASSERT_TRUE(base::test::RunUntil([&] {
    for (BrowserWindowInterface* space : switcher()->GetSpaces()) {
      if (service->GetLocalSpaceForWindow(space)) {
        agent_space = space;
      }
    }
    return agent_space && switcher()->GetSpaces().size() > before &&
           switcher()->visible_space() == agent_space;
  }));
  const std::string space_id =
      *service->GetLocalSpaceForWindow(agent_space);
  EXPECT_FALSE(service->ShouldKeepSpaceLive(agent_space));

  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            service->control_leases()->ApplyAuthoritativeLease({
                .space_id = space_id,
                .holder = SpaceControlLeaseRegistry::Holder::kAgent,
                .principal_id = "space-layout-test-agent",
                .epoch = 1,
                .expires_at = base::Time::Now() + base::Seconds(6),
                .runtime_generation = 1,
            }));
  EXPECT_TRUE(service->ShouldKeepSpaceLive(agent_space));

  // Swap the agent's Space out: it keeps rendering behind the visible one.
  switcher()->SwitchTo(browser());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return switcher()->visible_space() == browser(); }));
  content::WebContents* agent_page =
      agent_space->GetTabStripModel()->GetActiveWebContents();
  ASSERT_TRUE(agent_page);
  EXPECT_TRUE(switcher()->IsKeptLive(agent_space));
  EXPECT_TRUE(agent_page->IsBeingVisiblyCaptured());
  EXPECT_EQ("visible", content::EvalJs(agent_page, "document.visibilityState"));

  // When the lease expires the periodic refresh lets the Space go to sleep.
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return !switcher()->IsKeptLive(agent_space); }));
  EXPECT_FALSE(agent_page->IsBeingVisiblyCaptured());
  ASSERT_TRUE(base::test::RunUntil([&] {
    return content::EvalJs(agent_page, "document.visibilityState") == "hidden";
  }));
}

// SP-05 (spaces layout spec decision 1): a Space is one window owned by one
// profile, and a profile can own many Spaces. Every Space window of a profile
// resolves to its own stable Space id; the persisted local Space keeps its
// catalog id and a second window gets a window-scoped id.
IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest, EverySpaceWindowOwnsItsSpaceId) {
  SpaceBrowserService* service =
      g_browser_process->GetFeatures()->space_browser_service();
  const std::string local_space_id = CreateLocalSpaceWindow();
  ASSERT_FALSE(local_space_id.empty());
  BrowserWindowInterface* local_window =
      service->registry()->GetBrowserWindow(local_space_id);
  ASSERT_NE(local_window, nullptr);

  BrowserWindowInterface* second = CreateSpace(local_window->GetProfile());
  ASSERT_NE(second, nullptr);

  EXPECT_EQ(std::optional<std::string>(local_space_id),
            service->GetSpaceForWindow(local_window));
  const std::optional<std::string> second_space_id =
      service->GetSpaceForWindow(second);
  ASSERT_TRUE(second_space_id.has_value());
  EXPECT_NE(local_space_id, *second_space_id);
  EXPECT_TRUE(second_space_id->starts_with("window-"));
  EXPECT_EQ(second, service->registry()->GetBrowserWindow(*second_space_id));

  // Both Spaces belong to the one profile; profile-level lookups stay on the
  // persisted catalog Space, and only the local Space window is a local Space.
  const std::vector<std::string> profile_spaces =
      service->registry()->GetSpaceIdsForProfile(local_window->GetProfile());
  EXPECT_NE(profile_spaces.end(),
            std::ranges::find(profile_spaces, local_space_id));
  EXPECT_NE(profile_spaces.end(),
            std::ranges::find(profile_spaces, *second_space_id));
  EXPECT_EQ(std::optional<std::string>(local_space_id),
            service->GetLocalSpaceForProfile(local_window->GetProfile()));
  EXPECT_EQ(std::optional<std::string>(local_space_id),
            service->GetLocalSpaceForWindow(local_window));
  EXPECT_FALSE(service->GetLocalSpaceForWindow(second));
}

// SP-05: an agent lease and a cloud binding apply to the Space window they
// belong to. A second Space window in the same profile stays human-controlled,
// is not kept live, and its command-bar/status view reports its own Space.
IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest,
                       AgentLeaseGatesOnlyItsOwnWindowsSpace) {
  SpaceBrowserService* service =
      g_browser_process->GetFeatures()->space_browser_service();
  switcher();  // Installs the production keep-live policy.
  const std::string local_space_id = CreateLocalSpaceWindow();
  ASSERT_FALSE(local_space_id.empty());
  BrowserWindowInterface* agent_window =
      service->registry()->GetBrowserWindow(local_space_id);
  ASSERT_NE(agent_window, nullptr);
  Profile* profile = agent_window->GetProfile();

  // The second Space of the same profile becomes visible; the agent Space is
  // hidden behind it.
  BrowserWindowInterface* human_window = CreateSpace(profile);
  ASSERT_NE(human_window, nullptr);
  const std::optional<std::string> human_space_id =
      service->GetSpaceForWindow(human_window);
  ASSERT_TRUE(human_space_id.has_value());
  ASSERT_NE(local_space_id, *human_space_id);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return !agent_window->GetWindow()->IsVisible(); }));

  const std::string product_space_id = "product-sp-05-agent";
  ASSERT_TRUE(service->BindProductSpaceForWindow(
      agent_window, product_space_id, "sp-05-channel", 1));
  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            service->ApplyProductControlLease(
                profile, product_space_id, "agent", "agent-sp-05", 1,
                base::Time::Now() + base::Minutes(5), 1));

  // The lease landed on the agent window's Space only.
  const auto agent_lease = service->control_leases()->GetLease(local_space_id);
  ASSERT_TRUE(agent_lease.has_value());
  EXPECT_EQ(SpaceControlLeaseRegistry::Holder::kAgent, agent_lease->holder);
  EXPECT_FALSE(service->control_leases()->GetLease(*human_space_id));

  // Input gating follows the window's own Space: the human Space window is
  // not gated by the agent lease of its profile sibling.
  SpaceInputGate gate(service->registry(), service->control_leases());
  EXPECT_EQ(SpaceInputGate::Decision::kAgentOwnsSpace,
            gate.CheckHumanInput(agent_window));
  EXPECT_EQ(SpaceInputGate::Decision::kNoLease,
            gate.CheckHumanInput(human_window));

  // Keep-live applies only to the leased, hidden Space.
  EXPECT_TRUE(service->ShouldKeepSpaceLive(agent_window));
  EXPECT_FALSE(service->ShouldKeepSpaceLive(human_window));
  EXPECT_TRUE(switcher()->IsKeptLive(agent_window));
  EXPECT_FALSE(switcher()->IsKeptLive(human_window));

  // The status page's Active Space row reports each window's own Space.
  const status::CloudStatusInputs agent_inputs =
      status::ComputeCloudStatusInputs(agent_window);
  ASSERT_TRUE(agent_inputs.active_space.has_value());
  EXPECT_TRUE(agent_inputs.active_space->registered);
  EXPECT_EQ(status::CloudLeaseHolder::kAgent,
            agent_inputs.active_space->lease_holder);
  const status::CloudStatusInputs human_inputs =
      status::ComputeCloudStatusInputs(human_window);
  ASSERT_TRUE(human_inputs.active_space.has_value());
  EXPECT_TRUE(human_inputs.active_space->registered);
  EXPECT_EQ(status::CloudLeaseHolder::kNone,
            human_inputs.active_space->lease_holder);
}

// SP-05: two Space windows of one profile pair to (and are unpaired from)
// independent cloud Spaces; a lease applied for one product Space never lands
// on the other window.
IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest,
                       CloudBindingsAndLeasesStayPerWindow) {
  SpaceBrowserService* service =
      g_browser_process->GetFeatures()->space_browser_service();
  const std::string local_space_id = CreateLocalSpaceWindow();
  ASSERT_FALSE(local_space_id.empty());
  BrowserWindowInterface* local_window =
      service->registry()->GetBrowserWindow(local_space_id);
  ASSERT_NE(local_window, nullptr);
  Profile* profile = local_window->GetProfile();
  BrowserWindowInterface* second = CreateSpace(profile);
  ASSERT_NE(second, nullptr);
  const std::optional<std::string> second_space_id =
      service->GetSpaceForWindow(second);
  ASSERT_TRUE(second_space_id.has_value());

  // Both windows of the one profile can pair, each to its own product Space.
  ASSERT_TRUE(service->BindProductSpaceForWindow(local_window, "product-sp-05-a",
                                                 "channel-a", 1));
  ASSERT_TRUE(service->BindProductSpaceForWindow(second, "product-sp-05-b",
                                                 "channel-b", 1));
  // A product Space cannot be claimed by a second window.
  EXPECT_FALSE(service->BindProductSpaceForWindow(local_window, "product-sp-05-b",
                                                  "channel-a", 1));

  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            service->ApplyProductControlLease(
                profile, "product-sp-05-a", "agent", "agent-a", 1,
                base::Time::Now() + base::Minutes(5), 1));
  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            service->ApplyProductControlLease(
                profile, "product-sp-05-b", "human", "human-b", 1,
                base::Time::Now() + base::Minutes(5), 1));
  const auto lease_a = service->control_leases()->GetLease(local_space_id);
  const auto lease_b = service->control_leases()->GetLease(*second_space_id);
  ASSERT_TRUE(lease_a.has_value());
  ASSERT_TRUE(lease_b.has_value());
  EXPECT_EQ(SpaceControlLeaseRegistry::Holder::kAgent, lease_a->holder);
  EXPECT_EQ(SpaceControlLeaseRegistry::Holder::kHuman, lease_b->holder);

  // A stale runtime generation on one binding is rejected and changes nothing.
  EXPECT_EQ(SpaceControlLeaseRegistry::ApplyResult::kStaleRuntimeGeneration,
            service->ApplyProductControlLease(
                profile, "product-sp-05-a", "human", "human-a", 2,
                base::Time::Now() + base::Minutes(5), 9));

  // Clearing one window's cloud control leaves the other window's lease alone.
  service->ClearProductControlLeaseForLocalSpace(*second_space_id);
  EXPECT_FALSE(service->control_leases()->GetLease(*second_space_id));
  EXPECT_TRUE(service->control_leases()->GetLease(local_space_id).has_value());

  // SP-05 review: closing the window-scoped Space drops its cloud binding (it
  // does not linger in Local State) and frees its product Space id, while the
  // durable local Space's binding is kept.
  ASSERT_TRUE(service->GetNativeSpaceBinding(*second_space_id).has_value());
  CloseBrowserSynchronously(second);
  EXPECT_FALSE(service->registry()->Find(*second_space_id));
  EXPECT_FALSE(service->GetNativeSpaceBinding(*second_space_id).has_value());
  EXPECT_TRUE(service->GetNativeSpaceBinding(local_space_id).has_value());

  // The freed product Space id can be paired again by another Space window.
  BrowserWindowInterface* third = CreateSpace(profile);
  ASSERT_NE(third, nullptr);
  EXPECT_TRUE(service->BindProductSpaceForWindow(third, "product-sp-05-b",
                                                 "channel-c", 1));
}

// SP-05: a window created with a restore-provided Space id (the session extra
// data path) binds to that exact Space id, and closing it drops the
// window-scoped binding. This covers the restore-side plumbing without a
// process restart.
IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest, RestoredSpaceIdBindsTheWindow) {
  SpaceBrowserService* service =
      g_browser_process->GetFeatures()->space_browser_service();
  const std::string local_space_id = CreateLocalSpaceWindow();
  ASSERT_FALSE(local_space_id.empty());
  BrowserWindowInterface* local_window =
      service->registry()->GetBrowserWindow(local_space_id);
  ASSERT_NE(local_window, nullptr);
  Profile* profile = local_window->GetProfile();

  const std::string restored_id = "window-sp05-restored-space";
  BrowserWindowCreateParams params(*profile, /*from_user_gesture=*/false);
  params.should_trigger_session_restore = false;
  params.space_window_id = restored_id;
  base::test::TestFuture<BrowserWindowInterface*> created;
  CreateBrowserWindow(std::move(params), created.GetCallback());
  BrowserWindowInterface* restored = created.Get();
  ASSERT_NE(restored, nullptr);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return service->GetSpaceForWindow(restored) ==
           std::optional<std::string>(restored_id);
  }));
  EXPECT_EQ(restored, service->registry()->GetBrowserWindow(restored_id));

  CloseBrowserSynchronously(restored);
  EXPECT_FALSE(service->registry()->Find(restored_id));
}

// SP-05 review (finding 2): a hidden window-scoped Space that is paired with a
// cloud Space, or that holds an agent lease, keeps rendering just like a local
// Space; the sibling window of the same profile stays human-controlled and
// asleep.
IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest,
                       WindowScopedSpaceKeepsLiveAndGatesItsOwnWindow) {
  SpaceBrowserService* service =
      g_browser_process->GetFeatures()->space_browser_service();
  switcher();  // Installs the production keep-live policy.
  const std::string local_space_id = CreateLocalSpaceWindow();
  ASSERT_FALSE(local_space_id.empty());
  BrowserWindowInterface* local_window =
      service->registry()->GetBrowserWindow(local_space_id);
  ASSERT_NE(local_window, nullptr);
  Profile* profile = local_window->GetProfile();

  // The second Space of the same profile is a window-scoped Space.
  BrowserWindowInterface* window_space = CreateSpace(profile);
  ASSERT_NE(window_space, nullptr);
  const std::optional<std::string> window_space_id =
      service->GetSpaceForWindow(window_space);
  ASSERT_TRUE(window_space_id.has_value());
  ASSERT_TRUE(window_space_id->starts_with("window-"));

  // Hide the window-scoped Space behind the local one: without a binding or a
  // lease it is not kept live.
  switcher()->SwitchTo(local_window);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return !window_space->GetWindow()->IsVisible(); }));
  EXPECT_FALSE(service->ShouldKeepSpaceLive(window_space));
  EXPECT_FALSE(switcher()->IsKeptLive(window_space));

  // Pairing alone keeps the hidden window-scoped Space rendering.
  ASSERT_TRUE(service->BindProductSpaceForWindow(
      window_space, "product-sp-05-win", "channel-win", 1));
  switcher()->SwitchTo(window_space);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return switcher()->visible_space() == window_space; }));
  switcher()->SwitchTo(local_window);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return !window_space->GetWindow()->IsVisible(); }));
  EXPECT_TRUE(service->ShouldKeepSpaceLive(window_space));
  ASSERT_TRUE(base::test::RunUntil([&] { return switcher()->IsKeptLive(window_space); }));
  content::WebContents* paired_page =
      window_space->GetTabStripModel()->GetActiveWebContents();
  ASSERT_TRUE(paired_page);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return paired_page->IsBeingVisiblyCaptured(); }));
  EXPECT_EQ("visible", content::EvalJs(paired_page, "document.visibilityState"));
  // The unpaired sibling stays human-controlled and asleep.
  EXPECT_FALSE(service->ShouldKeepSpaceLive(local_window));
  EXPECT_FALSE(switcher()->IsKeptLive(local_window));

  // An agent lease on the window-scoped Space gates input only in its own
  // window, and keeps it live through the periodic refresh.
  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            service->ApplyProductControlLease(
                profile, "product-sp-05-win", "agent", "agent-sp-05-win", 1,
                base::Time::Now() + base::Minutes(5), 1));
  EXPECT_TRUE(service->ShouldKeepSpaceLive(window_space));
  SpaceInputGate gate(service->registry(), service->control_leases());
  EXPECT_EQ(SpaceInputGate::Decision::kAgentOwnsSpace,
            gate.CheckHumanInput(window_space));
  EXPECT_EQ(SpaceInputGate::Decision::kNoLease, gate.CheckHumanInput(local_window));

  // Clearing the lease leaves the binding, so the paired Space stays live.
  service->ClearProductControlLeaseForLocalSpace(*window_space_id);
  EXPECT_TRUE(service->ShouldKeepSpaceLive(window_space));
  EXPECT_TRUE(switcher()->IsKeptLive(window_space));
}

// SP-05 review (finding 1): two bindings of one profile - one durable local
// Space and one window-scoped Space - are both persisted and both come back
// when the persisted list is loaded again (as a fresh browser process would).
IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest,
                       PersistedBindingsReloadTwoSpacesOfOneProfile) {
  SpaceBrowserService* service =
      g_browser_process->GetFeatures()->space_browser_service();
  const std::string local_space_id = CreateLocalSpaceWindow();
  ASSERT_FALSE(local_space_id.empty());
  BrowserWindowInterface* local_window =
      service->registry()->GetBrowserWindow(local_space_id);
  ASSERT_NE(local_window, nullptr);
  Profile* profile = local_window->GetProfile();
  BrowserWindowInterface* second = CreateSpace(profile);
  ASSERT_NE(second, nullptr);
  const std::optional<std::string> window_space_id =
      service->GetSpaceForWindow(second);
  ASSERT_TRUE(window_space_id.has_value());
  ASSERT_TRUE(window_space_id->starts_with("window-"));

  ASSERT_TRUE(service->BindProductSpaceForWindow(local_window, "product-a",
                                                 "channel-a", 1));
  ASSERT_TRUE(service->BindProductSpaceForWindow(second, "product-b",
                                                 "channel-b", 1));
  EXPECT_TRUE(service->GetNativeSpaceBinding(local_space_id).has_value());
  EXPECT_TRUE(service->GetNativeSpaceBinding(*window_space_id).has_value());

  // A fresh service instance loading the persisted list (the restart path:
  // InitializeProfiles -> LoadNativeSpaceBindings) keeps both bindings of the
  // one profile; the old profile_ref collision rule dropped the second one.
  auto reloaded = std::make_unique<SpaceBrowserService>();
  reloaded->InitializeProfiles();
  const auto local_binding = reloaded->GetNativeSpaceBinding(local_space_id);
  ASSERT_TRUE(local_binding.has_value());
  EXPECT_EQ("product-a", local_binding->product_space_id);
  const auto window_binding = reloaded->GetNativeSpaceBinding(*window_space_id);
  ASSERT_TRUE(window_binding.has_value());
  EXPECT_EQ("product-b", window_binding->product_space_id);
}

// SP-05 review (finding 3): the session extra data round trip. A live
// window-scoped Space window saves its Space id in the window extra data
// (GetExtraDataForWindow, the payload the session service persists), and a
// window restored from exactly that extra data rebinds the same Space id.
IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest, RestoredWindowExtraDataRoundTrip) {
  SpaceBrowserService* service =
      g_browser_process->GetFeatures()->space_browser_service();
  const std::string local_space_id = CreateLocalSpaceWindow();
  ASSERT_FALSE(local_space_id.empty());
  BrowserWindowInterface* local_window =
      service->registry()->GetBrowserWindow(local_space_id);
  ASSERT_NE(local_window, nullptr);
  Profile* profile = local_window->GetProfile();
  BrowserWindowInterface* second = CreateSpace(profile);
  ASSERT_NE(second, nullptr);
  const std::optional<std::string> window_space_id =
      service->GetSpaceForWindow(second);
  ASSERT_TRUE(window_space_id.has_value());

  // The save side: the window's extra data carries its Space id.
  BrowserLiveTabContext* live_context = BrowserLiveTabContext::From(second);
  ASSERT_NE(live_context, nullptr);
  const std::map<std::string, std::string> extra_data =
      live_context->GetExtraDataForWindow();
  auto saved_id = extra_data.find(kCloudChromeSpaceWindowIdKey);
  ASSERT_NE(saved_id, extra_data.end());
  EXPECT_EQ(*window_space_id, saved_id->second);

  // The restore side: close the window (dropping the window-scoped Space),
  // then recreate a window from exactly the saved extra data the way session
  // and tab restore do; it rebinds the same Space id.
  CloseBrowserSynchronously(second);
  ASSERT_FALSE(service->registry()->Find(*window_space_id));
  sessions::LiveTabContext* restored_context = BrowserLiveTabContext::Create(
      profile, sessions::SessionWindow::TYPE_NORMAL, /*app_name=*/"",
      /*bounds=*/gfx::Rect(), ui::mojom::WindowShowState::kDefault,
      /*workspace=*/"", /*user_title=*/"", extra_data);
  ASSERT_NE(restored_context, nullptr);
  BrowserWindowInterface* restored = nullptr;
  ASSERT_TRUE(base::test::RunUntil([&] {
    restored = service->registry()->GetBrowserWindow(*window_space_id);
    return restored != nullptr;
  }));
  EXPECT_EQ(std::optional<std::string>(*window_space_id),
            service->GetSpaceForWindow(restored));
  CloseBrowserSynchronously(restored);
}

// SP-05 review (finding 5): a non-Space window (popup, devtools, app window)
// of a Space profile joins exactly one Space of its profile - the profile's
// first Space when its opener cannot be resolved - instead of belonging to no
// Space, and it is detached again cleanly when its Space closes.
IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest, NonSpaceWindowJoinsAProfileSpace) {
  SpaceBrowserService* service =
      g_browser_process->GetFeatures()->space_browser_service();
  const std::string local_space_id = CreateLocalSpaceWindow();
  ASSERT_FALSE(local_space_id.empty());
  BrowserWindowInterface* local_window =
      service->registry()->GetBrowserWindow(local_space_id);
  ASSERT_NE(local_window, nullptr);
  Profile* profile = local_window->GetProfile();

  // A popup window without an opener attaches to the profile's first Space
  // (stable id order: `local-` sorts before `window-`), never to an arbitrary
  // one.
  BrowserWindowInterface* popup = CreateBrowserWindow(
      BrowserWindowCreateParams(BrowserWindowInterface::TYPE_POPUP, profile,
                                /*from_user_gesture=*/true));
  ASSERT_NE(popup, nullptr);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return service->GetSpaceForWindow(popup).has_value();
  }));
  EXPECT_EQ(std::optional<std::string>(local_space_id),
            service->GetSpaceForWindow(popup));
  CloseBrowserSynchronously(popup);
  EXPECT_FALSE(service->GetSpaceForWindow(popup).has_value());
}

// SP-05 review (finding 6): a stale `local-` id in a window's restore data
// never mints a durable-looking Space without a catalog entry; only a
// window-scoped id does.
IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest,
                       StaleRestoredLocalIdDoesNotCreateASpace) {
  SpaceBrowserService* service =
      g_browser_process->GetFeatures()->space_browser_service();
  const std::string local_space_id = CreateLocalSpaceWindow();
  ASSERT_FALSE(local_space_id.empty());
  BrowserWindowInterface* local_window =
      service->registry()->GetBrowserWindow(local_space_id);
  ASSERT_NE(local_window, nullptr);
  Profile* profile = local_window->GetProfile();

  const std::string stale_local_id = "local-sp05-stale-removed";
  ASSERT_FALSE(service->registry()->Find(stale_local_id));
  BrowserWindowCreateParams params(*profile, /*from_user_gesture=*/false);
  params.should_trigger_session_restore = false;
  params.space_window_id = stale_local_id;
  base::test::TestFuture<BrowserWindowInterface*> created;
  CreateBrowserWindow(std::move(params), created.GetCallback());
  BrowserWindowInterface* stale_window = created.Get();
  ASSERT_NE(stale_window, nullptr);

  // The window became a fresh window-scoped Space instead of the stale
  // `local-` id.
  const std::optional<std::string> assigned_space_id =
      service->GetSpaceForWindow(stale_window);
  ASSERT_TRUE(assigned_space_id.has_value());
  EXPECT_NE(stale_local_id, *assigned_space_id);
  EXPECT_TRUE(assigned_space_id->starts_with("window-"));
  EXPECT_FALSE(service->registry()->Find(stale_local_id));
  CloseBrowserSynchronously(stale_window);
}

// SP-03 (spaces layout spec §3): a hidden Space that keeps rendering (agent)
// has its overview thumbnail refreshed in the background at most once per
// refresh interval; the timer stops when no Space is eligible.
IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest,
                       HiddenKeptLiveSpaceThumbnailRefreshesInBackground) {
  BrowserWindowInterface* agent_space = browser();
  switcher()->SetKeepLiveCallback(base::BindRepeating(
      [](BrowserWindowInterface* agent, BrowserWindowInterface* window) {
        return window == agent;
      },
      base::Unretained(agent_space)));
  content::WebContents* agent_page =
      agent_space->GetTabStripModel()->GetActiveWebContents();
  ASSERT_TRUE(agent_page);

  // Hide the agent Space behind a new one; it stays live off screen.
  BrowserWindowInterface* other_space = CreateSpace(agent_space->GetProfile());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return !agent_space->GetWindow()->IsVisible(); }));
  ASSERT_TRUE(switcher()->IsKeptLive(agent_space));
  ASSERT_FALSE(switcher()->IsKeptLive(other_space));

  // Shorten the refresh interval with the test hook: the refresh timer runs
  // while a hidden Space is eligible and a capture is attempted for it.
  switcher()->SetThumbnailRefreshIntervalForTesting(base::Milliseconds(100));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return switcher()->is_thumbnail_refresh_running_for_testing(); }));
  ASSERT_TRUE(base::test::RunUntil([&] {
    return switcher()->thumbnail_refresh_attempts_for_testing() >= 1;
  }));

  // Painting the hidden page gives the in-flight capture a fresh frame to
  // copy, and the refreshed image lands in the switcher's thumbnail cache.
  EXPECT_TRUE(content::ExecJs(agent_page,
                              "document.body.style.background = 'red';"));
  ASSERT_TRUE(base::test::RunUntil([&] {
    return switcher()->thumbnail_refresh_updates_for_testing(agent_space) >= 1;
  }));
  EXPECT_FALSE(switcher()->GetThumbnail(agent_space).isNull());
  EXPECT_EQ(1, VisibleSpaceCount());

  // Bringing the agent Space back on screen leaves nothing eligible, so the
  // refresh timer stops and no further captures are attempted.
  switcher()->SwitchTo(agent_space);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return switcher()->visible_space() == agent_space; }));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return !switcher()->is_thumbnail_refresh_running_for_testing(); }));
  const int attempts_after_stop = switcher()->thumbnail_refresh_attempts_for_testing();
  base::RunLoop loop;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, loop.QuitClosure(), base::Milliseconds(300));
  loop.Run();
  EXPECT_EQ(attempts_after_stop,
            switcher()->thumbnail_refresh_attempts_for_testing());
}

// SP-03 (spaces layout spec §3): an ordinary hidden Space is never woken for a
// background capture; its last captured frame stays in the cache.
IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest,
                       OrdinaryHiddenSpaceIsNotCapturedInBackground) {
  BrowserWindowInterface* first = browser();
  BrowserWindowInterface* second = CreateSpace(first->GetProfile());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return !first->GetWindow()->IsVisible(); }));
  ASSERT_FALSE(switcher()->IsKeptLive(first));
  ASSERT_FALSE(switcher()->IsKeptLive(second));
  ASSERT_TRUE(content::ExecJs(
      first->GetTabStripModel()->GetActiveWebContents(),
      "document.body.style.background = 'red';"));

  // Give the refresh machinery several chances to run; nothing may fire.
  switcher()->SetThumbnailRefreshIntervalForTesting(base::Milliseconds(50));
  base::RunLoop loop;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, loop.QuitClosure(), base::Milliseconds(500));
  loop.Run();

  EXPECT_EQ(0, switcher()->thumbnail_refresh_attempts_for_testing());
  EXPECT_FALSE(switcher()->is_thumbnail_refresh_running_for_testing());
  EXPECT_FALSE(switcher()->IsKeptLive(first));
}

// SP-03 (spaces layout spec §3): switching to a hidden Space while its
// background thumbnail capture is still in flight must leave the now visible
// window's compositor visible. The Space stops being kept live exactly when
// it becomes on-screen, and the capture-abort path may only park a hidden
// window's compositor - otherwise the freshly shown Space stays blank, with
// nothing left to re-wake it.
IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest,
                       SwitchToSpaceMidCaptureKeepsCompositorVisible) {
  BrowserWindowInterface* agent = browser();
  switcher()->SetKeepLiveCallback(base::BindRepeating(
      [](BrowserWindowInterface* agent_space, BrowserWindowInterface* window) {
        return window == agent_space;
      },
      base::Unretained(agent)));
  CreateSpace(agent->GetProfile());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return !agent->GetWindow()->IsVisible(); }));
  ASSERT_TRUE(switcher()->IsKeptLive(agent));

  ui::Compositor* compositor =
      view_for(agent)->GetWidget()->GetLayer()->GetCompositor();
  ASSERT_TRUE(compositor);
  // Hiding the Space parked its compositor (a background capture wakes it,
  // but none has started here with the default 30 s interval).
  ASSERT_TRUE(base::test::RunUntil([&] { return !compositor->IsVisible(); }));

  // Mark a capture in flight the way RefreshThumbnail does between waking the
  // compositor and the frame arriving, then adopt the Space mid-capture.
  switcher()->SetThumbnailCaptureInFlightForTesting(agent, true);
  ASSERT_TRUE(switcher()->is_thumbnail_capture_in_flight_for_testing(agent));
  switcher()->SwitchTo(agent);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return switcher()->visible_space() == agent; }));
  EXPECT_TRUE(agent->GetWindow()->IsVisible());
  EXPECT_TRUE(base::test::RunUntil([&] { return compositor->IsVisible(); }));
  // The aborted capture cleared the in-flight marker; the visible Space keeps
  // painting.
  EXPECT_FALSE(switcher()->is_thumbnail_capture_in_flight_for_testing(agent));
}

// SP-03 (spaces layout spec §5): ⌘⇧W / Ctrl+Shift+W on a Space window with
// more than one tab asks first. Declining keeps the Space; accepting closes it
// and reveals the most recently used remaining Space.
IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest,
                       CloseWindowCommandConfirmsMultiTabSpace) {
  BrowserWindowInterface* a = browser();
  ASSERT_TRUE(AddTabAtIndexToBrowser(a, 1, GURL("about:blank"),
                                     ui::PAGE_TRANSITION_TYPED));
  ASSERT_EQ(2, a->GetTabStripModel()->count());
  BrowserWindowInterface* b = CreateSpace(a->GetProfile());
  switcher()->SwitchTo(a);
  ASSERT_TRUE(
      base::test::RunUntil([&] { return switcher()->visible_space() == a; }));

  // Declining keeps the Space open.
  switcher()->SetCloseConfirmationResponseForTesting(false);
  EXPECT_TRUE(chrome::ExecuteCommand(a, IDC_CLOSE_WINDOW));
  EXPECT_EQ(1, switcher()->close_confirmation_count_for_testing());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return switcher()->GetSpaces().size() == 2u; }));
  EXPECT_EQ(a, switcher()->visible_space());
  EXPECT_EQ(2, a->GetTabStripModel()->count());

  // Accepting closes the Space and reveals the most recently used one.
  switcher()->SetCloseConfirmationResponseForTesting(true);
  EXPECT_TRUE(chrome::ExecuteCommand(a, IDC_CLOSE_WINDOW));
  EXPECT_EQ(2, switcher()->close_confirmation_count_for_testing());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return switcher()->GetSpaces().size() == 1u; }));
  EXPECT_EQ(b, switcher()->visible_space());
  EXPECT_TRUE(base::test::RunUntil([&] { return b->GetWindow()->IsVisible(); }));
  EXPECT_TRUE(base::test::RunUntil([&] { return VisibleSpaceCount() == 1; }));
}

// SP-03 (spaces layout spec §5): a one-tab Space closes without asking, even
// when the confirmation would decline.
IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest,
                       CloseWindowCommandClosesSingleTabSpaceDirectly) {
  BrowserWindowInterface* a = browser();
  ASSERT_EQ(1, a->GetTabStripModel()->count());
  BrowserWindowInterface* b = CreateSpace(a->GetProfile());
  switcher()->SwitchTo(a);
  ASSERT_TRUE(
      base::test::RunUntil([&] { return switcher()->visible_space() == a; }));

  switcher()->SetCloseConfirmationResponseForTesting(false);
  EXPECT_TRUE(chrome::ExecuteCommand(a, IDC_CLOSE_WINDOW));
  EXPECT_EQ(0, switcher()->close_confirmation_count_for_testing());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return switcher()->GetSpaces().size() == 1u; }));
  EXPECT_EQ(b, switcher()->visible_space());
  EXPECT_TRUE(base::test::RunUntil([&] { return b->GetWindow()->IsVisible(); }));
}

// SP-04 (spaces layout spec unconfirmed defaults "drag to reorder"): in edit
// mode Ctrl/Cmd+Shift+Left/Right on a focused tile reorders the overview and
// the Alt+S cycle order, and "+" stays last.
IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest, EditModeKeyboardReorder) {
  BrowserWindowInterface* a = browser();
  BrowserWindowInterface* b = CreateSpace(a->GetProfile());
  BrowserWindowInterface* c = CreateSpace(a->GetProfile());
  switcher()->SwitchTo(a);
  ASSERT_TRUE(
      base::test::RunUntil([&] { return switcher()->visible_space() == a; }));

  SpaceOverviewView* overview = OpenOverview(a);
  ASSERT_TRUE(overview);
  ASSERT_EQ(3u, overview->tile_count_for_testing());
  EXPECT_EQ(a, overview->tile_window_for_testing(0));
  EXPECT_EQ(b, overview->tile_window_for_testing(1));
  EXPECT_EQ(c, overview->tile_window_for_testing(2));

  overview->SetEditMode(true);
  ::views::View* tile = overview->tile_view_for_testing(0);
  ASSERT_TRUE(tile);
  // On Wayland a newly mapped Space receives activation asynchronously.
  ASSERT_TRUE(base::test::RunUntil([&] { return tile->GetWidget()->IsActive(); }));
  tile->RequestFocus();
  ASSERT_TRUE(tile->HasFocus());
  PauseForRecording();

  // Ctrl+Shift+Right moves the focused tile after b: [a,b,c] -> [b,a,c].
  EXPECT_TRUE(tile->OnKeyPressed(
      ui::KeyEvent(ui::EventType::kKeyPressed, ui::VKEY_RIGHT,
                   ui::EF_CONTROL_DOWN | ui::EF_SHIFT_DOWN)));
  EXPECT_EQ(b, overview->tile_window_for_testing(0));
  EXPECT_EQ(a, overview->tile_window_for_testing(1));
  EXPECT_EQ(c, overview->tile_window_for_testing(2));
  EXPECT_EQ(b, switcher()->GetSpaces()[0]);
  EXPECT_EQ(a, switcher()->GetSpaces()[1]);
  // The "+" tile stays the last grid child.
  ASSERT_TRUE(overview->add_tile_for_testing());
  EXPECT_EQ(overview->add_tile_for_testing(),
            overview->add_tile_for_testing()->parent()->children().back());
  // Keyboard repeat keeps working on the moved tile.
  EXPECT_TRUE(tile->HasFocus());
  PauseForRecording();

  // Alt+S cycles in the new order: from a (index 1) the next is c (index 2).
  ASSERT_TRUE(view_for(a)->HandleSpaceLayoutAccelerator(
      ui::Accelerator(ui::VKEY_S, ui::EF_ALT_DOWN)));
  overview = view_for(a)->spaces_overview_for_testing();
  ASSERT_TRUE(overview);
  EXPECT_EQ(2u, overview->highlighted_index_for_testing());
  // Releasing Alt switches to the highlighted Space (c).
  overview->OnKeyReleased(
      ui::KeyEvent(ui::EventType::kKeyReleased, ui::VKEY_MENU, ui::EF_NONE));
  WaitForOverviewClosed(a);
  ASSERT_TRUE(
      base::test::RunUntil([&] { return switcher()->visible_space() == c; }));

  // Ctrl+Shift+Left on a focused tile moves it back to first. Switch back to a
  // (the release above moved to c) and the order is now [b,a,c], so a is the
  // tile at index 1.
  switcher()->SwitchTo(a);
  ASSERT_TRUE(
      base::test::RunUntil([&] { return switcher()->visible_space() == a; }));
  overview = OpenOverview(a);
  ASSERT_TRUE(overview);
  overview->SetEditMode(true);
  ::views::View* moved = overview->tile_view_for_testing(1);
  ASSERT_EQ(a, overview->tile_window_for_testing(1));
  moved->RequestFocus();
  EXPECT_TRUE(moved->OnKeyPressed(
      ui::KeyEvent(ui::EventType::kKeyPressed, ui::VKEY_LEFT,
                   ui::EF_CONTROL_DOWN | ui::EF_SHIFT_DOWN)));
  EXPECT_EQ(a, overview->tile_window_for_testing(0));
  EXPECT_EQ(b, overview->tile_window_for_testing(1));
  EXPECT_EQ(a, switcher()->GetSpaces()[0]);
}

// SP-04: dragging a tile in edit mode reorders it (view-level mouse events),
// and the drag does nothing outside edit mode.
IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest, EditModeDragReorder) {
  BrowserWindowInterface* a = browser();
  BrowserWindowInterface* b = CreateSpace(a->GetProfile());
  BrowserWindowInterface* c = CreateSpace(a->GetProfile());
  switcher()->SwitchTo(a);
  ASSERT_TRUE(
      base::test::RunUntil([&] { return switcher()->visible_space() == a; }));

  SpaceOverviewView* overview = OpenOverview(a);
  ASSERT_TRUE(overview);
  ASSERT_EQ(3u, overview->tile_count_for_testing());
  view_for(a)->GetWidget()->LayoutRootViewIfNecessary();

  auto send_drag = [](::views::View* tile, ::views::View* target_tile,
                      bool release) {
    const gfx::Point target_in_target = target_tile->bounds().CenterPoint();
    const gfx::Point target_in_tile =
        target_in_target - tile->bounds().OffsetFromOrigin();
    const gfx::Point root = tile->GetBoundsInScreen().CenterPoint();
    ui::MouseEvent press(ui::EventType::kMousePressed, target_in_tile, root,
                         base::TimeTicks::Now(), ui::EF_LEFT_MOUSE_BUTTON,
                         ui::EF_LEFT_MOUSE_BUTTON);
    tile->OnMousePressed(press);
    ui::MouseEvent dragged(ui::EventType::kMouseDragged, target_in_tile, root,
                           base::TimeTicks::Now(), ui::EF_LEFT_MOUSE_BUTTON,
                           ui::EF_LEFT_MOUSE_BUTTON);
    tile->OnMouseDragged(dragged);
    if (release) {
      ui::MouseEvent released(ui::EventType::kMouseReleased, target_in_tile,
                              root, base::TimeTicks::Now(),
                              ui::EF_LEFT_MOUSE_BUTTON,
                              ui::EF_LEFT_MOUSE_BUTTON);
      tile->OnMouseReleased(released);
    } else {
      // Without a release (the negative case below) a real drag would also
      // end through capture loss.
      tile->OnMouseCaptureLost();
    }
  };

  // Outside edit mode the same drag leaves the order alone.
  send_drag(overview->tile_view_for_testing(0),
            overview->tile_view_for_testing(1), /*release=*/false);
  EXPECT_EQ(a, overview->tile_window_for_testing(0));
  EXPECT_EQ(b, overview->tile_window_for_testing(1));

  overview->SetEditMode(true);
  view_for(a)->GetWidget()->LayoutRootViewIfNecessary();
  ::views::View* dragged = overview->tile_view_for_testing(0);
  ASSERT_TRUE(dragged);
  send_drag(dragged, overview->tile_view_for_testing(1), /*release=*/true);

  // [a,b,c] -> [b,a,c] in the overview and the Alt+S order; "+" stays last.
  EXPECT_EQ(b, overview->tile_window_for_testing(0));
  EXPECT_EQ(a, overview->tile_window_for_testing(1));
  EXPECT_EQ(c, overview->tile_window_for_testing(2));
  EXPECT_EQ(b, switcher()->GetSpaces()[0]);
  EXPECT_EQ(a, switcher()->GetSpaces()[1]);
  EXPECT_EQ(c, switcher()->GetSpaces()[2]);
  EXPECT_EQ(overview->add_tile_for_testing(),
            overview->add_tile_for_testing()->parent()->children().back());
  PauseForRecording();
}

// SP-04 (spaces layout spec §5): dropping a dragged tab on another Space's tile
// moves the tab (same profile, detach/insert). The current Space's tile, the
// "+" tile and a non-http(s) tab are not drop targets.
IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest,
                       OverviewTileDropMovesTabBetweenSpaces) {
  BrowserWindowInterface* a = browser();
  ASSERT_TRUE(embedded_test_server()->Start());
  ASSERT_TRUE(AddTabAtIndexToBrowser(a, 1, GURL("about:blank"),
                                     ui::PAGE_TRANSITION_TYPED));
  TabStripModel* a_tabs = a->GetTabStripModel();
  ASSERT_EQ(2, a_tabs->count());
  content::WebContents* moved = a_tabs->GetWebContentsAt(1);
  const GURL url = embedded_test_server()->GetURL("/title1.html");
  ASSERT_TRUE(content::NavigateToURL(moved, url));

  BrowserWindowInterface* b = CreateSpace(a->GetProfile());
  switcher()->SwitchTo(a);
  ASSERT_TRUE(
      base::test::RunUntil([&] { return switcher()->visible_space() == a; }));
  SpaceOverviewView* overview = OpenOverview(a);
  ASSERT_TRUE(overview);
  view_for(a)->GetWidget()->LayoutRootViewIfNecessary();

  ASSERT_EQ(b,
            overview->GetTileWindowAtPointInScreen(TileCenterInScreen(overview, 1)));
  DragSessionData session = MakeSingleTabDragSession(a, moved);
  TestSpaceTabDragController drag(
      session, view_for(a)->tab_strip_view()->GetDragContext());

  // The current Space's own tile is not a drop target.
  TabDragTarget* own =
      overview->GetTabDragTarget(TileCenterInScreen(overview, 0));
  ASSERT_TRUE(own);
  EXPECT_EQ(drag.GetAttachedContext(),
            own->OnTabDragUpdated(drag, TileCenterInScreen(overview, 0)));
  EXPECT_FALSE(own->CanDropTab());
  own->HandleTabDrop(drag);
  EXPECT_EQ(2, a_tabs->count());

  // The "+" tile is not a drop target.
  EXPECT_EQ(nullptr, overview->GetTileWindowAtPointInScreen(
                         overview->add_tile_for_testing()
                             ->GetBoundsInScreen()
                             .CenterPoint()));

  // A non-http(s) tab is not a drop target either: the tile keeps the dragged
  // tab attached but refuses the drop, and the tab stays where it is.
  content::WebContents* plain = a_tabs->GetWebContentsAt(0);
  ASSERT_FALSE(plain->GetLastCommittedURL().SchemeIsHTTPOrHTTPS());
  DragSessionData plain_session = MakeSingleTabDragSession(a, plain);
  TestSpaceTabDragController plain_drag(
      plain_session, view_for(a)->tab_strip_view()->GetDragContext());
  TabDragTarget* plain_target =
      overview->GetTabDragTarget(TileCenterInScreen(overview, 1));
  ASSERT_TRUE(plain_target);
  EXPECT_EQ(plain_drag.GetAttachedContext(),
            plain_target->OnTabDragUpdated(plain_drag,
                                           TileCenterInScreen(overview, 1)));
  EXPECT_FALSE(plain_target->CanDropTab());
  plain_target->HandleTabDrop(plain_drag);
  EXPECT_EQ(2, a_tabs->count());

  // The other Space's tile accepts the drop and the tab moves there.
  TabDragTarget* target =
      overview->GetTabDragTarget(TileCenterInScreen(overview, 1));
  ASSERT_TRUE(target);
  ASSERT_EQ(drag.GetAttachedContext(),
            target->OnTabDragUpdated(drag, TileCenterInScreen(overview, 1)));
  ASSERT_TRUE(target->CanDropTab());
  target->HandleTabDrop(drag);

  TabStripModel* b_tabs = b->GetTabStripModel();
  ASSERT_TRUE(base::test::RunUntil([&] {
    return b_tabs->GetIndexOfWebContents(moved) != TabStripModel::kNoTab;
  }));
  EXPECT_EQ(1, a_tabs->count());
  EXPECT_EQ(2, b_tabs->count());
  EXPECT_EQ(url, moved->GetLastCommittedURL());
  EXPECT_EQ(2u, switcher()->GetSpaces().size());
  EXPECT_TRUE(base::test::RunUntil([&] { return VisibleSpaceCount() == 1; }));
  PauseForRecording();
}

// SP-04 (spaces layout spec §5): a tab dropped on a Space of another profile
// goes through the URL-only transfer: the target reopens the address and the
// source tab stays open until the target confirms the page.
IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest,
                       OverviewTileDropTransfersTabAcrossProfiles) {
  BrowserWindowInterface* a = browser();
  ProfileManager* profile_manager = g_browser_process->profile_manager();
  base::FilePath path = profile_manager->GenerateNextProfileDirectoryPath();
  Profile& work = profiles::testing::CreateProfileSync(profile_manager, path);

  ASSERT_TRUE(embedded_test_server()->Start());
  ASSERT_TRUE(AddTabAtIndexToBrowser(a, 1, GURL("about:blank"),
                                     ui::PAGE_TRANSITION_TYPED));
  TabStripModel* a_tabs = a->GetTabStripModel();
  ASSERT_EQ(2, a_tabs->count());
  content::WebContents* moved = a_tabs->GetWebContentsAt(1);
  const GURL url = embedded_test_server()->GetURL("/title1.html");
  ASSERT_TRUE(content::NavigateToURL(moved, url));

  BrowserWindowInterface* b = CreateSpace(&work);
  switcher()->SwitchTo(a);
  ASSERT_TRUE(
      base::test::RunUntil([&] { return switcher()->visible_space() == a; }));
  SpaceOverviewView* overview = OpenOverview(a);
  ASSERT_TRUE(overview);
  view_for(a)->GetWidget()->LayoutRootViewIfNecessary();
  ASSERT_EQ(b,
            overview->GetTileWindowAtPointInScreen(TileCenterInScreen(overview, 1)));

  DragSessionData session = MakeSingleTabDragSession(a, moved);
  TestSpaceTabDragController drag(
      session, view_for(a)->tab_strip_view()->GetDragContext());
  TabDragTarget* target =
      overview->GetTabDragTarget(TileCenterInScreen(overview, 1));
  ASSERT_TRUE(target);
  ASSERT_EQ(drag.GetAttachedContext(),
            target->OnTabDragUpdated(drag, TileCenterInScreen(overview, 1)));
  ASSERT_TRUE(target->CanDropTab());
  target->HandleTabDrop(drag);

  // The transfer request is issued: the target Space gains a reopened tab
  // synchronously. The source tab is still open because the target has not
  // confirmed the page yet (its navigation commits asynchronously).
  TabStripModel* b_tabs = b->GetTabStripModel();
  ASSERT_EQ(2, b_tabs->count());
  EXPECT_EQ(2, a_tabs->count());
  // The synthetic drag session ends here; drop its references to the source
  // tab before the confirmed transfer closes (and destroys) them.
  session.tab_drag_data_.front().attached_view = nullptr;
  session.tab_drag_data_.front().contents = nullptr;
  // Once the target commits the transferred URL, the source tab closes.
  ASSERT_TRUE(base::test::RunUntil([&] {
    content::WebContents* reopened = b_tabs->GetActiveWebContents();
    return reopened && reopened->GetLastCommittedURL() == url;
  }));
  ASSERT_TRUE(base::test::RunUntil([&] { return a_tabs->count() == 1; }));
  EXPECT_TRUE(base::test::RunUntil([&] { return VisibleSpaceCount() == 1; }));
  PauseForRecording();
}

// SP-04 review: a destination that commits an error page keeps the transferred
// URL as its last committed URL, but the page did not load. That is not a
// confirmation of the transfer, so the source tab must stay open.
IN_PROC_BROWSER_TEST_F(
    SpaceLayoutBrowserTest,
    OverviewTileDropTransferDestinationErrorPageKeepsSourceOpen) {
  BrowserWindowInterface* a = browser();
  ASSERT_TRUE(embedded_test_server()->Start());
  const GURL url = embedded_test_server()->GetURL("/title1.html");
  content::WebContents* moved = AddNavigatedTab(a, url);

  BrowserWindowInterface* b = CreateSpace(CreateSecondProfile());
  // The destination's request for the transferred URL fails with a network
  // error, so it commits an error page for the same URL.
  std::unique_ptr<content::URLLoaderInterceptor> fail_request =
      content::URLLoaderInterceptor::SetupRequestFailForURL(
          url, net::ERR_CONNECTION_REFUSED);
  TabStripModel* b_tabs = DropTransferredTab(a, b, moved, 1);

  ASSERT_EQ(2, b_tabs->count());
  ASSERT_TRUE(base::test::RunUntil([&] {
    content::WebContents* reopened = b_tabs->GetActiveWebContents();
    return reopened && reopened->GetLastCommittedURL() == url;
  }));
  PumpTasks();
  EXPECT_EQ(2, a->GetTabStripModel()->count());
  PumpTasks();
  EXPECT_EQ(2, a->GetTabStripModel()->count());
  PauseForRecording();
}

// SP-04 review: a 4xx/5xx page commits normally with the transferred URL and
// is not an error page, but it is not a working page either: the source tab
// stays open.
IN_PROC_BROWSER_TEST_F(
    SpaceLayoutBrowserTest,
    OverviewTileDropTransferDestinationHttpErrorKeepsSourceOpen) {
  BrowserWindowInterface* a = browser();
  ASSERT_TRUE(embedded_test_server()->Start());
  const GURL url = embedded_test_server()->GetURL("/title1.html");
  content::WebContents* moved = AddNavigatedTab(a, url);

  BrowserWindowInterface* b = CreateSpace(CreateSecondProfile());
  content::URLLoaderInterceptor http_error(base::BindRepeating(
      [](const GURL& failing,
         content::URLLoaderInterceptor::RequestParams* params) {
        if (params->url_request.url != failing) {
          return false;
        }
        content::URLLoaderInterceptor::WriteResponse(
            "HTTP/1.1 500 Internal Server Error\n"
            "Content-Type: text/html\n\n",
            "<html><body>server error</body></html>", params->client.get());
        return true;
      },
      url));
  TabStripModel* b_tabs = DropTransferredTab(a, b, moved, 1);

  ASSERT_EQ(2, b_tabs->count());
  ASSERT_TRUE(base::test::RunUntil([&] {
    content::WebContents* reopened = b_tabs->GetActiveWebContents();
    return reopened && reopened->GetLastCommittedURL() == url;
  }));
  PumpTasks();
  EXPECT_EQ(2, a->GetTabStripModel()->count());
  PauseForRecording();
}

// SP-04 review: a destination that navigates elsewhere before its transferred
// navigation commits is not a confirmation, so the source tab stays open.
IN_PROC_BROWSER_TEST_F(
    SpaceLayoutBrowserTest,
    OverviewTileDropTransferDestinationNavigatesAwayKeepsSourceOpen) {
  BrowserWindowInterface* a = browser();
  net::test_server::ControllableHttpResponse source_load(
      embedded_test_server(), "/title1.html");
  net::test_server::ControllableHttpResponse destination_load(
      embedded_test_server(), "/title1.html");
  ASSERT_TRUE(embedded_test_server()->Start());
  const GURL url = embedded_test_server()->GetURL("/title1.html");
  ASSERT_TRUE(AddTabAtIndexToBrowser(a, 1, GURL("about:blank"),
                                     ui::PAGE_TRANSITION_TYPED));
  TabStripModel* a_tabs = a->GetTabStripModel();
  ASSERT_EQ(2, a_tabs->count());
  content::WebContents* moved = a_tabs->GetWebContentsAt(1);
  LoadSourceThroughControlledResponse(moved, &source_load, url);

  BrowserWindowInterface* b = CreateSpace(CreateSecondProfile());
  TabStripModel* b_tabs = DropTransferredTab(a, b, moved, 1);
  ASSERT_EQ(2, b_tabs->count());
  // The destination's request for the transferred URL is in flight (held);
  // cancelling it and navigating the tab elsewhere commits another URL, which
  // is not a confirmation.
  destination_load.WaitForRequest();
  content::WebContents* destination = b_tabs->GetActiveWebContents();
  destination->Stop();
  ASSERT_TRUE(content::NavigateToURL(
      destination, embedded_test_server()->GetURL("/title2.html")));
  PumpTasks();
  EXPECT_EQ(2, a_tabs->count());
  EXPECT_EQ(2, b_tabs->count());
  PauseForRecording();
}

// SP-04 review: the destination tab destroyed while its transferred navigation
// is still in flight is not a confirmation, so the source tab stays open.
IN_PROC_BROWSER_TEST_F(
    SpaceLayoutBrowserTest,
    OverviewTileDropTransferDestinationDestroyedKeepsSourceOpen) {
  BrowserWindowInterface* a = browser();
  net::test_server::ControllableHttpResponse source_load(
      embedded_test_server(), "/title1.html");
  net::test_server::ControllableHttpResponse destination_load(
      embedded_test_server(), "/title1.html");
  ASSERT_TRUE(embedded_test_server()->Start());
  const GURL url = embedded_test_server()->GetURL("/title1.html");
  ASSERT_TRUE(AddTabAtIndexToBrowser(a, 1, GURL("about:blank"),
                                     ui::PAGE_TRANSITION_TYPED));
  TabStripModel* a_tabs = a->GetTabStripModel();
  ASSERT_EQ(2, a_tabs->count());
  content::WebContents* moved = a_tabs->GetWebContentsAt(1);
  LoadSourceThroughControlledResponse(moved, &source_load, url);

  BrowserWindowInterface* b = CreateSpace(CreateSecondProfile());
  TabStripModel* b_tabs = DropTransferredTab(a, b, moved, 1);
  ASSERT_EQ(2, b_tabs->count());
  // Destroy the destination tab while its transfer navigation is in flight.
  destination_load.WaitForRequest();
  content::WebContents* reopened = b_tabs->GetActiveWebContents();
  ASSERT_TRUE(reopened);
  b_tabs->CloseWebContentsAt(b_tabs->GetIndexOfWebContents(reopened),
                             TabCloseTypes::CLOSE_CREATE_HISTORICAL_TAB);
  ASSERT_TRUE(base::test::RunUntil([&] { return b_tabs->count() == 1; }));
  PumpTasks();
  EXPECT_EQ(2, a_tabs->count());
  PauseForRecording();
}

// SP-04 review: the source tab changed since the drop, so even a confirmed
// transfer must not close it.
IN_PROC_BROWSER_TEST_F(
    SpaceLayoutBrowserTest,
    OverviewTileDropTransferSourceChangedKeepsSourceOpen) {
  BrowserWindowInterface* a = browser();
  net::test_server::ControllableHttpResponse source_load(
      embedded_test_server(), "/title1.html");
  net::test_server::ControllableHttpResponse destination_load(
      embedded_test_server(), "/title1.html");
  ASSERT_TRUE(embedded_test_server()->Start());
  const GURL url = embedded_test_server()->GetURL("/title1.html");
  const GURL other = embedded_test_server()->GetURL("/title2.html");
  ASSERT_TRUE(AddTabAtIndexToBrowser(a, 1, GURL("about:blank"),
                                     ui::PAGE_TRANSITION_TYPED));
  TabStripModel* a_tabs = a->GetTabStripModel();
  ASSERT_EQ(2, a_tabs->count());
  content::WebContents* moved = a_tabs->GetWebContentsAt(1);
  LoadSourceThroughControlledResponse(moved, &source_load, url);

  BrowserWindowInterface* b = CreateSpace(CreateSecondProfile());
  TabStripModel* b_tabs = DropTransferredTab(a, b, moved, 1);
  ASSERT_EQ(2, b_tabs->count());
  // Hold the destination's request, move the source tab on, then let the
  // destination confirm the transferred URL.
  destination_load.WaitForRequest();
  ASSERT_TRUE(content::NavigateToURL(moved, other));
  ASSERT_EQ(other, moved->GetLastCommittedURL());
  destination_load.Send(net::HTTP_OK, "text/html",
                        "<html><body>destination</body></html>");
  destination_load.Done();
  ASSERT_TRUE(base::test::RunUntil([&] {
    content::WebContents* reopened = b_tabs->GetActiveWebContents();
    return reopened && reopened->GetLastCommittedURL() == url;
  }));
  PumpTasks();
  EXPECT_EQ(2, a_tabs->count());
  EXPECT_EQ(2, b_tabs->count());
  PauseForRecording();
}

// ---------------------------------------------------------------------------
// QA-05: the first launch of a user data dir opens the Cloud Chromium landing
// page (chrome/browser/cloud_chrome/first_run_landing.h) as the first tab of a
// normal window; later launches of the same user data dir do not.

namespace {

// Runs one browser launch through the real startup-tab machinery, the way a
// fresh process launch would, and returns the window it opened.
BrowserWindowInterface* RunStartupLaunch(
    BrowserWindowInterface* existing_window,
    chrome::startup::IsFirstRun is_first_run) {
  StartupBrowserCreator browser_creator;
  base::CommandLine launch_command_line(base::CommandLine::NO_PROGRAM);
  StartupBrowserCreatorImpl launch(base::FilePath(), launch_command_line,
                                   &browser_creator, is_first_run);
  launch.Launch(existing_window->GetProfile(),
                chrome::startup::IsProcessStartup::kYes,
                /*restore_tabbed_browser=*/true);
  return ui_test_utils::GetBrowserNotInSet({existing_window});
}

// Re-reads the first-run sentinel/switch state for a simulated launch. The
// sentinel lookup does blocking file IO, which a browser test body must wrap.
void ResetFirstRunStateForSimulatedLaunch() {
  base::ScopedAllowBlockingForTesting allow_blocking;
  first_run::ResetCachedSentinelDataForTesting();
}

// Warms and reports the first-run state for the next simulated launch. The
// cache is populated here, in an allow-blocking scope, so the launch itself
// stays free of blocking IO.
bool IsSimulatedLaunchFirstRun() {
  base::ScopedAllowBlockingForTesting allow_blocking;
  return first_run::IsChromeFirstRun();
}

}  // namespace

IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest,
                       FirstRunOpensLandingPageAsFirstTab) {
  ASSERT_TRUE(embedded_test_server()->Start());
  const GURL landing =
      embedded_test_server()->GetURL("/first-run-landing.html");
  base::CommandLine* command_line = base::CommandLine::ForCurrentProcess();
  // Force the first run the way the upstream first-run tests do
  // (--force-first-run) and point the landing tab at the embedded test server
  // so the test needs no network. The override also opts this forced run into
  // the landing page, which --force-first-run alone suppresses.
  command_line->AppendSwitch(switches::kForceFirstRun);
  command_line->AppendSwitchASCII(switches::kCloudChromeFirstRunUrl,
                                  landing.spec());
  ResetFirstRunStateForSimulatedLaunch();
  ASSERT_TRUE(IsSimulatedLaunchFirstRun());

  BrowserWindowInterface* launched =
      RunStartupLaunch(browser(), chrome::startup::IsFirstRun::kYes);
  ASSERT_TRUE(launched);
  EXPECT_EQ(BrowserWindowInterface::TYPE_NORMAL, launched->GetType());
  TabStripModel* tabs = launched->GetTabStripModel();
  ASSERT_EQ(1, tabs->count());
  EXPECT_EQ(landing, tabs->GetWebContentsAt(0)->GetVisibleURL());

  // Restore the test harness state.
  command_line->RemoveSwitch(switches::kForceFirstRun);
  command_line->RemoveSwitch(switches::kCloudChromeFirstRunUrl);
  ResetFirstRunStateForSimulatedLaunch();
}

// The landing page is shown once per user data dir: the first launch records
// the first-run sentinel and a second launch must not open the page again.
// PRE_ and the paired test share the test user data dir.
IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest,
                       PRE_SecondLaunchKeepsLandingPageClosed) {
  ASSERT_TRUE(embedded_test_server()->Start());
  const GURL landing =
      embedded_test_server()->GetURL("/first-run-landing.html");
  base::CommandLine* command_line = base::CommandLine::ForCurrentProcess();
  command_line->AppendSwitch(switches::kForceFirstRun);
  command_line->AppendSwitchASCII(switches::kCloudChromeFirstRunUrl,
                                  landing.spec());
  ResetFirstRunStateForSimulatedLaunch();
  ASSERT_TRUE(IsSimulatedLaunchFirstRun());
  // The first launch itself records the sentinel, as the browser main does
  // (ChromeBrowserMainParts: first_run::CreateSentinelIfNeeded()).
  {
    base::ScopedAllowBlockingForTesting allow_blocking;
    first_run::CreateSentinelIfNeeded();
  }

  BrowserWindowInterface* launched =
      RunStartupLaunch(browser(), chrome::startup::IsFirstRun::kYes);
  ASSERT_TRUE(launched);
  TabStripModel* tabs = launched->GetTabStripModel();
  ASSERT_EQ(1, tabs->count());
  EXPECT_EQ(landing, tabs->GetWebContentsAt(0)->GetVisibleURL());

  command_line->RemoveSwitch(switches::kForceFirstRun);
  command_line->RemoveSwitch(switches::kCloudChromeFirstRunUrl);
  ResetFirstRunStateForSimulatedLaunch();
}

IN_PROC_BROWSER_TEST_F(SpaceLayoutBrowserTest,
                       SecondLaunchKeepsLandingPageClosed) {
  ASSERT_TRUE(embedded_test_server()->Start());
  const GURL landing =
      embedded_test_server()->GetURL("/first-run-landing.html");
  base::CommandLine* command_line = base::CommandLine::ForCurrentProcess();
  // Keep the override pointed at the test server so a failure never touches
  // the network; the landing page must simply not open.
  command_line->AppendSwitchASCII(switches::kCloudChromeFirstRunUrl,
                                  landing.spec());
  // The PRE_ launch created the first-run sentinel: this is a later launch.
  ResetFirstRunStateForSimulatedLaunch();
  ASSERT_FALSE(IsSimulatedLaunchFirstRun());

  BrowserWindowInterface* launched =
      RunStartupLaunch(browser(), chrome::startup::IsFirstRun::kNo);
  ASSERT_TRUE(launched);
  TabStripModel* tabs = launched->GetTabStripModel();
  ASSERT_EQ(1, tabs->count());
  EXPECT_NE(landing, tabs->GetWebContentsAt(0)->GetVisibleURL());
  command_line->RemoveSwitch(switches::kCloudChromeFirstRunUrl);
}

}  // namespace cloud_chrome::spaces
