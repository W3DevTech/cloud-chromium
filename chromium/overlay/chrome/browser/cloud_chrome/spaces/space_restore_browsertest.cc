// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Browser tests for per-Space sidebar state and restart restore in the Cloud
// Chromium Space layout (Labs -> Cloud browsing).
//
// Each feature runs as a PRE_/main pair. The PRE_ test configures Spaces and
// leaves the profile so the next test's startup restores the session ("Continue
// where you left off", SessionStartupPref::LAST). The main test inspects the
// restored windows. Only the Space layout is covered here; Labs off stays stock
// Chromium (see space_layout_browsertest.cc).

#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "base/command_line.h"
#include "base/test/run_until.h"
#include "base/test/test_future.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/onboarding/space_setup.h"
#include "chrome/browser/cloud_chrome/spaces/space_registry.h"
#include "chrome/browser/ui/browser_live_tab_context.h"
#include "chrome/test/base/ui_test_utils.h"
#include "components/sessions/core/session_types.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "chrome/browser/cloud_chrome/spaces/space_window_switcher.h"
#include "chrome/browser/global_features.h"
#include "chrome/browser/prefs/session_startup_pref.h"
#include "chrome/browser/sessions/session_service_base.h"
#include "chrome/browser/sessions/session_service_factory.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/tabs/vertical_tab_strip_state.h"
#include "chrome/browser/ui/tabs/vertical_tab_strip_state_controller.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/views/frame/vertical_tab_strip_region_view.h"
#include "chrome/common/chrome_switches.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/browser_test.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/base/base_window.h"
#include "ui/base/page_transition_types.h"
#include "url/gurl.h"

namespace cloud_chrome::spaces {

namespace {

// Distinct, local URLs for the pinned tabs. chrome:// URLs need no network and
// are restored across the restart like ordinary tabs.
constexpr char kSpaceAPinOne[] = "chrome://version/";
constexpr char kSpaceAPinTwo[] = "chrome://credits/";
constexpr char kSpaceBPinOne[] = "chrome://terms/";

}  // namespace

class SpaceRestoreBrowserTest : public InProcessBrowserTest {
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

  // Makes "Continue where you left off" the startup behavior, persisted to the
  // profile so the next (main) test restores these windows.
  static void RestoreLastSessionOnRestart(Profile* profile) {
    SessionStartupPref::SetStartupPref(
        profile, SessionStartupPref(SessionStartupPref::LAST));
  }

  // Writes the pending session commands to disk. The browser process exits
  // right after a PRE_ test, and the session service writes lazily, so a Space
  // created late in the test could otherwise be missing from the saved session.
  void FlushSession(Profile* profile) {
    // A tab only enters the saved session once its first navigation has
    // committed, so a Space whose new tab page is still loading would be
    // dropped on restart.
    EXPECT_TRUE(base::test::RunUntil([&] {
      for (BrowserWindowInterface* space : switcher()->GetSpaces()) {
        TabStripModel* tabs = space->GetTabStripModel();
        for (int i = 0; i < tabs->count(); ++i) {
          content::WebContents* contents = tabs->GetWebContentsAt(i);
          if (contents->IsLoading() ||
              contents->GetController().GetLastCommittedEntry()
                  ->IsInitialEntry()) {
            return false;
          }
        }
      }
      return true;
    }));
    SessionServiceBase* service =
        SessionServiceFactory::GetForProfile(profile);
    ASSERT_TRUE(service);
    base::test::TestFuture<void> saved;
    service->SaveNow(saved.GetCallback());
    ASSERT_TRUE(saved.Wait());
  }

