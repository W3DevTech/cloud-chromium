// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// The first launch of a user data dir shows the onboarding in a window of its
// own, before any browser window.

#include "base/command_line.h"
#include "base/files/file_util.h"
#include "base/path_service.h"
#include "base/strings/stringprintf.h"
#include "base/test/run_until.h"
#include "base/threading/thread_restrictions.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/cloud_chrome/first_run_landing.h"
#include "chrome/browser/first_run/first_run.h"
#include "chrome/browser/ui/browser.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/startup/first_run_service.h"
#include "chrome/browser/ui/startup/startup_browser_creator.h"
#include "chrome/browser/ui/startup/startup_browser_creator_impl.h"
#include "chrome/browser/ui/startup/startup_types.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/common/chrome_constants.h"
#include "chrome/common/chrome_paths.h"
#include "chrome/common/chrome_switches.h"
#include "chrome/common/pref_names.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "chrome/test/base/ui_test_utils.h"
#include "components/prefs/pref_service.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_process_host.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "content/public/test/no_renderer_crashes_assertion.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "chrome/browser/cloud_chrome/onboarding/onboarding_host.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "chrome/browser/cloud_chrome/spaces/space_window_switcher.h"
#include "chrome/browser/global_features.h"
#include "chrome/browser/lifetime/application_lifetime_desktop.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/views/cloud_chrome/onboarding_window.h"
#include "ui/base/accelerators/accelerator.h"
#include "ui/base/base_window.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/views/focus/focus_manager.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_delegate.h"
#include "content/public/browser/page_navigator.h"
#include "url/gurl.h"

namespace cloud_chrome {
namespace {

class FirstRunLandingTest : public InProcessBrowserTest {
 protected:
  base::CommandLine* command_line() {
    return base::CommandLine::ForCurrentProcess();
  }

  // Forgets the cached first-run state and reads it again.
  bool ReadFirstRunState() {
    base::ScopedAllowBlockingForTesting allow_blocking;
    first_run::ResetCachedSentinelDataForTesting();
    return first_run::IsChromeFirstRun();
  }

  // One launch as the process makes it at startup.
  void Launch(const base::CommandLine& launch_command_line = base::CommandLine(
                  base::CommandLine::NO_PROGRAM),
              chrome::startup::IsProcessStartup process_startup =
                  chrome::startup::IsProcessStartup::kYes,
              chrome::startup::IsFirstRun is_first_run =
                  chrome::startup::IsFirstRun::kYes) {
    StartupBrowserCreator creator;
    creator.LaunchBrowser(launch_command_line, browser()->GetProfile(),
                          base::FilePath(), process_startup, is_first_run,
                          /*restore_tabbed_browser=*/true);
  }

  static onboarding::OnboardingHost* Host() {
    return onboarding::OnboardingHost::Get();
  }

  static size_t BrowserCount() {
    return GlobalBrowserCollection::GetInstance()->GetSize();
  }

  static void WaitForPage() {
    content::WebContents* contents = Host()->contents();
    EXPECT_TRUE(content::WaitForLoadStop(contents));
    EXPECT_TRUE(base::test::RunUntil([&] {
      return content::EvalJs(contents,
                             "String(document.body.dataset.ready || '')") ==
             "true";
    }));
  }

  // Presses the control named `key` in the onboarding window.
  static void Click(const std::string& key) {
    content::WebContents* contents = Host()->contents();
    const std::string press = base::StringPrintf(
        "(() => { const b = document.querySelector('[data-key=\"%s\"]'); "
        "if (!b || b.disabled) return false; b.click(); return true; })()",
        key.c_str());
    ASSERT_TRUE(base::test::RunUntil([&] {
      return content::EvalJs(contents, press).ExtractBool();
    })) << key;
  }

