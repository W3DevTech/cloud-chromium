// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Browser tests for usage statistics (design 06-analytics, browser side), in a
// real browser process against a fake launcher on an EmbeddedTestServer. The
// fake launcher records every request that reaches it, so the tests can say
// what was sent, to where, and (just as important) that nothing was sent
// before the answer was yes or after it was no.
//
// A browser started by the test harness carries --test-type, which blocks
// analytics for the whole launch (that is the product's own rule and the first
// test checks it). The other tests lift that block with the C++ seam
// AnalyticsService::SetEligibilityForTesting(); no switch exists for it.

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/run_loop.h"
#include "base/strings/strcat.h"
#include "base/synchronization/lock.h"
#include "base/task/single_thread_task_runner.h"
#include "base/test/run_until.h"
#include "base/test/scoped_feature_list.h"
#include "base/time/time.h"
#include "base/values.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_allowlist.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_browser.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_recorder.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_service.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "chrome/browser/global_features.h"
#include "chrome/browser/ui/browser.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/cloud_chrome/analytics_prompt.h"
#include "chrome/common/chrome_switches.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "chrome/test/base/ui_test_utils.h"
#include "components/prefs/pref_service.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "net/test/embedded_test_server/http_request.h"
#include "net/test/embedded_test_server/http_response.h"
#include "ui/base/mojom/dialog_button.mojom.h"
#include "ui/base/mojom/window_open_disposition.mojom.h"
#include "ui/views/widget/widget.h"
#include "ui/views/window/dialog_delegate.h"

namespace cloud_chrome::analytics {
namespace {

constexpr char kAnsweredPref[] = "cloud_chrome.analytics.answered";
constexpr char kEnabledPref[] = "cloud_chrome.analytics.enabled";
constexpr char kIdPref[] = "cloud_chrome.analytics.id";

// Finds the first element matching `selector` anywhere in the page, through
// shadow roots. Returns null when there is none.
constexpr char kDeepQuery[] = R"JS(
  function deepQuery(selector, root = document) {
    const found = root.querySelector(selector);
    if (found) {
      return found;
    }
    for (const element of root.querySelectorAll('*')) {
      if (element.shadowRoot) {
        const inner = deepQuery(selector, element.shadowRoot);
        if (inner) {
          return inner;
        }
      }
    }
    return null;
  }
)JS";

struct Recorded {
  std::string path;
  std::string method;
  std::string body;
  std::string context_header;
  bool has_cookie = false;
  bool has_authorization = false;
};

class AnalyticsBrowserTest : public InProcessBrowserTest {
 public:
  // The dialog is disabled by default; these tests cover it.
  AnalyticsBrowserTest() {
    features_.InitAndEnableFeature(
        cloud_chrome::views::kCloudChromeAnalyticsPrompt);
  }

 protected:
  void SetUpCommandLine(base::CommandLine* command_line) override {
    InProcessBrowserTest::SetUpCommandLine(command_line);
    launcher_.RegisterRequestHandler(base::BindRepeating(
        &AnalyticsBrowserTest::Serve, base::Unretained(this)));
    ASSERT_TRUE(launcher_.InitializeAndListen());
    command_line->AppendSwitchASCII(
        "cloudchromium-launcher-origin-for-testing",
        launcher_.base_url().GetWithEmptyPath().spec());
    command_line->AppendSwitch(switches::kEnableCloudBrowsing);
  }

  void SetUpOnMainThread() override {
    launcher_.StartAcceptingConnections();
    InProcessBrowserTest::SetUpOnMainThread();
  }

  void TearDownOnMainThread() override {
    EXPECT_TRUE(launcher_.ShutdownAndWaitUntilComplete());
    InProcessBrowserTest::TearDownOnMainThread();
  }

