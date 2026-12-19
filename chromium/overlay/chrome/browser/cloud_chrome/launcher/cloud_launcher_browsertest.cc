// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <atomic>
#include <memory>
#include <string>

#include "base/command_line.h"
#include "base/strings/escape.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/test/run_until.h"
#include "base/test/test_future.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/launcher/cloud_launcher_client.h"
#include "chrome/browser/cloud_chrome/status/cloud_status_model.h"
#include "chrome/browser/cloud_chrome/status/cloud_status_provider.h"
#include "chrome/browser/ui/browser.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/common/chrome_switches.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "chrome/test/base/ui_test_utils.h"
#include "components/prefs/pref_service.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/browser_test.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "net/test/embedded_test_server/http_request.h"
#include "net/test/embedded_test_server/http_response.h"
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
      ++registrations_;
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
    switch (answer_.load()) {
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

// The tab context menu's "Move tab to Cloud Space…" opens the Cloud page for
// that tab's URL.
IN_PROC_BROWSER_TEST_F(CloudLauncherBrowserTest, MoveTabToCloudSpaceOpensPage) {
  const GURL page = launcher_.GetURL("/page?q=1");
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), page));
  TabStripModel* model = browser()->tab_strip_model();
  const int index = model->active_index();
  ASSERT_TRUE(model->IsContextMenuCommandEnabled(
      index, TabStripModel::CommandMoveToCloudSpace));

  const int tabs_before = model->count();
  model->ExecuteContextMenuCommand(index,
                                   TabStripModel::CommandMoveToCloudSpace);
  ASSERT_TRUE(base::test::RunUntil([&] { return model->count() > tabs_before; }));
  content::WebContents* opened = model->GetActiveWebContents();
  const GURL expected(
      "chrome://cloud-chrome-remote/?move=" +
      base::EscapeQueryParamValue(page.spec(), /*use_plus=*/false));
  EXPECT_TRUE(base::test::RunUntil([&] {
    return opened->GetVisibleURL() == expected;
  }));

  // Not offered for non-website tabs.
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), GURL("about:blank")));
  EXPECT_FALSE(model->IsContextMenuCommandEnabled(
      model->active_index(), TabStripModel::CommandMoveToCloudSpace));
}

}  // namespace
}  // namespace cloud_chrome::launcher
