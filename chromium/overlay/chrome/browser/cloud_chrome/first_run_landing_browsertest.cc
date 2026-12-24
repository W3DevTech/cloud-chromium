// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// The first launch of a user data dir opens the built-in onboarding page.

#include "base/command_line.h"
#include "base/files/file_util.h"
#include "base/path_service.h"
#include "base/test/run_until.h"
#include "base/threading/thread_restrictions.h"
#include "chrome/browser/browser_process.h"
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
#include "content/public/browser/web_contents.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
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

IN_PROC_BROWSER_TEST_F(FirstRunLandingTest, FirstRunOpensOnboarding) {
  BecomeFirstRun();
  ASSERT_TRUE(ReadFirstRunState());

  BrowserWindowInterface* launched = LaunchFirstRun();
  ASSERT_TRUE(launched);
  content::WebContents* first =
      launched->GetTabStripModel()->GetWebContentsAt(0);
  EXPECT_EQ(GURL(kOnboardingUrl), first->GetVisibleURL());
  // The sidebar's own introduction to Spaces stays out of its way.
  EXPECT_TRUE(g_browser_process->local_state()->GetBoolean(
      prefs::kCloudChromeStatusHintDismissed));
  // The page is there and has read the real browser's state.
  EXPECT_TRUE(content::WaitForLoadStop(first));
  EXPECT_TRUE(base::test::RunUntil([&] {
    return content::EvalJs(first,
                           "String(document.body.dataset.ready || '')") ==
           "true";
  }));
}

// Chromium's own first-run screen, which has the default browser switched on
// beforehand, does not come up in front of the page.
IN_PROC_BROWSER_TEST_F(FirstRunLandingTest, ReplacesChromiumFirstRunScreen) {
  BecomeFirstRun();
  ASSERT_TRUE(ReadFirstRunState());
  EXPECT_FALSE(ShouldOpenFirstRun(browser()->GetProfile()));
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
  EXPECT_EQ(landing,
            launched->GetTabStripModel()->GetWebContentsAt(0)->GetVisibleURL());
  EXPECT_FALSE(HasOnboardingTab(launched));
}

IN_PROC_BROWSER_TEST_F(FirstRunLandingTest, ForcedFirstRunAloneShowsNoLanding) {
  BecomeFirstRun();
  command_line()->AppendSwitch(switches::kForceFirstRun);
  ASSERT_TRUE(ReadFirstRunState());

  BrowserWindowInterface* launched = LaunchFirstRun();
  ASSERT_TRUE(launched);
  EXPECT_FALSE(HasOnboardingTab(launched));
}

}  // namespace
}  // namespace cloud_chrome