  std::unique_ptr<net::test_server::HttpResponse> Serve(
      const net::test_server::HttpRequest& request) {
    Recorded recorded;
    recorded.path = request.relative_url;
    recorded.method = request.method_string;
    recorded.body = request.content;
    const auto context = request.headers.find(kContextHeader);
    if (context != request.headers.end()) {
      recorded.context_header = context->second;
    }
    recorded.has_cookie = request.headers.contains("Cookie");
    recorded.has_authorization = request.headers.contains("Authorization");
    {
      base::AutoLock lock(lock_);
      recorded_.push_back(std::move(recorded));
    }
    auto response = std::make_unique<net::test_server::BasicHttpResponse>();
    response->set_content_type("application/json");
    if (request.relative_url == kIngestPath) {
      response->set_code(net::HTTP_ACCEPTED);
      response->set_content("{\"accepted\":true}");
    } else {
      response->set_code(net::HTTP_NOT_FOUND);
      response->set_content("{\"error\":\"not found\"}");
    }
    return response;
  }

  std::vector<Recorded> AllRequests() {
    base::AutoLock lock(lock_);
    return recorded_;
  }

  std::vector<Recorded> IngestRequests() {
    std::vector<Recorded> result;
    for (Recorded& item : AllRequests()) {
      if (item.path == kIngestPath) {
        result.push_back(std::move(item));
      }
    }
    return result;
  }

  // Every event name that reached the ingest path, in order.
  std::vector<std::string> IngestedEvents() {
    std::vector<std::string> names;
    for (const Recorded& item : IngestRequests()) {
      std::optional<base::DictValue> body =
          base::JSONReader::ReadDict(item.body, base::JSON_PARSE_RFC);
      if (!body) {
        continue;
      }
      const base::ListValue* events = body->FindList("events");
      if (!events) {
        continue;
      }
      for (const base::Value& event : *events) {
        if (const std::string* name = event.GetDict().FindString("event")) {
          names.push_back(*name);
        }
      }
    }
    return names;
  }

  bool WaitForIngested(const std::string& event) {
    return base::test::RunUntil([&] {
      for (const std::string& name : IngestedEvents()) {
        if (name == event) {
          return true;
        }
      }
      return false;
    });
  }

  // Lets the browser run for a moment, to show that something did not happen.
  void RunFor(base::TimeDelta delay) {
    base::RunLoop loop;
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, loop.QuitClosure(), delay);
    loop.Run();
  }

  AnalyticsService* service() { return GetAnalyticsService(); }
  PrefService* local_state() { return g_browser_process->local_state(); }

  // Lifts the test run's block (the harness's own --test-type), and makes
  // sends happen within milliseconds.
  void MakeEligible() {
    ASSERT_TRUE(service());
    service()->SetEligibilityForTesting(Eligibility());
    service()->SetSendTimingForTesting(base::Milliseconds(20),
                                       base::Milliseconds(20));
    ASSERT_TRUE(service()->eligible());
  }

  // Shows the question in the active window and returns its dialog.
  ::views::DialogDelegate* ShowPrompt() {
    cloud_chrome::views::AnalyticsPromptController::MaybeStart(browser());
    auto* controller = cloud_chrome::views::AnalyticsPromptController::Get();
    EXPECT_TRUE(controller);
    if (!controller) {
      return nullptr;
    }
    controller->ShowNowForTesting();
    EXPECT_TRUE(controller->HasOpenDialog());
    ::views::Widget* widget = controller->dialog_widget_for_testing();
    return widget ? widget->widget_delegate()->AsDialogDelegate() : nullptr;
  }

  content::WebContents* OpenSection() {
    EXPECT_TRUE(ui_test_utils::NavigateToURL(
        browser(), GURL("chrome://settings/cloudAccount")));
    return browser()->tab_strip_model()->GetActiveWebContents();
  }

  std::string EvalString(content::WebContents* web_contents,
                         const std::string& expression) {
    return content::EvalJs(web_contents, base::StrCat({kDeepQuery, expression}))
        .ExtractString();
  }

  base::test::ScopedFeatureList features_;
  net::EmbeddedTestServer launcher_;
  base::Lock lock_;
  std::vector<Recorded> recorded_;
};

