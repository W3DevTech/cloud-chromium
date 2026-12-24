// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Browser tests for chrome://cloud-chrome-onboarding with fake actions: what
// the page offers, and that nothing is asked of the browser without a press.

#include <memory>
#include <string>
#include <vector>

#include "base/functional/bind.h"
#include "base/strings/stringprintf.h"
#include "base/test/run_until.h"
#include "chrome/browser/cloud_chrome/onboarding/fake_onboarding_actions.h"
#include "chrome/browser/cloud_chrome/onboarding/onboarding_actions.h"
#include "chrome/browser/cloud_chrome/onboarding/onboarding_host.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/cloud_chrome/onboarding_window.h"
#include "ui/views/widget/widget.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "chrome/test/base/ui_test_utils.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/reload_type.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/webui_config_map.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "content/public/test/test_navigation_observer.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "url/gurl.h"

namespace cloud_chrome::onboarding {

namespace {

namespace mojom = cloud_chrome_onboarding::mojom;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

constexpr char kUrl[] = "chrome://cloud-chrome-onboarding/";

class OnboardingPageTest : public InProcessBrowserTest {
 protected:
  void SetUpOnMainThread() override {
    InProcessBrowserTest::SetUpOnMainThread();
    SetOnboardingActionsFactoryForTesting(base::BindRepeating(
        [](FakeOnboardingModel* model,
           content::WebContents*) -> std::unique_ptr<OnboardingActions> {
          return std::make_unique<FakeOnboardingActions>(model);
        },
        &model_));
    auto source = mojom::ImportSource::New();
    source->id = 0;
    source->name = "Mozilla Firefox";
    source->bookmarks = true;
    source->history = true;
    model_.state->sources.push_back(std::move(source));
  }

  void TearDownOnMainThread() override {
    SetOnboardingActionsFactoryForTesting({});
    InProcessBrowserTest::TearDownOnMainThread();
  }

  content::WebContents* contents() {
    return browser()->tab_strip_model()->GetActiveWebContents();
  }

  std::string Eval(const std::string& script) {
    return content::EvalJs(contents(), script).ExtractString();
  }

  void Open() {
    ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), GURL(kUrl)));
    ASSERT_TRUE(base::test::RunUntil([&] {
      return Eval("String(document.body.dataset.ready || '')") == "true";
    }));
  }

  void Click(const std::string& key) {
    ASSERT_EQ("ok", Eval(base::StringPrintf(
                        "(() => { const b = document.querySelector("
                        "'[data-key=\"%s\"]'); if (!b || b.disabled) return "
                        "'missing %s'; b.click(); return 'ok'; })()",
                        key.c_str(), key.c_str())));
  }

  void WaitForStep(const std::string& step) {
    EXPECT_TRUE(base::test::RunUntil([&] {
      return Eval("document.body.dataset.step") == step;
    })) << "waiting for " << step;
  }

  std::string Text(const std::string& selector) {
    return Eval(base::StringPrintf(
        "document.querySelector('%s')?.textContent || ''", selector.c_str()));
  }

  std::string Primary() { return Text("[data-key=\"primary\"]"); }

  // Messages are handled in order, so a reply to a later call means every
  // earlier one has arrived.
  void FlushPage() {
    ASSERT_TRUE(content::ExecJs(
        contents(),
        "import('./browser_proxy.js').then(m => "
        "m.BrowserProxy.getInstance().handler.getState())"));
  }

  FakeOnboardingModel model_;
};

IN_PROC_BROWSER_TEST_F(OnboardingPageTest, ShowsOnlyDetectedSources) {
  Open();
  EXPECT_EQ(
      "source-0 source-fresh",
      Eval("[...document.querySelectorAll('.tile')].map(t => t.dataset.key)"
           ".join(' ')"));
  EXPECT_THAT(Text("[data-key=\"source-0\"]"),
              ::testing::HasSubstr("Bookmarks, history"));
}

IN_PROC_BROWSER_TEST_F(OnboardingPageTest, NothingIsChosenAtStart) {
  Open();
  const std::string pressed =
      "String(document.querySelectorAll('#step "
      "[aria-pressed=\"true\"]').length)";
  EXPECT_EQ("0", Eval(pressed));
  EXPECT_EQ("Continue", Primary());
  Click("rail-spaces");
  EXPECT_EQ("0", Eval(pressed));
  EXPECT_EQ("Continue with 0 Spaces", Primary());
  Click("rail-ready");
  EXPECT_EQ("0", Eval(pressed));
  EXPECT_THAT(model_.calls, IsEmpty());
}

IN_PROC_BROWSER_TEST_F(OnboardingPageTest, SkippingEveryStepCallsNoAction) {
  Open();
  // Choose things first: Skip must not apply them.
  Click("source-0");
  Click("make-default");
  Click("skip");
  Click("space-work");
  Click("skip");
  Click("skip");
  Click("skip");
  Click("skip");
  Click("skip");
  WaitForStep("ready");
  FlushPage();
  EXPECT_THAT(model_.calls, IsEmpty());
}