  static void WaitUntilSettled(SpaceWindowSwitcher* switcher,
                               size_t expected_spaces) {
    EXPECT_TRUE(base::test::RunUntil([&] {
      int visible = 0;
      for (BrowserWindowInterface* space : switcher->GetSpaces()) {
        if (space->GetWindow()->IsVisible()) {
          ++visible;
        }
      }
      return switcher->GetSpaces().size() == expected_spaces && visible == 1;
    }));
  }
};

// The Space sidebar width can be dragged only between 200 and 360 px, and the
// clamp is persisted for the Space window (spaces layout spec §1).
IN_PROC_BROWSER_TEST_F(SpaceRestoreBrowserTest, SidebarWidthClampsToSpaceBounds) {
  BrowserView* view = BrowserView::GetBrowserViewForBrowser(browser());
  VerticalTabStripRegionView* sidebar =
      view->vertical_tab_strip_region_view_for_testing();
  auto* controller = tabs::VerticalTabStripStateController::From(browser());
  ASSERT_TRUE(sidebar);
  ASSERT_TRUE(controller);
  ASSERT_TRUE(view->IsSpaceLayout());
  view->GetWidget()->LayoutRootViewIfNecessary();

  // Dragging past the maximum clamps to 360 and stays expanded.
  sidebar->OnResize(/*resize_amount=*/500, /*done_resizing=*/true);
  EXPECT_FALSE(controller->IsCollapsed());
  EXPECT_EQ(tabs::kSpaceSidebarMaxWidth, controller->GetUncollapsedWidth());

  // Dragging below the minimum (but above the collapse snap) clamps to 200.
  const int narrow_amount =
      (tabs::kSpaceSidebarMinWidth - 30) - sidebar->width();
  sidebar->OnResize(narrow_amount, /*done_resizing=*/true);
  EXPECT_FALSE(controller->IsCollapsed());
  EXPECT_EQ(tabs::kSpaceSidebarMinWidth, controller->GetUncollapsedWidth());
}

// Two Spaces with different sidebar widths and collapsed states. The widths are
// deliberately outside 200-360 so restart also proves the per-window value is
// clamped into the Space range.
IN_PROC_BROWSER_TEST_F(SpaceRestoreBrowserTest,
                       PRE_WidthAndCollapsedStateSurviveRestart) {
  RestoreLastSessionOnRestart(browser()->GetProfile());

  BrowserWindowInterface* expanded = browser();
  BrowserWindowInterface* collapsed = CreateSpace(expanded->GetProfile());

  auto* expanded_controller =
      tabs::VerticalTabStripStateController::From(expanded);
  auto* collapsed_controller =
      tabs::VerticalTabStripStateController::From(collapsed);
  ASSERT_TRUE(expanded_controller);
  ASSERT_TRUE(collapsed_controller);

  expanded_controller->SetUncollapsedWidth(500);
  collapsed_controller->SetUncollapsedWidth(150);
  collapsed_controller->RequestCollapse(true);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return collapsed_controller->IsCollapsed() &&
           expanded_controller->GetUncollapsedWidth() == 500 &&
           collapsed_controller->GetUncollapsedWidth() == 150;
  }));

  // End with the expanded Space active, so it is the one restored visible.
  switcher()->SwitchTo(expanded);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return switcher()->visible_space() == expanded && expanded->IsActive();
  }));
  ASSERT_EQ(2u, switcher()->GetSpaces().size());
  FlushSession(browser()->GetProfile());
}