// A body is exactly {id, context, events:[{event, properties}]}, and every
// event and property is on the allowlist.
void ExpectAllowlisted(const Recorded& request, const std::string& id) {
  EXPECT_EQ(request.method, "POST");
  EXPECT_EQ(request.context_header, kContextUser);
  EXPECT_FALSE(request.has_cookie);
  EXPECT_FALSE(request.has_authorization);
  std::optional<base::DictValue> body = base::JSONReader::ReadDict(request.body, base::JSON_PARSE_RFC);
  ASSERT_TRUE(body) << request.body;
  EXPECT_EQ(body->size(), 3u) << request.body;
  const std::string* body_id = body->FindString("id");
  ASSERT_TRUE(body_id);
  EXPECT_EQ(*body_id, id);
  EXPECT_EQ(body->FindString("context") ? *body->FindString("context") : "",
            "user");
  const base::ListValue* events = body->FindList("events");
  ASSERT_TRUE(events);
  EXPECT_LE(events->size(), kMaxEventsPerRequest);
  for (const base::Value& entry : *events) {
    ASSERT_TRUE(entry.is_dict());
    const base::DictValue& event = entry.GetDict();
    EXPECT_EQ(event.size(), 2u);
    const std::string* name = event.FindString("event");
    ASSERT_TRUE(name);
    std::optional<Event> known = EventFromName(*name);
    ASSERT_TRUE(known) << *name;
    const base::DictValue* properties = event.FindDict("properties");
    ASSERT_TRUE(properties);
    for (const auto [key, value] : *properties) {
      bool listed = false;
      for (Property property : EventProperties(*known)) {
        listed |= key == PropertyName(property);
      }
      EXPECT_TRUE(listed) << *name << " has " << key;
      EXPECT_TRUE(value.is_string());
    }
    EXPECT_TRUE(properties->FindString("app_version"));
    EXPECT_TRUE(properties->FindString("os"));
  }
}

// A browser started by the test harness is a test run: it is never asked and
// never sends, and the switch cannot be turned on.
IN_PROC_BROWSER_TEST_F(AnalyticsBrowserTest, TestRunsAreNeverAskedAndNeverSend) {
  ASSERT_TRUE(service());
  ASSERT_TRUE(service()->started());
  EXPECT_FALSE(service()->eligible());
  EXPECT_FALSE(service()->ShouldAsk());
  EXPECT_FALSE(service()->enabled());
  EXPECT_FALSE(service()->SetEnabled(true));
  EXPECT_FALSE(service()->enabled());

  cloud_chrome::views::AnalyticsPromptController::MaybeStart(browser());
  EXPECT_FALSE(cloud_chrome::views::AnalyticsPromptController::Get());

  Record(Event::kCommandBarUsed);
  RecordError(ErrorCode::kUnknown);
  RunFor(base::Milliseconds(300));
  EXPECT_TRUE(IngestRequests().empty());
  EXPECT_EQ(service()->requests_sent_for_testing(), 0);
  EXPECT_EQ(service()->queued_events_for_testing(), 0u);
  EXPECT_TRUE(local_state()->GetString(kIdPref).empty());
  EXPECT_FALSE(local_state()->GetBoolean(kEnabledPref));
}

// As shipped: the dialog's feature is off, so a launch that could send still
// shows no question, has statistics off and contacts nothing.
class AnalyticsDefaultsBrowserTest : public AnalyticsBrowserTest {
 public:
  AnalyticsDefaultsBrowserTest() {
    features_.Reset();
    features_.Init();
  }
};

