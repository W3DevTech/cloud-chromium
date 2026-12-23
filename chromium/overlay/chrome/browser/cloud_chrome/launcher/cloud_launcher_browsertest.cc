// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <atomic>
#include <memory>
#include <string>

#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/test/run_until.h"
#include "base/test/test_future.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_helper.h"
#include "chrome/browser/cloud_chrome/launcher/cloud_launcher_client.h"
#include "chrome/browser/cloud_chrome/status/cloud_status_model.h"
#include "chrome/browser/cloud_chrome/status/cloud_status_provider.h"
#include "chrome/browser/ui/browser.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/common/chrome_switches.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "chrome/test/base/ui_test_utils.h"
#include "components/prefs/pref_service.h"
#include "content/public/browser/network_service_instance.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/browser_test.h"
#include "net/base/network_change_notifier.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "net/test/embedded_test_server/http_request.h"
#include "net/test/embedded_test_server/http_response.h"
#include "services/network/test/test_network_connection_tracker.h"
#include "url/origin.h"

namespace cloud_chrome::launcher {
namespace {

constexpr char kInstallId[] = "0b6f7c1e-8f3a-4a7e-9a52-3c1d2b4e5f60";
constexpr char kInstallToken[] =
    "cci_abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQ";
constexpr char kBridgeToken[] = "bridge-token-0123456789abcdefghijklmnopqrstu";

// What the fake /api/sandbox answers.
enum class SandboxAnswer {
  kWaitlist,
  kStartingThenRunning,
  kForeignWorker,
  kUnauthorizedOnce,
  // The first two answers, then running:
  kBusyThenRunning,   // 503 with a valid "busy" body.
  kErrorsThenRunning,  // 502 without a body, then 200 that is not JSON.
  kHangThenRunning,   // No answer to the first request.
  kAlwaysBusy,
  kBadRequest,
};

// Stands in for https://cloudchromium.w3dev.app/api/*/. Like the real site,
// it answers only the trailing-slash routes.
class CloudLauncherBrowserTest : public InProcessBrowserTest {
 protected:
  void SetUpCommandLine(base::CommandLine* command_line) override {
    launcher_.RegisterRequestHandler(base::BindRepeating(
        &CloudLauncherBrowserTest::Serve, base::Unretained(this)));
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

  std::unique_ptr<net::test_server::HttpResponse> Serve(
      const net::test_server::HttpRequest& request) {
    auto response = std::make_unique<net::test_server::BasicHttpResponse>();
    response->set_content_type("application/json");
    const auto origin = request.headers.find("Origin");
    if (request.method != net::test_server::METHOD_POST ||
        origin == request.headers.end() ||
        origin->second != url::Origin::Create(launcher_.base_url()).Serialize()) {
      response->set_code(net::HTTP_FORBIDDEN);
      return response;
    }
    if (request.relative_url == "/api/installs/") {
      if (++registrations_ <= failed_registrations_) {
        if (drop_registrations_) {
          return std::make_unique<net::test_server::RawHttpResponse>("", "");
        }
        response->set_code(net::HTTP_BAD_GATEWAY);
        return response;
      }
      response->set_code(net::HTTP_CREATED);
      response->set_content(std::string("{\"installId\":\"") + kInstallId +
                            "\",\"installToken\":\"" + kInstallToken + "\"}");
      return response;
    }
    if (request.relative_url != "/api/sandbox/") {
      response->set_code(net::HTTP_NOT_FOUND);
      return response;
    }
    const auto auth = request.headers.find("Authorization");
    const bool authorized = auth != request.headers.end() &&
                            auth->second == std::string("Bearer ") +
                                                kInstallToken;
    if (!authorized) {
      response->set_code(net::HTTP_UNAUTHORIZED);
      response->set_content("{\"error\":\"unauthorized\"}");
      return response;
    }
    const int call = ++sandbox_calls_;
    const std::string running =
        "{\"state\":\"running\",\"workerOrigin\":\"" + WorkerOrigin() +
        "\",\"nativeBridgeToken\":\"" + kBridgeToken +
        "\",\"subjectId\":\"s\"}";
    switch (answer_.load()) {
      case SandboxAnswer::kBusyThenRunning:
        if (call < 3) {
          response->set_code(net::HTTP_SERVICE_UNAVAILABLE);
          response->set_content(
              "{\"state\":\"busy\",\"retryAfterSeconds\":1}");
        } else {
          response->set_content(running);
        }
        break;
      case SandboxAnswer::kErrorsThenRunning:
        if (call == 1) {
          response->set_code(net::HTTP_BAD_GATEWAY);
          response->set_content("Bad gateway");
        } else {
          response->set_content(call == 2 ? "<html>" : running);
        }
        break;
      case SandboxAnswer::kHangThenRunning:
        if (call == 1) {
          return std::make_unique<net::test_server::HungResponse>();
        }
        response->set_content(running);
        break;
      case SandboxAnswer::kAlwaysBusy:
        response->set_code(net::HTTP_SERVICE_UNAVAILABLE);
        response->set_content(
            "{\"state\":\"busy\",\"retryAfterSeconds\":1}");
        break;
      case SandboxAnswer::kBadRequest:
        response->set_code(net::HTTP_BAD_REQUEST);
        response->set_content("{\"error\":\"bad\"}");
        break;
      case SandboxAnswer::kWaitlist:
        response->set_content("{\"state\":\"waitlist\"}");
        break;
      case SandboxAnswer::kUnauthorizedOnce:
        if (call == 1) {
          response->set_code(net::HTTP_UNAUTHORIZED);
          response->set_content("{\"error\":\"unauthorized\"}");
          break;
        }
        [[fallthrough]];
      case SandboxAnswer::kStartingThenRunning:
        if (answer_.load() == SandboxAnswer::kStartingThenRunning &&
            call == 1) {
          response->set_content(
              "{\"state\":\"starting\",\"retryAfterSeconds\":1}");
          break;
        }
        response->set_content(
            "{\"state\":\"running\",\"workerOrigin\":\"" + WorkerOrigin() +
            "\",\"nativeBridgeToken\":\"" + kBridgeToken +
            "\",\"subjectId\":\"https://example.test/auth#install%3A" +
            kInstallId + "\"}");
        break;
      case SandboxAnswer::kForeignWorker:
        response->set_content(
            std::string("{\"state\":\"running\",\"workerOrigin\":"
                        "\"https://evil.example\",\"nativeBridgeToken\":\"") +
            kBridgeToken + "\",\"subjectId\":\"s\"}");
        break;
    }
    return response;
  }

  // A loopback worker origin, allowed only because the test switch is set.
  std::string WorkerOrigin() {
    return "http://127.0.0.1:" + base::NumberToString(launcher_.port());
  }

  SandboxStatus Ensure() {
    CloudLauncherClient* client = CloudLauncherClient::Get();
    EXPECT_TRUE(client);
    base::test::TestFuture<const SandboxStatus&> future;
    client->EnsureSandbox(future.GetCallback());
    return future.Get();
  }

  net::EmbeddedTestServer launcher_;
  std::atomic<SandboxAnswer> answer_{SandboxAnswer::kWaitlist};
  std::atomic<int> registrations_{0};
  std::atomic<int> failed_registrations_{0};
  std::atomic<bool> drop_registrations_{false};
  std::atomic<int> sandbox_calls_{0};
};

IN_PROC_BROWSER_TEST_F(CloudLauncherBrowserTest,
                       WaitlistKeepsTheSystemIdAndShowsItOnStatus) {
  answer_ = SandboxAnswer::kWaitlist;
  const SandboxStatus status = Ensure();
  EXPECT_EQ(SandboxStatus::Kind::kWaitlist, status.kind);
  EXPECT_EQ(kInstallId, status.install_id);
  EXPECT_FALSE(status.message.empty());
  EXPECT_EQ(1, registrations_.load());

  // The token is stored encrypted, never as plain text.
  PrefService* local_state = g_browser_process->local_state();
  EXPECT_EQ(kInstallId, local_state->GetString("cloud_chrome.install.id"));
  const std::string stored =
      local_state->GetString("cloud_chrome.install.token_encrypted");
  EXPECT_FALSE(stored.empty());
  EXPECT_EQ(std::string::npos, stored.find(kInstallToken));

  // A second Connect reuses the stored install.
  EXPECT_EQ(SandboxStatus::Kind::kWaitlist, Ensure().kind);
  EXPECT_EQ(1, registrations_.load());

  const auto checks = status::ComputeCloudStatusChecks(
      status::ComputeCloudStatusInputs(browser()));
  ASSERT_EQ(9u, checks.size());
  EXPECT_EQ("System ID", checks[2].label);
  EXPECT_EQ(status::CloudStatusState::kPass, checks[2].state);
  EXPECT_EQ(kInstallId, checks[2].detail);
  EXPECT_EQ("Cloud sandbox", checks[3].label);
  EXPECT_EQ("Waiting for approval", checks[3].detail);
}

IN_PROC_BROWSER_TEST_F(CloudLauncherBrowserTest, PollsUntilRunning) {
  answer_ = SandboxAnswer::kStartingThenRunning;
  const SandboxStatus status = Ensure();
  ASSERT_EQ(SandboxStatus::Kind::kRunning, status.kind);
  EXPECT_EQ(GURL(WorkerOrigin()), status.worker_origin.GetWithEmptyPath());
  EXPECT_EQ(kInstallToken, status.session_token);
  EXPECT_EQ(kBridgeToken, status.bridge_token);
  EXPECT_EQ(2, sandbox_calls_.load());

  // The status page keeps no tokens.
  const auto& last = CloudLauncherClient::Get()->last_status();
  ASSERT_TRUE(last.has_value());
  EXPECT_TRUE(last->session_token.empty());
  EXPECT_TRUE(last->bridge_token.empty());
  const auto checks = status::ComputeCloudStatusChecks(
      status::ComputeCloudStatusInputs(browser()));
  EXPECT_EQ(status::CloudStatusState::kPass, checks[3].state);
  EXPECT_EQ(WorkerOrigin(), checks[3].detail);
}

IN_PROC_BROWSER_TEST_F(CloudLauncherBrowserTest, RejectsAForeignWorker) {
  answer_ = SandboxAnswer::kForeignWorker;
  const SandboxStatus status = Ensure();
  EXPECT_EQ(SandboxStatus::Kind::kError, status.kind);
  EXPECT_TRUE(status.session_token.empty());
}

IN_PROC_BROWSER_TEST_F(CloudLauncherBrowserTest, ReregistersOnceAfter401) {
  answer_ = SandboxAnswer::kUnauthorizedOnce;
  const SandboxStatus status = Ensure();
  EXPECT_EQ(SandboxStatus::Kind::kRunning, status.kind);
  EXPECT_EQ(2, registrations_.load());
}

// Short enough for a test: a 20 s run, 1 s requests, 20 ms retry units.
void UseShortTimings(base::TimeDelta budget = base::Seconds(20)) {
  CloudLauncherClient::Get()->SetTimingForTesting(budget, base::Seconds(1),
                                                  base::Milliseconds(20));
}

IN_PROC_BROWSER_TEST_F(CloudLauncherBrowserTest, RetriesBusyAnsweredAs503) {
  UseShortTimings();
  answer_ = SandboxAnswer::kBusyThenRunning;
  EXPECT_EQ(SandboxStatus::Kind::kRunning, Ensure().kind);
  EXPECT_EQ(3, sandbox_calls_.load());
}

IN_PROC_BROWSER_TEST_F(CloudLauncherBrowserTest,
                       RetriesServerErrorsAndUnreadableAnswers) {
  UseShortTimings();
  answer_ = SandboxAnswer::kErrorsThenRunning;
  EXPECT_EQ(SandboxStatus::Kind::kRunning, Ensure().kind);
  EXPECT_EQ(3, sandbox_calls_.load());
}

IN_PROC_BROWSER_TEST_F(CloudLauncherBrowserTest, RetriesAfterARequestTimesOut) {
  UseShortTimings();
  answer_ = SandboxAnswer::kHangThenRunning;
  EXPECT_EQ(SandboxStatus::Kind::kRunning, Ensure().kind);
  EXPECT_EQ(2, sandbox_calls_.load());
}

// Registering is not idempotent: the launcher may have made the install before
// the error, so a run tries it at most once more.
IN_PROC_BROWSER_TEST_F(CloudLauncherBrowserTest,
                       RegistersOnceMoreAfterAServerError) {
  UseShortTimings();
  answer_ = SandboxAnswer::kStartingThenRunning;
  failed_registrations_ = 1;
  EXPECT_EQ(SandboxStatus::Kind::kRunning, Ensure().kind);
  EXPECT_EQ(2, registrations_.load());
}

IN_PROC_BROWSER_TEST_F(CloudLauncherBrowserTest,
                       StopsRegisteringAfterTwoUnclearFailures) {
  UseShortTimings();
  failed_registrations_ = 100;
  EXPECT_EQ(SandboxStatus::Kind::kError, Ensure().kind);
  EXPECT_EQ(2, registrations_.load());
  // The same when the connection drops without an answer.
  drop_registrations_ = true;
  EXPECT_EQ(SandboxStatus::Kind::kError, Ensure().kind);
  EXPECT_EQ(4, registrations_.load());
  EXPECT_EQ(0, sandbox_calls_.load());
}

IN_PROC_BROWSER_TEST_F(CloudLauncherBrowserTest, TheDeadlineNamesTheCause) {
  UseShortTimings(base::Milliseconds(200));
  answer_ = SandboxAnswer::kAlwaysBusy;
  const SandboxStatus status = Ensure();
  EXPECT_EQ(SandboxStatus::Kind::kError, status.kind);
  EXPECT_EQ("The cloud service is busy. Try again in a few minutes.",
            status.message);
}

IN_PROC_BROWSER_TEST_F(CloudLauncherBrowserTest, DoesNotRetryOtherRefusals) {
  UseShortTimings();
  answer_ = SandboxAnswer::kBadRequest;
  EXPECT_EQ(SandboxStatus::Kind::kError, Ensure().kind);
  EXPECT_EQ(1, sandbox_calls_.load());
}

IN_PROC_BROWSER_TEST_F(CloudLauncherBrowserTest, FailsAtOnceWhenOffline) {
  auto* network = network::TestNetworkConnectionTracker::GetInstance();
  network->SetConnectionType(net::NetworkChangeNotifier::CONNECTION_NONE);
  content::SetNetworkConnectionTrackerForTesting(nullptr);
  content::SetNetworkConnectionTrackerForTesting(network);
  const SandboxStatus status = Ensure();
  EXPECT_EQ("You are offline.", status.message);
  EXPECT_EQ(0, registrations_.load());
  network->SetConnectionType(
      net::NetworkChangeNotifier::CONNECTION_ETHERNET);
}

IN_PROC_BROWSER_TEST_F(CloudLauncherBrowserTest,
                       TheWaitlistMessageNamesWhatToSend) {
  answer_ = SandboxAnswer::kWaitlist;
  CloudLauncherClient* client = CloudLauncherClient::Get();
  // Signed out: the system ID.
  EXPECT_NE(std::string::npos, Ensure().message.find(kInstallId));
  // Signed in and linked: the account's email is enough.
  client->SetAccountNameCallback(base::BindRepeating([] {
    return CloudLauncherClient::AccountName{"a@example.com", true};
  }));
  EXPECT_EQ(
      "Your account a@example.com is waiting for approval. Send this email "
      "address to the CloudChromium operator.",
      Ensure().message);
  // Signed in, not linked yet: the email and the system ID.
  client->SetAccountNameCallback(base::BindRepeating([] {
    return CloudLauncherClient::AccountName{"a@example.com", false};
  }));
  const std::string unlinked = Ensure().message;
  EXPECT_NE(std::string::npos, unlinked.find("a@example.com"));
  EXPECT_NE(std::string::npos, unlinked.find(kInstallId));
}

// The tab context menu's "Move tab to Cloud" moves the tab where it is.
IN_PROC_BROWSER_TEST_F(CloudLauncherBrowserTest, MoveTabToCloudStartsInTheTab) {
  const GURL page = launcher_.GetURL("/page?q=1");
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), page));
  TabStripModel* model = browser()->tab_strip_model();
  const int index = model->active_index();
  ASSERT_TRUE(model->IsContextMenuCommandEnabled(
      index, TabStripModel::CommandMoveToCloudSpace));

  const int tabs_before = model->count();
  model->ExecuteContextMenuCommand(index,
                                   TabStripModel::CommandMoveToCloudSpace);
  auto* helper = cloud_tabs::CloudTabHelper::FromWebContents(
      model->GetActiveWebContents());
  ASSERT_TRUE(helper);
  EXPECT_TRUE(helper->moving());
  EXPECT_EQ(tabs_before, model->count());
  EXPECT_EQ(page, model->GetActiveWebContents()->GetVisibleURL());
  helper->CancelMove();

  // Not offered for non-website tabs.
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), GURL("about:blank")));
  EXPECT_FALSE(model->IsContextMenuCommandEnabled(
      model->active_index(), TabStripModel::CommandMoveToCloudSpace));
}

}  // namespace
}  // namespace cloud_chrome::launcher
