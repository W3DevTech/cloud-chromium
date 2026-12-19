// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Browser tests for QA-04: the chrome://cloud-chrome-status checklist and the
// Space sidebar badge and first-run hint. The status page must load with Labs
// on, reflect a forced failure (command bar forced off), and not exist at all
// with Labs off. The badge opens the page; the hint appears once and is
// dismissed for good.

#include <optional>
#include <string>
#include <vector>

#include "base/base_switches.h"
#include "base/json/json_reader.h"
#include "base/test/run_until.h"
#include "base/test/scoped_feature_list.h"
#include "base/values.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_features.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "chrome/browser/cloud_chrome/spaces/space_window_switcher.h"
#include "chrome/browser/global_features.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/views/frame/vertical_tab_strip_region_view.h"
#include "chrome/common/chrome_switches.h"
#include "chrome/common/pref_names.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "chrome/test/base/ui_test_utils.h"
#include "components/prefs/pref_service.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_ui.h"
#include "content/public/browser/webui_config_map.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/views/controls/button/button_controller.h"
#include "ui/views/controls/button/label_button.h"
#include "ui/views/view_utils.h"
#include "url/gurl.h"

namespace cloud_chrome::status {

namespace {

constexpr char kStatusUrl[] = "chrome://cloud-chrome-status/";

struct RenderedCheck {
  std::string label;
  std::string state;
  std::string detail;
  std::string reason;
};

const RenderedCheck* FindCheck(const std::vector<RenderedCheck>& checks,
                               std::string_view label) {
  for (const RenderedCheck& check : checks) {
    if (check.label == label) {
      return &check;
    }
  }
  return nullptr;
}

// Waits for the page to render its first checklist, then returns the rows as
// the page displays them (the same data attributes a user sees).
std::vector<RenderedCheck> ReadRenderedChecks(
    content::WebContents* web_contents) {
  EXPECT_TRUE(base::test::RunUntil([&] {
    return content::EvalJs(
               web_contents,
               "String(document.body.dataset.ready || '')")
               .ExtractString() == "true";
  }));
  const std::string json =
      content::EvalJs(
          web_contents, R"JS(
            JSON.stringify(
                [...document.querySelectorAll('li.check')].map((el) => ({
                  label: el.dataset.label,
                  state: el.dataset.state,
                  detail: el.dataset.detail,
                  reason: el.dataset.reason,
                })))
          )JS")
          .ExtractString();
  std::optional<base::ListValue> rows =
      base::JSONReader::ReadList(json, base::JSON_PARSE_RFC);
  EXPECT_TRUE(rows.has_value()) << json;
  std::vector<RenderedCheck> checks;
  if (!rows) {
    return checks;
  }
  for (const base::Value& item : *rows) {
    const base::DictValue& dict = item.GetDict();
    const std::string* label = dict.FindString("label");
    const std::string* state = dict.FindString("state");
    const std::string* detail = dict.FindString("detail");
    const std::string* reason = dict.FindString("reason");
    checks.push_back(RenderedCheck{
        .label = label ? *label : "",
        .state = state ? *state : "",
        .detail = detail ? *detail : "",
        .reason = reason ? *reason : "",
    });
  }
  return checks;
}

class CloudStatusBrowserTest : public InProcessBrowserTest {
 protected:
  void SetUpCommandLine(base::CommandLine* command_line) override {
    InProcessBrowserTest::SetUpCommandLine(command_line);
    command_line->AppendSwitch(switches::kEnableCloudBrowsing);
  }

  BrowserView* browser_view() {
    return BrowserView::GetBrowserViewForBrowser(browser());
  }