IN_PROC_BROWSER_TEST_F(OnboardingPageTest, RailNavigationCallsNoAction) {
  Open();
  Click("source-0");
  Click("make-default");
  for (const char* step :
       {"spaces", "accounts", "switch", "cloud", "sync", "ready", "import"}) {
    Click(std::string("rail-") + step);
    WaitForStep(step);
  }
  FlushPage();
  EXPECT_THAT(model_.calls, IsEmpty());
}

IN_PROC_BROWSER_TEST_F(OnboardingPageTest, ImportFailureStaysOnStepWithMessage) {
  model_.import_result = mojom::ImportResult::kFailed;
  Open();
  Click("source-0");
  EXPECT_EQ("Import from Mozilla Firefox", Primary());
  Click("primary");
  EXPECT_TRUE(base::test::RunUntil([&] {
    return Text("#status").starts_with("Could not import");
  }));
  EXPECT_EQ("import", Eval("document.body.dataset.step"));
  EXPECT_EQ("Continue", Primary());
  Click("primary");
  WaitForStep("spaces");
  EXPECT_THAT(model_.calls, ElementsAre("StartImport"));
}

IN_PROC_BROWSER_TEST_F(OnboardingPageTest,
                       CreateSpacesSentOnceFromAccountsStep) {
  Open();
  Click("skip");
  Click("space-personal");
  Click("space-work");
  EXPECT_EQ("Continue with 2 Spaces", Primary());
  Click("primary");
  WaitForStep("accounts");
  FlushPage();
  EXPECT_THAT(model_.calls, IsEmpty());
  EXPECT_EQ("Create 2 Spaces", Primary());
  Click("own-work");
  Click("primary");
  WaitForStep("switch");
  EXPECT_THAT(model_.calls, ElementsAre("CreateSpaces"));
  EXPECT_THAT(model_.create_requests,
              ElementsAre(ElementsAre(mojom::SpaceTemplate::kPersonal,
                                      mojom::SpaceTemplate::kWork)));
  ASSERT_EQ(2u, model_.state->created_spaces.size());
  EXPECT_FALSE(model_.state->created_spaces[0]->own_sign_ins);
  EXPECT_TRUE(model_.state->created_spaces[1]->own_sign_ins);
}

IN_PROC_BROWSER_TEST_F(OnboardingPageTest,
                       CreatedSpacesAreLockedAfterGoingBack) {
  Open();
  Click("rail-spaces");
  Click("space-work");
  Click("primary");
  Click("primary");
  WaitForStep("switch");
  Click("rail-spaces");
  EXPECT_EQ("true", Eval("String(document.querySelector("
                         "'[data-key=\"space-work\"]').disabled)"));
  EXPECT_THAT(Text("[data-key=\"space-work\"]"),
              ::testing::HasSubstr("Created"));
  Click("rail-accounts");
  EXPECT_EQ("Continue", Primary());
  Click("primary");
  WaitForStep("switch");
  EXPECT_THAT(model_.calls, ElementsAre("CreateSpaces"));
}

IN_PROC_BROWSER_TEST_F(OnboardingPageTest, RetrySendsOnlyFailedSpaces) {
  model_.failing = {mojom::SpaceTemplate::kWork};
  Open();
  Click("rail-spaces");
  Click("space-personal");
  Click("space-work");
  Click("primary");
  Click("primary");
  EXPECT_TRUE(base::test::RunUntil([&] { return Primary() == "Try again"; }));
  EXPECT_EQ("Could not create: Work.", Text("#status"));
  EXPECT_EQ("Continue", Text("[data-key=\"continue\"]"));
  model_.failing.clear();
  Click("primary");
  WaitForStep("switch");
  EXPECT_THAT(model_.create_requests,
              ElementsAre(ElementsAre(mojom::SpaceTemplate::kPersonal,
                                      mojom::SpaceTemplate::kWork),
                          ElementsAre(mojom::SpaceTemplate::kWork)));
}

IN_PROC_BROWSER_TEST_F(OnboardingPageTest,
                       CloudDemoDoesNotTurnOnCloudBrowsing) {
  Open();
  Click("rail-cloud");
  Click("try-move");
  EXPECT_TRUE(base::test::RunUntil([&] {
    return Text(".success").starts_with("In the preview");
  }));
  EXPECT_EQ("Bring back to this computer",
            Text("[data-key=\"bring-back\"]"));
  FlushPage();
  EXPECT_THAT(model_.calls, IsEmpty());
  EXPECT_FALSE(model_.state->cloud_browsing_enabled);
  Click("cloud-toggle");
  EXPECT_TRUE(base::test::RunUntil([&] {
    return Text("#step").find("On now") != std::string::npos;
  }));
  EXPECT_THAT(model_.calls, ElementsAre("SetCloudBrowsingEnabled"));
}