IN_PROC_BROWSER_TEST_F(AnalyticsDefaultsBrowserTest,
                       NoDialogAndStatisticsOff) {
  EXPECT_FALSE(base::FeatureList::IsEnabled(
      cloud_chrome::views::kCloudChromeAnalyticsPrompt));
  MakeEligible();

  // A new window goes through the same start as the first one.
  BrowserWindowInterface* second = CreateBrowser(browser()->GetProfile());
  cloud_chrome::views::AnalyticsPromptController::MaybeStart(second);
  EXPECT_FALSE(cloud_chrome::views::AnalyticsPromptController::Get());
  EXPECT_FALSE(service()->prompt_host());

  Record(Event::kSpaceCreated);
  RecordError(ErrorCode::kUnknown);
  RunFor(base::Milliseconds(300));
  EXPECT_FALSE(service()->enabled());
  EXPECT_FALSE(service()->answered());
  EXPECT_EQ(service()->queued_events_for_testing(), 0u);
  EXPECT_EQ(service()->requests_sent_for_testing(), 0);
  EXPECT_TRUE(local_state()->GetString(kIdPref).empty());
  EXPECT_FALSE(local_state()->GetBoolean(kEnabledPref));
  EXPECT_TRUE(AllRequests().empty());
}

// The question is shown over the page, sends nothing while it is open, and
// "Share statistics" turns it on: a new random id, then app_started, to the
// launcher's ingest path only.
IN_PROC_BROWSER_TEST_F(AnalyticsBrowserTest, YesStartsSendingToTheLauncher) {
  MakeEligible();
  EXPECT_TRUE(service()->ShouldAsk());
  EXPECT_FALSE(service()->answered());

  ::views::DialogDelegate* dialog = ShowPrompt();
  ASSERT_TRUE(dialog);
  EXPECT_EQ(dialog->GetDialogButtonLabel(ui::mojom::DialogButton::kOk),
            u"Share statistics");
  EXPECT_EQ(dialog->GetDialogButtonLabel(ui::mojom::DialogButton::kCancel),
            u"No thanks");
  // Not pre-answered: the question is open and nothing is stored or sent.
  RunFor(base::Milliseconds(300));
  EXPECT_TRUE(service()->ShouldAsk());
  EXPECT_TRUE(local_state()->GetString(kIdPref).empty());
  EXPECT_TRUE(AllRequests().empty());

  dialog->AcceptDialog();
  EXPECT_TRUE(service()->enabled());
  EXPECT_TRUE(service()->answered());
  const std::string id = local_state()->GetString(kIdPref);
  EXPECT_FALSE(id.empty());
  EXPECT_EQ(id, service()->id());

  ASSERT_TRUE(WaitForIngested("app_started"));
  const std::vector<Recorded> requests = AllRequests();
  ASSERT_FALSE(requests.empty());
  for (const Recorded& request : requests) {
    // The launcher's ingest path is the only thing that was contacted.
    EXPECT_EQ(request.path, kIngestPath);
    ExpectAllowlisted(request, id);
  }

  // Answered: the question is not asked again.
  cloud_chrome::views::AnalyticsPromptController::MaybeStart(browser());
  EXPECT_FALSE(cloud_chrome::views::AnalyticsPromptController::Get()
                   ->HasOpenDialog());
  EXPECT_FALSE(service()->ShouldAsk());
}

// "No thanks" is remembered and nothing is ever sent or stored.
IN_PROC_BROWSER_TEST_F(AnalyticsBrowserTest, NoThanksSendsNothingAndIsRemembered) {
  MakeEligible();
  ::views::DialogDelegate* dialog = ShowPrompt();
  ASSERT_TRUE(dialog);
  dialog->CancelDialog();

  EXPECT_TRUE(service()->answered());
  EXPECT_FALSE(service()->enabled());
  EXPECT_FALSE(service()->ShouldAsk());
  EXPECT_TRUE(local_state()->GetBoolean(kAnsweredPref));
  EXPECT_FALSE(local_state()->GetBoolean(kEnabledPref));
  EXPECT_TRUE(local_state()->GetString(kIdPref).empty());

  Record(Event::kSpaceCreated);
  RunFor(base::Milliseconds(300));
  EXPECT_TRUE(AllRequests().empty());
  EXPECT_EQ(service()->requests_sent_for_testing(), 0);
}