IN_PROC_BROWSER_TEST_F(SpaceRestoreBrowserTest,
                       WidthAndCollapsedStateSurviveRestart) {
  WaitUntilSettled(switcher(), /*expected_spaces=*/2);

  BrowserWindowInterface* expanded = nullptr;
  BrowserWindowInterface* collapsed = nullptr;
  for (BrowserWindowInterface* space : switcher()->GetSpaces()) {
    auto* controller = tabs::VerticalTabStripStateController::From(space);
    ASSERT_TRUE(controller);
    ASSERT_TRUE(controller->IsSpaceLayout());
    if (controller->IsCollapsed()) {
      collapsed = space;
    } else {
      expanded = space;
    }
  }
  ASSERT_TRUE(expanded);
  ASSERT_TRUE(collapsed);
  ASSERT_NE(expanded, collapsed);

  // Each Space restored its own width, clamped into 200-360, and its own
  // collapsed state.
  auto* expanded_controller =
      tabs::VerticalTabStripStateController::From(expanded);
  auto* collapsed_controller =
      tabs::VerticalTabStripStateController::From(collapsed);
  EXPECT_FALSE(expanded_controller->IsCollapsed());
  EXPECT_EQ(tabs::kSpaceSidebarMaxWidth,
            expanded_controller->GetUncollapsedWidth());
  EXPECT_TRUE(collapsed_controller->IsCollapsed());
  EXPECT_EQ(tabs::kSpaceSidebarMinWidth,
            collapsed_controller->GetUncollapsedWidth());

  // The last active Space is the only visible one.
  EXPECT_EQ(expanded, switcher()->visible_space());
  EXPECT_TRUE(expanded->GetWindow()->IsVisible());
  EXPECT_FALSE(collapsed->GetWindow()->IsVisible());
}

// Every restored Space is adopted by the switcher; the last active Space is the
// visible one and the others are restored hidden (spaces layout spec §5).
IN_PROC_BROWSER_TEST_F(SpaceRestoreBrowserTest,
                       PRE_LastActiveSpaceRestoresVisible) {
  RestoreLastSessionOnRestart(browser()->GetProfile());

  BrowserWindowInterface* first = browser();
  BrowserWindowInterface* last_active = CreateSpace(first->GetProfile());

  // Visit the first Space again and then the new one, so the *second* created
  // window is the last active Space at quit. This distinguishes "last active"
  // from "first restored window".
  switcher()->SwitchTo(first);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return switcher()->visible_space() == first && first->IsActive();
  }));
  switcher()->SwitchTo(last_active);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return switcher()->visible_space() == last_active && last_active->IsActive();
  }));
  FlushSession(browser()->GetProfile());
}

IN_PROC_BROWSER_TEST_F(SpaceRestoreBrowserTest, LastActiveSpaceRestoresVisible) {
  WaitUntilSettled(switcher(), /*expected_spaces=*/2);
  std::vector<BrowserWindowInterface*> spaces = switcher()->GetSpaces();
  ASSERT_EQ(2u, spaces.size());

  // Both windows are Spaces (restored hidden ones are adopted too).
  EXPECT_TRUE(switcher()->IsSpace(spaces[0]));
  EXPECT_TRUE(switcher()->IsSpace(spaces[1]));

  // Creation order is stable across the restart: the first Space was created
  // first, the last active one second. Only the last active one is on screen.
  BrowserWindowInterface* first = spaces[0];
  BrowserWindowInterface* last_active = spaces[1];
  EXPECT_EQ(last_active, switcher()->visible_space());
  EXPECT_TRUE(last_active->GetWindow()->IsVisible());
  EXPECT_FALSE(first->GetWindow()->IsVisible());

  // The hidden Space is still a live Space: switching to it swaps windows.
  switcher()->SwitchTo(first);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return switcher()->visible_space() == first && first->IsActive();
  }));
  EXPECT_TRUE(first->GetWindow()->IsVisible());
  EXPECT_FALSE(last_active->GetWindow()->IsVisible());
  EXPECT_EQ(1, VisibleSpaceCount());
}