  // Presses the last step's button. The page can be gone before it answers.
  static void StartBrowsing() {
    content::WebContents* contents = Host()->contents();
    ASSERT_TRUE(base::test::RunUntil([&] {
      return content::EvalJs(contents, "document.body.dataset.step") ==
             "ready";
    }));
    content::ExecuteScriptAsync(
        contents, "document.querySelector('[data-key=\"primary\"]').click()");
  }

  static void WaitForClosed() {
    EXPECT_TRUE(base::test::RunUntil([] { return !Host(); }));
  }

  // One launch through the real startup-tab machinery; returns its window.
  BrowserWindowInterface* LaunchFirstRun() {
    StartupBrowserCreator creator;
    base::CommandLine launch_command_line(base::CommandLine::NO_PROGRAM);
    StartupBrowserCreatorImpl launch(base::FilePath(), launch_command_line,
                                     &creator,
                                     chrome::startup::IsFirstRun::kYes);
    launch.Launch(browser()->GetProfile(),
                  chrome::startup::IsProcessStartup::kYes,
                  /*restore_tabbed_browser=*/true);
    return ui_test_utils::GetBrowserNotInSet({browser()});
  }

  // A first launch as a person's: neither of the harness's first-run switches.
  void BecomeFirstRun() {
    command_line()->RemoveSwitch(switches::kNoFirstRun);
    command_line()->RemoveSwitch(switches::kForceFirstRun);
    {
      base::ScopedAllowBlockingForTesting allow_blocking;
      base::DeleteFile(
          base::PathService::CheckedGet(chrome::DIR_USER_DATA)
              .Append(chrome::kFirstRunSentinel));
    }
  }