// Esc is "No thanks" too.
IN_PROC_BROWSER_TEST_F(AnalyticsBrowserTest, EscapeIsNoThanks) {
  MakeEligible();
  ASSERT_TRUE(ShowPrompt());
  auto* controller = cloud_chrome::views::AnalyticsPromptController::Get();
  controller->dialog_widget_for_testing()->CloseWithReason(
      ::views::Widget::ClosedReason::kEscKeyPressed);
  EXPECT_FALSE(controller->HasOpenDialog());
  EXPECT_TRUE(service()->answered());
  EXPECT_FALSE(service()->enabled());
  EXPECT_TRUE(local_state()->GetString(kIdPref).empty());
  RunFor(base::Milliseconds(200));
  EXPECT_TRUE(AllRequests().empty());
}

// A tab that closes under the question is not an answer: it is asked again.
IN_PROC_BROWSER_TEST_F(AnalyticsBrowserTest, ClosingTheTabLeavesTheQuestionOpen) {
  MakeEligible();
  ASSERT_TRUE(ui_test_utils::NavigateToURLWithDisposition(
      browser(), GURL("about:blank"), WindowOpenDisposition::kNewForegroundTab,
      ui_test_utils::BROWSER_TEST_WAIT_FOR_LOAD_STOP));
  ASSERT_TRUE(ShowPrompt());
  auto* controller = cloud_chrome::views::AnalyticsPromptController::Get();
  controller->SetDelaysForTesting(base::Hours(1), base::Hours(1));

  browser()->tab_strip_model()->CloseWebContentsAt(
      browser()->tab_strip_model()->active_index(),
      TabCloseTypes::CLOSE_USER_GESTURE);
  EXPECT_FALSE(controller->HasOpenDialog());
  EXPECT_FALSE(service()->answered());
  EXPECT_TRUE(service()->ShouldAsk());
  EXPECT_TRUE(local_state()->GetString(kIdPref).empty());
  EXPECT_TRUE(AllRequests().empty());

  // Later it is asked again, on the tab that is left.
  controller->ShowNowForTesting();
  EXPECT_TRUE(controller->HasOpenDialog());
}

// The dialog's link and Settings' link go to the privacy page of the
// launcher's own origin.
IN_PROC_BROWSER_TEST_F(AnalyticsBrowserTest, TheLinkOpensThePrivacyPageInANewTab) {
  MakeEligible();
  ASSERT_TRUE(ShowPrompt());
  const int tabs_before = browser()->tab_strip_model()->count();
  cloud_chrome::views::AnalyticsPromptController::Get()
      ->OpenPrivacyPageForTesting();
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return browser()->tab_strip_model()->count() == tabs_before + 1; }));
  EXPECT_EQ(browser()
                ->tab_strip_model()
                ->GetActiveWebContents()
                ->GetVisibleURL()
                .path(),
            "/privacy/");
  // Reading the page does not answer the question.
  EXPECT_TRUE(service()->ShouldAsk());
  EXPECT_TRUE(local_state()->GetString(kIdPref).empty());
}