// Pinned tabs are per Space and survive the restart with the Space that owns
// them (spaces layout spec §1 and the acceptance checks).
IN_PROC_BROWSER_TEST_F(SpaceRestoreBrowserTest,
                       PRE_PinnedTabsPerSpaceSurviveRestart) {
  RestoreLastSessionOnRestart(browser()->GetProfile());

  BrowserWindowInterface* first = browser();
  // Two pinned tabs at the top of the first Space.
  ASSERT_TRUE(AddTabAtIndexToBrowser(first, /*index=*/0, GURL(kSpaceAPinOne),
                                     ui::PAGE_TRANSITION_TYPED));
  ASSERT_TRUE(AddTabAtIndexToBrowser(first, /*index=*/0, GURL(kSpaceAPinTwo),
                                     ui::PAGE_TRANSITION_TYPED));
  TabStripModel* first_tabs = first->GetTabStripModel();
  first_tabs->SetTabPinned(0, true);
  first_tabs->SetTabPinned(1, true);
  ASSERT_EQ(2, first_tabs->IndexOfFirstNonPinnedTab());

  BrowserWindowInterface* second = CreateSpace(first->GetProfile());
  // A different single pinned tab in the second Space.
  ASSERT_TRUE(AddTabAtIndexToBrowser(second, /*index=*/0, GURL(kSpaceBPinOne),
                                     ui::PAGE_TRANSITION_TYPED));
  second->GetTabStripModel()->SetTabPinned(0, true);
  ASSERT_EQ(1, second->GetTabStripModel()->IndexOfFirstNonPinnedTab());

  switcher()->SwitchTo(first);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return switcher()->visible_space() == first && first->IsActive();
  }));
  FlushSession(browser()->GetProfile());
}

IN_PROC_BROWSER_TEST_F(SpaceRestoreBrowserTest,
                       PinnedTabsPerSpaceSurviveRestart) {
  WaitUntilSettled(switcher(), /*expected_spaces=*/2);

  BrowserWindowInterface* first = nullptr;
  BrowserWindowInterface* second = nullptr;
  for (BrowserWindowInterface* space : switcher()->GetSpaces()) {
    TabStripModel* tabs = space->GetTabStripModel();
    ASSERT_GE(tabs->count(), 1);
    const GURL first_url = tabs->GetWebContentsAt(0)->GetURL();
    if (first_url == GURL(kSpaceAPinTwo)) {
      first = space;
    } else if (first_url == GURL(kSpaceBPinOne)) {
      second = space;
    }
  }
  ASSERT_TRUE(first);
  ASSERT_TRUE(second);
  ASSERT_NE(first, second);

  // The first Space restored both of its pins, in order, as pinned tabs.
  TabStripModel* first_tabs = first->GetTabStripModel();
  ASSERT_EQ(2, first_tabs->IndexOfFirstNonPinnedTab());
  EXPECT_EQ(GURL(kSpaceAPinTwo), first_tabs->GetWebContentsAt(0)->GetURL());
  EXPECT_EQ(GURL(kSpaceAPinOne), first_tabs->GetWebContentsAt(1)->GetURL());
  EXPECT_TRUE(first_tabs->IsTabPinned(0));
  EXPECT_TRUE(first_tabs->IsTabPinned(1));

  // The second Space restored only its own single pinned tab.
  TabStripModel* second_tabs = second->GetTabStripModel();
  ASSERT_GE(second_tabs->count(), 1);
  EXPECT_EQ(1, second_tabs->IndexOfFirstNonPinnedTab());
  EXPECT_EQ(GURL(kSpaceBPinOne), second_tabs->GetWebContentsAt(0)->GetURL());
  EXPECT_TRUE(second_tabs->IsTabPinned(0));
}

// Names given to Spaces come back with their windows.
IN_PROC_BROWSER_TEST_F(SpaceRestoreBrowserTest, PRE_SpaceNamesSurviveRestart) {
  RestoreLastSessionOnRestart(browser()->GetProfile());

  BrowserWindowInterface* first = browser();
  BrowserWindowInterface* second = CreateSpace(first->GetProfile());
  switcher()->SetName(first, u"Alpha");
  switcher()->SetName(second, u"Beta");
  switcher()->SwitchTo(first);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return switcher()->visible_space() == first && first->IsActive();
  }));
  FlushSession(browser()->GetProfile());
}

IN_PROC_BROWSER_TEST_F(SpaceRestoreBrowserTest, SpaceNamesSurviveRestart) {
  WaitUntilSettled(switcher(), /*expected_spaces=*/2);
  std::vector<BrowserWindowInterface*> spaces = switcher()->GetSpaces();
  ASSERT_EQ(2u, spaces.size());
  EXPECT_EQ(u"Alpha", switcher()->GetName(spaces[0]));
  EXPECT_EQ(u"Beta", switcher()->GetName(spaces[1]));
}