  VerticalTabStripRegionView* region_view() {
    return browser_view()->vertical_tab_strip_region_view_for_testing();
  }
};

// Labs on (forced with --enable-cloud-browsing): the page exists and its rows
// come from the browser, not from the page.
IN_PROC_BROWSER_TEST_F(CloudStatusBrowserTest, PageLoadsAndShowsChecklist) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), GURL(kStatusUrl)));
  content::WebContents* web_contents =
      browser()->tab_strip_model()->GetActiveWebContents();
  ASSERT_TRUE(web_contents->GetWebUI());

  const std::vector<RenderedCheck> checks = ReadRenderedChecks(web_contents);
  ASSERT_EQ(9u, checks.size());
  EXPECT_EQ("Cloud browsing", checks[0].label);
  EXPECT_EQ("Relaunch", checks[1].label);
  // The install is identified by its system ID (D6), so the launcher rows
  // replace the old Sign-in and Control plane placeholders.
  EXPECT_EQ("System ID", checks[2].label);
  EXPECT_EQ("Cloud sandbox", checks[3].label);
  // The optional CloudChromium account and whether this install is linked.
  EXPECT_EQ("Account", checks[4].label);
  EXPECT_EQ("Linked", checks[5].label);
  EXPECT_EQ("Active Space", checks[6].label);
  EXPECT_EQ("Command bar", checks[7].label);
  EXPECT_EQ("Last error", checks[8].label);
  for (const RenderedCheck& check : checks) {
    EXPECT_FALSE(check.reason.empty()) << check.label;
  }

  const RenderedCheck* browsing = FindCheck(checks, "Cloud browsing");
  ASSERT_NE(nullptr, browsing);
  EXPECT_EQ("pass", browsing->state);
  EXPECT_EQ("Enabled", browsing->detail);

  const RenderedCheck* command_bar = FindCheck(checks, "Command bar");
  ASSERT_NE(nullptr, command_bar);
  EXPECT_EQ("pass", command_bar->state);

  // Rows with no native datum are unknown and say why; they never fake a
  // pass.
  for (std::string_view label :
       {"Relaunch", "System ID", "Cloud sandbox", "Account", "Linked",
        "Last error"}) {
    const RenderedCheck* check = FindCheck(checks, label);
    ASSERT_NE(nullptr, check) << label;
    EXPECT_EQ("unknown", check->state) << label;
  }
  const RenderedCheck* system_id = FindCheck(checks, "System ID");
  ASSERT_NE(nullptr, system_id);
  EXPECT_EQ("Not registered yet", system_id->detail);
  const RenderedCheck* sandbox = FindCheck(checks, "Cloud sandbox");
  ASSERT_NE(nullptr, sandbox);
  EXPECT_EQ("Not connected", sandbox->detail);

  // The startup window is a Space of its own, with no cloud runtime and no
  // lease: the row names that instead of inventing a generation.
  const RenderedCheck* active_space = FindCheck(checks, "Active Space");
  ASSERT_NE(nullptr, active_space);
  EXPECT_EQ("pass", active_space->state);
  EXPECT_NE(std::string::npos,
            active_space->detail.find("no cloud runtime yet"));
}

// A registered local Space window reports its identity and has no fake
// generation or lease.
IN_PROC_BROWSER_TEST_F(CloudStatusBrowserTest,
                       RegisteredSpaceRowReportsItsState) {
  spaces::SpaceBrowserService* service =
      g_browser_process->GetFeatures()->space_browser_service();
  service->CreateLocalSpace();
  BrowserWindowInterface* space = nullptr;
  ASSERT_TRUE(base::test::RunUntil([&] {
    space = service->window_switcher()->visible_space();
    return space && space != browser();
  }));
  BrowserWindowInterface* space_browser =
      BrowserView::GetBrowserViewForBrowser(space)->browser();
  ASSERT_TRUE(space_browser);

  ASSERT_TRUE(ui_test_utils::NavigateToURL(space_browser, GURL(kStatusUrl)));
  content::WebContents* web_contents =
      space_browser->tab_strip_model()->GetActiveWebContents();
  ASSERT_TRUE(web_contents->GetWebUI());
  const std::vector<RenderedCheck> checks = ReadRenderedChecks(web_contents);

  const RenderedCheck* active_space = FindCheck(checks, "Active Space");
  ASSERT_NE(nullptr, active_space);
  EXPECT_EQ("pass", active_space->state);
  EXPECT_NE(std::string::npos,
            active_space->detail.find("no cloud runtime yet"));
  EXPECT_NE(std::string::npos, active_space->detail.find("no active lease"));
}