IN_PROC_BROWSER_TEST_F(OnboardingPageTest, ShortcutLabelsMatchPlatform) {
  const std::string keys =
      "[...document.querySelectorAll('kbd')].map(k => k.textContent)"
      ".join(' ')";
  Open();
  Click("rail-ready");
  EXPECT_EQ("Ctrl+T Alt+S Ctrl+Shift+L Ctrl+L", Eval(keys));
  model_.state->platform = mojom::Platform::kMac;
  Open();
  Click("rail-ready");
  EXPECT_EQ("⌘ T ⌥ S ⌘ ⇧ L ⌘ L", Eval(keys));
}

// The second click of a double click must not press the next step's button,
// which could create Spaces nobody confirmed.
IN_PROC_BROWSER_TEST_F(OnboardingPageTest, DoubleClickMovesOneStep) {
  Open();
  Click("rail-spaces");
  Click("space-work");
  EXPECT_EQ("ok", Eval("(() => { for (const detail of [1, 2]) "
                       "document.querySelector('[data-key=\"primary\"]')"
                       ".dispatchEvent(new MouseEvent('click', {detail})); "
                       "return 'ok'; })()"));
  FlushPage();
  WaitForStep("accounts");
  EXPECT_THAT(model_.calls, IsEmpty());
}

IN_PROC_BROWSER_TEST_F(OnboardingPageTest, ReloadComesBackToTheStep) {
  Open();
  Click("rail-cloud");
  WaitForStep("cloud");
  content::TestNavigationObserver reloaded(contents());
  contents()->GetController().Reload(content::ReloadType::NORMAL, false);
  reloaded.Wait();
  ASSERT_TRUE(base::test::RunUntil([&] {
    return Eval("String(document.body.dataset.ready || '')") == "true";
  }));
  WaitForStep("cloud");
  EXPECT_THAT(model_.calls, IsEmpty());
}

IN_PROC_BROWSER_TEST_F(OnboardingPageTest, SaysWhenDefaultBrowserWasRefused) {
  model_.default_browser_result = mojom::DefaultBrowserState::kNotDefault;
  Open();
  Click("make-default");
  Click("primary");
  EXPECT_TRUE(base::test::RunUntil([&] {
    return Text("#status").find("was not made your default browser") !=
           std::string::npos;
  }));
  EXPECT_EQ("import", Eval("document.body.dataset.step"));
  Click("primary");
  WaitForStep("spaces");
  EXPECT_THAT(model_.calls, ElementsAre("SetDefaultBrowser"));
}

IN_PROC_BROWSER_TEST_F(OnboardingPageTest, SwitchStepOffersSpacesToPick) {
  Open();
  Click("rail-switch");
  Click("preview-work");
  EXPECT_THAT(Text("#step"),
              ::testing::HasSubstr("In the preview you are in Work"));
  FlushPage();
  EXPECT_THAT(model_.calls, IsEmpty());
}

IN_PROC_BROWSER_TEST_F(OnboardingPageTest, UnavailableInIncognito) {
  BrowserWindowInterface* incognito = CreateIncognitoBrowser();
  auto& map = content::WebUIConfigMap::GetInstance();
  EXPECT_TRUE(map.GetConfig(browser()->GetProfile(), GURL(kUrl)));
  EXPECT_FALSE(map.GetConfig(incognito->GetProfile(), GURL(kUrl)));
}

IN_PROC_BROWSER_TEST_F(OnboardingPageTest, LabsLinkOpensOneWindow) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(),
                                           GURL("chrome://settings/labs")));
  constexpr char kClick[] = R"JS(
    (() => {
      const find = (root) => {
        const found = root.querySelector('#welcomeGuideLink');
        if (found) return found;
        for (const e of root.querySelectorAll('*')) {
          const inner = e.shadowRoot && find(e.shadowRoot);
          if (inner) return inner;
        }
        return null;
      };
      const link = find(document);
      if (!link) return 'missing';
      link.click();
      return 'ok';
    })())JS";
  ASSERT_TRUE(base::test::RunUntil([&] { return Eval(kClick) == "ok"; }));
  ASSERT_TRUE(
      base::test::RunUntil([] { return OnboardingHost::Get() != nullptr; }));
  OnboardingHost* host = OnboardingHost::Get();
  EXPECT_EQ("ok", Eval(kClick));
  EXPECT_EQ("chrome://settings/labs", contents()->GetLastCommittedURL());
  EXPECT_EQ(host, OnboardingHost::Get());

  onboarding_window::GetWidgetForTesting()->Close();
  EXPECT_TRUE(
      base::test::RunUntil([] { return OnboardingHost::Get() == nullptr; }));
}

}  // namespace

}  // namespace cloud_chrome::onboarding