// A closed Space window that is reopened has its name again.
IN_PROC_BROWSER_TEST_F(SpaceRestoreBrowserTest, ReopenedSpaceKeepsItsName) {
  SpaceBrowserService* service =
      g_browser_process->GetFeatures()->space_browser_service();
  Profile* profile = browser()->GetProfile();
  BrowserWindowInterface* second = CreateSpace(profile);
  switcher()->SetName(second, u"Gamma");
  const std::optional<std::string> space_id =
      service->GetSpaceForWindow(second);
  ASSERT_TRUE(space_id);
  const std::map<std::string, std::string> extra_data =
      BrowserLiveTabContext::From(second)->GetExtraDataForWindow();

  CloseBrowserSynchronously(second);
  ASSERT_FALSE(service->registry()->Find(*space_id));
  ASSERT_TRUE(BrowserLiveTabContext::Create(
      profile, sessions::SessionWindow::TYPE_NORMAL, /*app_name=*/"",
      /*bounds=*/gfx::Rect(), ui::mojom::WindowShowState::kDefault,
      /*workspace=*/"", /*user_title=*/"", extra_data));
  BrowserWindowInterface* restored = nullptr;
  ASSERT_TRUE(base::test::RunUntil([&] {
    restored = service->registry()->GetBrowserWindow(*space_id);
    return restored != nullptr;
  }));
  EXPECT_EQ(u"Gamma", switcher()->GetName(restored));
}

// Spaces made by the first-run page, one with its own sign-ins, both come back
// after a quit: each profile involved reopens its last session.
IN_PROC_BROWSER_TEST_F(SpaceRestoreBrowserTest,
                       PRE_SpacesOfTwoProfilesReopen) {
  namespace mojom = cloud_chrome_onboarding::mojom;
  std::vector<mojom::SpaceRequestPtr> requests;
  requests.push_back(
      mojom::SpaceRequest::New(mojom::SpaceTemplate::kPersonal, false));
  requests.push_back(
      mojom::SpaceRequest::New(mojom::SpaceTemplate::kWork, true));
  base::test::TestFuture<std::vector<mojom::SpaceResultPtr>> results;
  onboarding::SpaceSetup::Get()->CreateSpaces(
      browser(), browser()->GetProfile(), std::move(requests),
      results.GetCallback());
  ASSERT_EQ(2u, results.Get().size());
  ASSERT_EQ(2u, switcher()->GetSpaces().size());
  ASSERT_TRUE(base::test::RunUntil([&] {
    return switcher()->visible_space() ==
           static_cast<BrowserWindowInterface*>(browser());
  }));
  for (BrowserWindowInterface* space : switcher()->GetSpaces()) {
    FlushSession(space->GetProfile());
  }
}

IN_PROC_BROWSER_TEST_F(SpaceRestoreBrowserTest, SpacesOfTwoProfilesReopen) {
  WaitUntilSettled(switcher(), /*expected_spaces=*/2);
  std::vector<BrowserWindowInterface*> spaces = switcher()->GetSpaces();
  ASSERT_EQ(2u, spaces.size());
  EXPECT_NE(spaces[0]->GetProfile(), spaces[1]->GetProfile());
  std::set<std::u16string> names = {switcher()->GetName(spaces[0]),
                                    switcher()->GetName(spaces[1])};
  EXPECT_EQ((std::set<std::u16string>{u"Personal", u"Work"}), names);
  EXPECT_EQ(1, VisibleSpaceCount());
  // Personal was on screen at the end, although Work is restored after it.
  EXPECT_TRUE(base::test::RunUntil([&] {
    return switcher()->GetName(switcher()->visible_space()) == u"Personal" &&
           VisibleSpaceCount() == 1;
  }));
}

}  // namespace cloud_chrome::spaces