// Step 4: the sidebar badge opens the status page in the same window.
IN_PROC_BROWSER_TEST_F(CloudStatusBrowserTest, BadgeOpensStatusPage) {
  VerticalTabStripRegionView* region = region_view();
  ASSERT_TRUE(region);
  EXPECT_TRUE(region->space_layout());
  ::views::View* badge = region->cloud_status_badge_for_testing();
  ASSERT_TRUE(badge);
  EXPECT_TRUE(badge->GetVisible());

  const int tabs_before = browser()->tab_strip_model()->count();
  ::views::AsViewClass<::views::LabelButton>(badge)
      ->button_controller()
      ->NotifyClick();
  ASSERT_TRUE(base::test::RunUntil([&] {
    return browser()->tab_strip_model()->count() == tabs_before + 1 &&
           browser()->tab_strip_model()
               ->GetActiveWebContents()
               ->GetLastCommittedURL() == GURL(kStatusUrl);
  }));
  EXPECT_TRUE(
      browser()->tab_strip_model()->GetActiveWebContents()->GetWebUI());
}

// Step 5: the first-run hint appears once, then dismissal persists.
IN_PROC_BROWSER_TEST_F(CloudStatusBrowserTest,
                       FirstTimeHintShowsAndDismissalPersists) {
  VerticalTabStripRegionView* region = region_view();
  ASSERT_TRUE(region);
  ::views::View* hint = region->cloud_status_hint_for_testing();
  ASSERT_TRUE(hint);
  EXPECT_TRUE(hint->GetVisible());
  // Title, three steps and the dismiss button.
  EXPECT_EQ(5u, hint->children().size());
  ::views::View* dismiss = region->cloud_status_hint_dismiss_for_testing();
  ASSERT_TRUE(dismiss);

  ::views::AsViewClass<::views::LabelButton>(dismiss)
      ->button_controller()
      ->NotifyClick();
  EXPECT_FALSE(hint->GetVisible());
  EXPECT_TRUE(g_browser_process->local_state()->GetBoolean(
      prefs::kCloudChromeStatusHintDismissed));

  // A newly created Space window reads the same pref, so the hint stays gone.
  spaces::SpaceBrowserService* service =
      g_browser_process->GetFeatures()->space_browser_service();
  service->CreateLocalSpace();
  BrowserWindowInterface* space = nullptr;
  ASSERT_TRUE(base::test::RunUntil([&] {
    space = service->window_switcher()->visible_space();
    return space && space != browser();
  }));
  VerticalTabStripRegionView* new_region =
      BrowserView::GetBrowserViewForBrowser(space)
          ->vertical_tab_strip_region_view_for_testing();
  ASSERT_TRUE(new_region);
  ASSERT_TRUE(new_region->cloud_status_hint_for_testing());
  EXPECT_FALSE(new_region->cloud_status_hint_for_testing()->GetVisible());
  EXPECT_TRUE(new_region->cloud_status_badge_for_testing());
}

// A forced failure (the command bar feature turned off) is reflected on the
// page with the failing part and the next action.
class CloudStatusCommandBarDisabledBrowserTest
    : public CloudStatusBrowserTest {
 protected:
  void SetUpInProcessBrowserTestFixture() override {
    CloudStatusBrowserTest::SetUpInProcessBrowserTestFixture();
    scoped_feature_list_.InitAndDisableFeature(
        cloud_chrome::command_bar::kCloudChromeCommandBar);
  }

 private:
  base::test::ScopedFeatureList scoped_feature_list_;
};

IN_PROC_BROWSER_TEST_F(CloudStatusCommandBarDisabledBrowserTest,
                       ForcedFailureIsShownOnThePage) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), GURL(kStatusUrl)));
  content::WebContents* web_contents =
      browser()->tab_strip_model()->GetActiveWebContents();
  ASSERT_TRUE(web_contents->GetWebUI());
  const std::vector<RenderedCheck> checks = ReadRenderedChecks(web_contents);
  ASSERT_EQ(9u, checks.size());

  const RenderedCheck* command_bar = FindCheck(checks, "Command bar");
  ASSERT_NE(nullptr, command_bar);
  EXPECT_EQ("fail", command_bar->state);
  EXPECT_EQ("Unavailable", command_bar->detail);
  EXPECT_NE(std::string::npos, command_bar->reason.find("CloudChromeCommandBar"));
}

// With Labs off the page is not registered and the sidebar has no Cloud
// browsing badge. Spaces are on by default, so the window still uses the Space
// layout and shows the first-run Spaces hint.
class CloudStatusLabsOffBrowserTest : public InProcessBrowserTest {
 protected:
  void SetUpCommandLine(base::CommandLine* command_line) override {
    InProcessBrowserTest::SetUpCommandLine(command_line);
    command_line->AppendSwitch(switches::kSpacesFollowPrefForTesting);
  }
};