  static bool HasOnboardingTab(BrowserWindowInterface* window) {
    TabStripModel* tabs = window->GetTabStripModel();
    for (int i = 0; i < tabs->count(); ++i) {
      if (tabs->GetWebContentsAt(i)->GetVisibleURL() == GURL(kOnboardingUrl)) {
        return true;
      }
    }
    return false;
  }
};

// With Spaces as a person has them, so the page has all its steps.
class FirstRunLandingSpacesTest : public FirstRunLandingTest {
 protected:
  void SetUpCommandLine(base::CommandLine* command_line) override {
    FirstRunLandingTest::SetUpCommandLine(command_line);
    command_line->AppendSwitch(switches::kSpacesFollowPrefForTesting);
  }
};

IN_PROC_BROWSER_TEST_F(FirstRunLandingTest, FirstRunShowsOnlyTheWindow) {
  BecomeFirstRun();
  ASSERT_TRUE(ReadFirstRunState());
  const size_t browsers = BrowserCount();
  Launch();

  ASSERT_TRUE(Host());
  EXPECT_EQ(browsers, BrowserCount());
  views::Widget* widget = onboarding_window::GetWidgetForTesting();
  ASSERT_TRUE(widget);
  EXPECT_TRUE(widget->IsVisible());
  EXPECT_FALSE(widget->widget_delegate()->CanResize());
  EXPECT_FALSE(widget->widget_delegate()->CanMaximize());
  EXPECT_EQ(widget->GetMinimumSize(), widget->GetMaximumSize());
  EXPECT_EQ(GURL(kOnboardingUrl),
            Host()->contents()->GetLastCommittedURL().is_empty()
                ? Host()->contents()->GetVisibleURL()
                : Host()->contents()->GetLastCommittedURL());
  // The sidebar's own introduction to Spaces stays out of its way.
  EXPECT_TRUE(browser()->GetProfile()->GetPrefs()->GetBoolean(
      prefs::kCloudChromeStatusHintDismissed));
  EXPECT_TRUE(IsOnboardingPending());
  WaitForPage();
}

IN_PROC_BROWSER_TEST_F(FirstRunLandingTest, FinishingOpensTheBrowser) {
  BecomeFirstRun();
  ASSERT_TRUE(ReadFirstRunState());
  const size_t browsers = BrowserCount();
  Launch();
  ASSERT_TRUE(Host());
  WaitForPage();

  Click("rail-ready");
  StartBrowsing();
  WaitForClosed();
  EXPECT_EQ(browsers + 1, BrowserCount());
  EXPECT_FALSE(IsOnboardingPending());

  // Once per run, although this still counts as the first run.
  Launch();
  EXPECT_FALSE(Host());
}

IN_PROC_BROWSER_TEST_F(FirstRunLandingTest, CloseShortcutOpensTheBrowser) {
  BecomeFirstRun();
  ASSERT_TRUE(ReadFirstRunState());
  const size_t browsers = BrowserCount();
  Launch();
  ASSERT_TRUE(Host());
  WaitForPage();

  views::Widget* widget = onboarding_window::GetWidgetForTesting();
  EXPECT_TRUE(widget->GetFocusManager()->ProcessAccelerator(
      ui::Accelerator(ui::VKEY_W, ui::EF_PLATFORM_ACCELERATOR)));
  WaitForClosed();
  EXPECT_EQ(browsers + 1, BrowserCount());
  EXPECT_FALSE(IsOnboardingPending());
}

IN_PROC_BROWSER_TEST_F(FirstRunLandingTest, ClosingTheWindowOpensTheBrowser) {
  BecomeFirstRun();
  ASSERT_TRUE(ReadFirstRunState());
  const size_t browsers = BrowserCount();
  Launch();
  ASSERT_TRUE(Host());

  // Before the page has even loaded, as the window manager's close.
  onboarding_window::GetWidgetForTesting()->Close();
  WaitForClosed();
  EXPECT_EQ(browsers + 1, BrowserCount());
  EXPECT_FALSE(IsOnboardingPending());
}

IN_PROC_BROWSER_TEST_F(FirstRunLandingSpacesTest, QuitKeepsItForTheNextStart) {
  BecomeFirstRun();
  ASSERT_TRUE(ReadFirstRunState());
  const size_t browsers = BrowserCount();
  Launch();
  ASSERT_TRUE(Host());
  WaitForPage();
  Click("skip");

  chrome::OnClosingAllBrowsers(true);
  WaitForClosed();
  EXPECT_EQ(browsers, BrowserCount());
  ASSERT_TRUE(IsOnboardingPending());
  EXPECT_EQ(GURL(std::string(kOnboardingUrl) + "#spaces"),
            GetOnboardingResumeUrl());

  // The next start is no first run, and brings it back at its step.
  Launch();
  ASSERT_TRUE(Host());
  WaitForPage();
  EXPECT_EQ("spaces", content::EvalJs(Host()->contents(),
                                      "document.body.dataset.step"));
}

IN_PROC_BROWSER_TEST_F(FirstRunLandingTest, NoFirstRunLeavesItPending) {
  MarkOnboardingPending();
  const size_t browsers = BrowserCount();
  ASSERT_TRUE(command_line()->HasSwitch(switches::kNoFirstRun));
  Launch(base::CommandLine(base::CommandLine::NO_PROGRAM),
         chrome::startup::IsProcessStartup::kNo);
  EXPECT_FALSE(Host());
  EXPECT_EQ(browsers + 1, BrowserCount());
  EXPECT_TRUE(IsOnboardingPending());
}

IN_PROC_BROWSER_TEST_F(FirstRunLandingTest, GivesUpOnAStartThatNeverGetsThere) {
  for (int start = 0; start < 3; ++start) {
    MarkOnboardingPending();
    EXPECT_TRUE(IsOnboardingPending());
  }
  MarkOnboardingPending();
  EXPECT_FALSE(IsOnboardingPending());
}

IN_PROC_BROWSER_TEST_F(FirstRunLandingTest, LaterLaunchesWaitForIt) {
  ASSERT_TRUE(embedded_test_server()->Start());
  const GURL link = embedded_test_server()->GetURL("/title1.html");
  BecomeFirstRun();
  ASSERT_TRUE(ReadFirstRunState());
  const size_t browsers = BrowserCount();
  Launch();
  ASSERT_TRUE(Host());

  // A second start with nothing to open only brings the window forward.
  Launch(base::CommandLine(base::CommandLine::NO_PROGRAM),
         chrome::startup::IsProcessStartup::kNo);
  // A link opened meanwhile waits.
  base::CommandLine with_link(base::CommandLine::NO_PROGRAM);
  with_link.AppendArg(link.spec());
  Launch(with_link, chrome::startup::IsProcessStartup::kNo);
  EXPECT_EQ(browsers, BrowserCount());

  onboarding_window::GetWidgetForTesting()->Close();
  WaitForClosed();
  EXPECT_TRUE(base::test::RunUntil([&] {
    bool open = false;
    GlobalBrowserCollection::GetInstance()->ForEach(
        [&](BrowserWindowInterface* window) {
          TabStripModel* tabs = window->GetTabStripModel();
          for (int i = 0; i < tabs->count(); ++i) {
            open |= tabs->GetWebContentsAt(i)->GetVisibleURL() == link;
          }
          return true;
        });
    return open;
  }));
}

// The guide opened from Settings does not hold back the running browser.
IN_PROC_BROWSER_TEST_F(FirstRunLandingTest, GuideFromSettingsHoldsNothingBack) {
  onboarding_window::Show(browser()->GetProfile());
  ASSERT_TRUE(Host());
  EXPECT_FALSE(Host()->first_run());
  const size_t browsers = BrowserCount();
  Launch(base::CommandLine(base::CommandLine::NO_PROGRAM),
         chrome::startup::IsProcessStartup::kNo,
         chrome::startup::IsFirstRun::kNo);
  EXPECT_EQ(browsers + 1, BrowserCount());
  EXPECT_TRUE(Host());

  onboarding_window::GetWidgetForTesting()->Close();
  WaitForClosed();
  EXPECT_EQ(browsers + 1, BrowserCount());
}

IN_PROC_BROWSER_TEST_F(FirstRunLandingTest, ComesBackAfterItsPageCrashes) {
  onboarding_window::Show(browser()->GetProfile());
  ASSERT_TRUE(Host());
  WaitForPage();
  content::WebContents* contents = Host()->contents();
  {
    content::ScopedAllowRendererCrashes allow_crashes(contents);
    content::RenderProcessHostWatcher gone(
        contents, content::RenderProcessHostWatcher::WATCH_FOR_PROCESS_EXIT);
    contents->GetPrimaryMainFrame()->GetProcess()->Shutdown(1);
    gone.Wait();
  }
  ASSERT_TRUE(base::test::RunUntil([&] { return !contents->IsCrashed(); }));
  WaitForPage();
}

IN_PROC_BROWSER_TEST_F(FirstRunLandingTest, NewTabsFromItGetAWindow) {
  BecomeFirstRun();
  ASSERT_TRUE(ReadFirstRunState());
  Launch();
  ASSERT_TRUE(Host());
  WaitForPage();

  // As the account sign-in does.
  ui_test_utils::BrowserCreatedObserver created;
  Host()->contents()->OpenURL(
      content::OpenURLParams(GURL("about:blank"), content::Referrer(),
                             WindowOpenDisposition::kNewForegroundTab,
                             ui::PAGE_TRANSITION_LINK, false),
      /*navigation_handle_callback=*/{});
  BrowserWindowInterface* popup = created.Wait();
  ASSERT_TRUE(popup);
  EXPECT_EQ(BrowserWindowInterface::TYPE_POPUP, popup->GetType());
  EXPECT_TRUE(Host());
}

IN_PROC_BROWSER_TEST_F(FirstRunLandingSpacesTest, NewSpacesStayHiddenUntilItCloses) {
  BecomeFirstRun();
  ASSERT_TRUE(ReadFirstRunState());
  Launch();
  ASSERT_TRUE(Host());
  WaitForPage();
  spaces::SpaceWindowSwitcher* switcher = g_browser_process->GetFeatures()
                                              ->space_browser_service()
                                              ->window_switcher();
  std::set<BrowserWindowInterface*> before;
  for (BrowserWindowInterface* space : switcher->GetSpaces()) {
    before.insert(space);
  }

  Click("rail-spaces");
  Click("space-work");
  Click("primary");
  Click("primary");
  ASSERT_TRUE(base::test::RunUntil([&] {
    return content::EvalJs(Host()->contents(),
                           "document.body.dataset.step") == "switch";
  }));
  std::vector<BrowserWindowInterface*> created;
  for (BrowserWindowInterface* space : switcher->GetSpaces()) {
    if (!before.contains(space)) {
      created.push_back(space);
    }
  }
  ASSERT_EQ(1u, created.size());
  EXPECT_FALSE(created[0]->GetWindow()->IsVisible());

  Click("rail-ready");
  StartBrowsing();
  WaitForClosed();
  EXPECT_TRUE(base::test::RunUntil([&] {
    return switcher->visible_space() &&
           switcher->visible_space()->GetWindow()->IsVisible();
  }));
}

// A Space made in an onboarding that came back after a restart does not keep
// the last session from being opened.
IN_PROC_BROWSER_TEST_F(FirstRunLandingSpacesTest, NewSpaceKeepsTheLastSession) {
  MarkOnboardingPending();
  command_line()->RemoveSwitch(switches::kNoFirstRun);
  Launch(base::CommandLine(base::CommandLine::NO_PROGRAM),
         chrome::startup::IsProcessStartup::kYes,
         chrome::startup::IsFirstRun::kNo);
  ASSERT_TRUE(Host());
  EXPECT_TRUE(Host()->session_deferred());
  WaitForPage();
  Click("rail-spaces");
  Click("space-work");
  Click("primary");
  Click("primary");
  ASSERT_TRUE(base::test::RunUntil([&] {
    return content::EvalJs(Host()->contents(),
                           "document.body.dataset.step") == "switch";
  }));
  const size_t browsers = BrowserCount();
  onboarding_window::GetWidgetForTesting()->Close();
  WaitForClosed();
  // The launch itself still happened.
  EXPECT_EQ(browsers + 1, BrowserCount());
}

IN_PROC_BROWSER_TEST_F(FirstRunLandingTest, SwitchOverridesOnboarding) {
  ASSERT_TRUE(embedded_test_server()->Start());
  const GURL landing = embedded_test_server()->GetURL("/title1.html");
  BecomeFirstRun();
  command_line()->AppendSwitchASCII(switches::kCloudChromeFirstRunUrl,
                                    landing.spec());
  ASSERT_TRUE(ReadFirstRunState());

  BrowserWindowInterface* launched = LaunchFirstRun();
  ASSERT_TRUE(launched);
  EXPECT_FALSE(Host());
  EXPECT_EQ(landing,
            launched->GetTabStripModel()->GetWebContentsAt(0)->GetVisibleURL());
  EXPECT_FALSE(HasOnboardingTab(launched));
}

IN_PROC_BROWSER_TEST_F(FirstRunLandingTest, ForcedFirstRunAloneShowsNothing) {
  BecomeFirstRun();
  command_line()->AppendSwitch(switches::kForceFirstRun);
  ASSERT_TRUE(ReadFirstRunState());

  Launch();
  EXPECT_FALSE(Host());
}

// Chromium's own first-run screen, which has the default browser switched on
// beforehand, does not come up in front of the window.
IN_PROC_BROWSER_TEST_F(FirstRunLandingTest, ReplacesChromiumFirstRunScreen) {
  BecomeFirstRun();
  ASSERT_TRUE(ReadFirstRunState());
  EXPECT_FALSE(ShouldOpenFirstRun(browser()->GetProfile()));
}

}  // namespace
}  // namespace cloud_chrome