// The Settings switch: off by default, turning it on makes an id, turning it
// off deletes it, and turning it on again makes a different one.
IN_PROC_BROWSER_TEST_F(AnalyticsBrowserTest, TheSettingsSwitchDeletesTheIdWhenOff) {
  MakeEligible();
  content::WebContents* web_contents = OpenSection();
  ASSERT_TRUE(base::test::RunUntil([&] {
    return EvalString(web_contents,
                      "(() => !!deepQuery('#analyticsToggle') ? 'yes' : 'no')()") ==
           "yes";
  }));
  const std::string checked =
      "(() => String(deepQuery('#analyticsToggle').checked))()";
  const std::string click = "deepQuery('#analyticsToggle').click();";
  EXPECT_EQ(EvalString(web_contents, checked), "false");
  EXPECT_EQ(EvalString(web_contents,
                       "(() => deepQuery('#analyticsPrivacyLink').href)()"),
            launcher_.base_url().GetWithEmptyPath().Resolve("/privacy/").spec());

  ASSERT_TRUE(content::ExecJs(web_contents, base::StrCat({kDeepQuery, click})));
  ASSERT_TRUE(base::test::RunUntil([&] { return service()->enabled(); }));
  const std::string first_id = local_state()->GetString(kIdPref);
  EXPECT_FALSE(first_id.empty());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return EvalString(web_contents, checked) == "true"; }));
  ASSERT_TRUE(WaitForIngested("app_started"));

  ASSERT_TRUE(content::ExecJs(web_contents, base::StrCat({kDeepQuery, click})));
  ASSERT_TRUE(base::test::RunUntil([&] { return !service()->enabled(); }));
  EXPECT_TRUE(local_state()->GetString(kIdPref).empty());
  EXPECT_TRUE(local_state()->GetBoolean(kAnsweredPref));
  EXPECT_FALSE(local_state()->GetBoolean(kEnabledPref));
  const size_t sent_at_opt_out = IngestedEvents().size();

  // Nothing is sent after it was turned off.
  Record(Event::kCommandBarUsed);
  RunFor(base::Milliseconds(300));
  EXPECT_EQ(IngestedEvents().size(), sent_at_opt_out);

  ASSERT_TRUE(content::ExecJs(web_contents, base::StrCat({kDeepQuery, click})));
  ASSERT_TRUE(base::test::RunUntil([&] { return service()->enabled(); }));
  const std::string second_id = local_state()->GetString(kIdPref);
  EXPECT_FALSE(second_id.empty());
  EXPECT_NE(first_id, second_id);
}

// In a launch that may never send, the switch is shown but cannot be turned
// on, and says why.
IN_PROC_BROWSER_TEST_F(AnalyticsBrowserTest, TheSwitchIsDisabledInATestRun) {
  content::WebContents* web_contents = OpenSection();
  ASSERT_TRUE(base::test::RunUntil([&] {
    return EvalString(web_contents,
                      "(() => !!deepQuery('#analyticsToggle') ? 'yes' : 'no')()") ==
           "yes";
  }));
  EXPECT_EQ(EvalString(web_contents,
                       "(() => String(deepQuery('#analyticsToggle').disabled))()"),
            "true");
  EXPECT_EQ(EvalString(web_contents,
                       "(() => deepQuery('#analyticsDescription')"
                       ".textContent.trim())()"),
            "Usage statistics are never sent from automated or test launches, "
            "so they cannot be turned on in this one.");
  // Even a message from a page cannot turn it on.
  ASSERT_TRUE(content::ExecJs(web_contents,
                              "chrome.send('cloudAnalyticsSetEnabled', [true]);"));
  RunFor(base::Milliseconds(200));
  EXPECT_FALSE(service()->enabled());
  EXPECT_TRUE(local_state()->GetString(kIdPref).empty());
}

// A real feature is counted only while the answer is yes. Creating a Space is
// space_created; after turning it off, creating another sends nothing.
IN_PROC_BROWSER_TEST_F(AnalyticsBrowserTest, FeaturesAreCountedOnlyWhileOn) {
  MakeEligible();
  ASSERT_TRUE(service()->SetEnabled(true));
  ASSERT_TRUE(WaitForIngested("app_started"));
  const std::string id = service()->id();

  spaces::SpaceBrowserService* spaces =
      g_browser_process->GetFeatures()->space_browser_service();
  ASSERT_TRUE(spaces);
  spaces->CreateLocalSpace();
  ASSERT_TRUE(WaitForIngested("space_created"));
  for (const Recorded& request : AllRequests()) {
    EXPECT_EQ(request.path, kIngestPath);
    ExpectAllowlisted(request, id);
  }

  ASSERT_TRUE(service()->SetEnabled(false));
  const size_t sent = IngestedEvents().size();
  spaces->CreateLocalSpace();
  RunFor(base::Milliseconds(400));
  EXPECT_EQ(IngestedEvents().size(), sent);
  EXPECT_TRUE(local_state()->GetString(kIdPref).empty());
}

}  // namespace
}  // namespace cloud_chrome::analytics