IN_PROC_BROWSER_TEST_F(CloudStatusLabsOffBrowserTest,
                       PageIsNotRegisteredAndNoBadge) {
  EXPECT_EQ(nullptr, content::WebUIConfigMap::GetInstance().GetConfig(
                         browser()->GetProfile(), GURL(kStatusUrl)));

  BrowserView* view = BrowserView::GetBrowserViewForBrowser(browser());
  VerticalTabStripRegionView* region =
      view->vertical_tab_strip_region_view_for_testing();
  ASSERT_TRUE(region);
  EXPECT_TRUE(region->space_layout());
  EXPECT_EQ(nullptr, region->cloud_status_badge_for_testing());
  ASSERT_TRUE(region->cloud_status_hint_for_testing());
  EXPECT_TRUE(region->cloud_status_hint_for_testing()->GetVisible());
}

// With Spaces off as well there is no Space layout, so neither the badge nor
// the hint exists.
class CloudStatusSpacesOffBrowserTest : public InProcessBrowserTest {
 protected:
  void SetUpCommandLine(base::CommandLine* command_line) override {
    InProcessBrowserTest::SetUpCommandLine(command_line);
    command_line->AppendSwitch(switches::kDisableSpaces);
  }
};

IN_PROC_BROWSER_TEST_F(CloudStatusSpacesOffBrowserTest, NoBadgeOrHint) {
  EXPECT_EQ(nullptr, content::WebUIConfigMap::GetInstance().GetConfig(
                         browser()->GetProfile(), GURL(kStatusUrl)));

  BrowserView* view = BrowserView::GetBrowserViewForBrowser(browser());
  VerticalTabStripRegionView* region =
      view->vertical_tab_strip_region_view_for_testing();
  ASSERT_TRUE(region);
  EXPECT_FALSE(region->space_layout());
  EXPECT_EQ(nullptr, region->cloud_status_badge_for_testing());
  EXPECT_EQ(nullptr, region->cloud_status_hint_for_testing());
}

// The Settings toggles write through chrome.settingsPrivate, which only accepts
// allowlisted prefs. Both Cloud Chromium toggles must save: the Spaces toggle
// on chrome://settings/appearance and the Cloud browsing toggle on
// chrome://settings/labs. Before they were allowlisted the toggle flipped on
// screen, the write was refused, and a reload showed the old value.
class CloudChromeSettingsTogglesBrowserTest : public InProcessBrowserTest {
 protected:
  void SetUpCommandLine(base::CommandLine* command_line) override {
    InProcessBrowserTest::SetUpCommandLine(command_line);
    command_line->AppendSwitch(switches::kSpacesFollowPrefForTesting);
  }

  bool SetPrefFromSettingsPage(const std::string& page,
                               const std::string& pref,
                               bool value) {
    if (!ui_test_utils::NavigateToURL(browser(), GURL(page))) {
      return false;
    }
    content::WebContents* web_contents =
        browser()->tab_strip_model()->GetActiveWebContents();
    return content::EvalJs(
               web_contents,
               "new Promise(resolve => chrome.settingsPrivate.setPref('" + pref +
                   "', " +
                   (value ? "true" : "false") +
                   ", '', ok => resolve(ok === true)))")
        .ExtractBool();
  }
};

IN_PROC_BROWSER_TEST_F(CloudChromeSettingsTogglesBrowserTest,
                       SpacesAndCloudBrowsingTogglesSave) {
  PrefService* prefs = browser()->GetProfile()->GetPrefs();
  ASSERT_TRUE(prefs->GetBoolean(prefs::kCloudChromeSpacesEnabled));
  ASSERT_FALSE(prefs->GetBoolean(prefs::kCloudChromeBrowsingEnabled));

  EXPECT_TRUE(SetPrefFromSettingsPage("chrome://settings/appearance",
                                      prefs::kCloudChromeSpacesEnabled, false));
  EXPECT_FALSE(prefs->GetBoolean(prefs::kCloudChromeSpacesEnabled));

  EXPECT_TRUE(SetPrefFromSettingsPage("chrome://settings/labs",
                                      prefs::kCloudChromeBrowsingEnabled, true));
  EXPECT_TRUE(prefs->GetBoolean(prefs::kCloudChromeBrowsingEnabled));
}

}  // namespace
}  // namespace cloud_chrome::status
