// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Browser tests for the "CloudChromium account" section of chrome://settings
// (design 04-account-sync, section B steps 3 and 4) against a fake launcher on
// an EmbeddedTestServer: the signed-out and signed-in states, signing out,
// the "Sync open tabs" toggle, and that Chromium's Google sign-in is not
// offered anywhere.

#include <atomic>
#include <memory>
#include <string>

#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/strings/strcat.h"
#include "base/test/run_until.h"
#include "base/test/test_future.h"
#include "base/time/time.h"
#include "base/values.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/account/cloud_account_service.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/signin/account_consistency_mode_manager.h"
#include "chrome/browser/ui/accelerator_utils.h"
#include "chrome/browser/ui/browser.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/toolbar/app_menu_model.h"
#include "chrome/common/chrome_switches.h"
#include "chrome/common/pref_names.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "chrome/test/base/ui_test_utils.h"
#include "components/prefs/pref_service.h"
#include "components/signin/public/base/account_consistency_method.h"
#include "components/signin/public/base/signin_pref_names.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "net/base/url_util.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "net/test/embedded_test_server/http_request.h"
#include "net/test/embedded_test_server/http_response.h"
#include "net/traffic_annotation/network_traffic_annotation_test_helper.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "ui/menus/simple_menu_model.h"
#include "url/origin.h"

namespace cloud_chrome::account {
namespace {

constexpr char kInstallId[] = "5d0a4a52-1c58-4d6c-bd0b-6f1c0a9d7e11";
constexpr char kInstallToken[] =
    "cci_settingsabcdefghijklmnopqrstuvwxyzABCDEF";
constexpr char kSessionToken[] = "session-token-settings-0123456789abcdefgh";
constexpr char kEmail[] = "grace@example.test";
constexpr char kSubject[] = "https://example.test/auth#user-2";
constexpr char kState[] = "state-settings-0123456789abcdefghij";
constexpr char kCode[] = "code-settings-0123456789abcdefghij";
constexpr char kFlowId[] = "flow-settings-0123456789abcdefghij";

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

class CloudAccountSettingsBrowserTest : public InProcessBrowserTest {
 protected:
  void SetUpCommandLine(base::CommandLine* command_line) override {
    InProcessBrowserTest::SetUpCommandLine(command_line);
    launcher_.RegisterRequestHandler(base::BindRepeating(
        &CloudAccountSettingsBrowserTest::Serve, base::Unretained(this)));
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
    approval_loader_.reset();
    EXPECT_TRUE(launcher_.ShutdownAndWaitUntilComplete());
    InProcessBrowserTest::TearDownOnMainThread();
  }

  std::unique_ptr<net::test_server::HttpResponse> Serve(
      const net::test_server::HttpRequest& request) {
    auto response = std::make_unique<net::test_server::BasicHttpResponse>();
    response->set_content_type("application/json");
    const auto origin = request.headers.find("Origin");
    if (request.method != net::test_server::METHOD_POST ||
        origin == request.headers.end() ||
        origin->second !=
            url::Origin::Create(launcher_.base_url()).Serialize()) {
      response->set_code(net::HTTP_FORBIDDEN);
      return response;
    }
    const auto auth = request.headers.find("Authorization");
    const std::string bearer =
        auth == request.headers.end() ? std::string() : auth->second;
    const std::optional<base::DictValue> body =
        base::JSONReader::ReadDict(request.content, base::JSON_PARSE_RFC);

    if (request.relative_url == "/api/installs/") {
      response->set_code(net::HTTP_CREATED);
      response->set_content(std::string("{\"installId\":\"") + kInstallId +
                            "\",\"installToken\":\"" + kInstallToken + "\"}");
    } else if (request.relative_url == "/api/product/login/start/") {
      response->set_code(net::HTTP_CREATED);
      response->set_content(
          std::string("{\"flowId\":\"") + kFlowId + "\",\"state\":\"" +
          kState + "\",\"authorizationUrl\":\"" +
          launcher_
              .GetURL(std::string("/auth/authorize?flow=") + kFlowId +
                      "&state=" + kState)
              .spec() +
          "\"}");
    } else if (request.relative_url == "/api/product/login/complete/") {
      const std::string* code = body ? body->FindString("code") : nullptr;
      if (!code || *code != kCode) {
        response->set_code(net::HTTP_BAD_REQUEST);
        response->set_content("{\"error\":\"LOGIN_CODE_INVALID\"}");
        return response;
      }
      response->set_code(net::HTTP_CREATED);
      response->set_content(
          std::string("{\"sessionId\":\"") + kSessionToken +
          "\",\"subjectId\":\"" + kSubject + "\",\"email\":\"" + kEmail +
          "\",\"credentialType\":\"product-session\",\"expiresAtMs\":" +
          base::NumberToString((base::Time::Now() + base::Days(1))
                                   .InMillisecondsFSinceUnixEpoch()) +
          "}");
    } else if (request.relative_url == "/api/installs/link/") {
      response->set_code(bearer == std::string("Bearer ") + kSessionToken
                             ? net::HTTP_OK
                             : net::HTTP_UNAUTHORIZED);
      response->set_content("{\"status\":\"linked\"}");
    } else if (request.relative_url == "/api/installs/unlink/") {
      ++unlink_calls_;
      response->set_content("{\"status\":\"unlinked\"}");
    } else if (request.relative_url == "/api/product/logout/") {
      ++revoke_calls_;
      response->set_content("{\"status\":\"revoked\"}");
    } else {
      response->set_code(net::HTTP_NOT_FOUND);
    }
    return response;
  }

  CloudAccountService* service() { return CloudAccountService::Get(); }

  // Stands in for the user's browser finishing the sign-in page.
  void ApproveInBrowser(const GURL& authorization) {
    std::string state;
    ASSERT_TRUE(net::GetValueForKeyInQuery(authorization, "state", &state));
    auto request = std::make_unique<network::ResourceRequest>();
    request->url = GURL(std::string("http://127.0.0.1:49152/callback?code=") +
                        kCode + "&state=" + state);
    approval_loader_ = network::SimpleURLLoader::Create(
        std::move(request), TRAFFIC_ANNOTATION_FOR_TESTS);
    approval_loader_->DownloadToString(
        g_browser_process->shared_url_loader_factory().get(),
        base::BindOnce([](std::optional<std::string>) {}), 4096);
  }

  bool SignInAndWaitForLink() {
    base::test::TestFuture<bool, const std::string&> result;
    service()->SignIn(
        base::BindOnce(&CloudAccountSettingsBrowserTest::ApproveInBrowser,
                       base::Unretained(this)),
        result.GetCallback());
    if (!result.Get<0>()) {
      return false;
    }
    return base::test::RunUntil([&] { return service()->linked(); });
  }

  content::WebContents* OpenSection() {
    EXPECT_TRUE(ui_test_utils::NavigateToURL(
        browser(), GURL("chrome://settings/cloudAccount")));
    return browser()->tab_strip_model()->GetActiveWebContents();
  }

  // The text of the first element matching `selector`, or "<none>".
  std::string TextOf(content::WebContents* web_contents,
                     const std::string& selector) {
    return content::EvalJs(
               web_contents,
               base::StrCat({kDeepQuery, "(() => { const e = deepQuery('",
                             selector,
                             "'); return e ? e.textContent.trim() : '<none>';"
                             " })()"}))
        .ExtractString();
  }

  bool WaitForText(content::WebContents* web_contents,
                   const std::string& selector,
                   const std::string& expected) {
    return base::test::RunUntil(
        [&] { return TextOf(web_contents, selector) == expected; });
  }

  bool Exists(content::WebContents* web_contents,
              const std::string& selector) {
    return TextOf(web_contents, selector) != "<none>";
  }

  bool WaitForExistence(content::WebContents* web_contents,
                        const std::string& selector,
                        bool exists) {
    return base::test::RunUntil(
        [&] { return Exists(web_contents, selector) == exists; });
  }

  net::EmbeddedTestServer launcher_;
  std::unique_ptr<network::SimpleURLLoader> approval_loader_;
  std::atomic<int> unlink_calls_{0};
  std::atomic<int> revoke_calls_{0};
};

// Before signing in the section offers "Sign in", has no email, and shows no
// system ID or sandbox yet.
IN_PROC_BROWSER_TEST_F(CloudAccountSettingsBrowserTest, SignedOutState) {
  content::WebContents* web_contents = OpenSection();
  ASSERT_TRUE(WaitForExistence(web_contents, "settings-cloud-account-page",
                               true));
  ASSERT_TRUE(WaitForExistence(web_contents, "#signIn", true));
  EXPECT_FALSE(Exists(web_contents, "#email"));
  EXPECT_FALSE(Exists(web_contents, "#signOut"));
  EXPECT_EQ("Not signed in", TextOf(web_contents, "#signedOutTitle"));
  EXPECT_EQ("Not registered yet", TextOf(web_contents, "#systemId"));
  EXPECT_EQ("Not started", TextOf(web_contents, "#sandbox"));
  EXPECT_TRUE(Exists(web_contents, "#tabSync"));
}

// After signing in the section shows the email and this install's system ID
// and offers "Sign out", which signs out through the account service.
IN_PROC_BROWSER_TEST_F(CloudAccountSettingsBrowserTest, SignedInState) {
  ASSERT_TRUE(SignInAndWaitForLink());
  content::WebContents* web_contents = OpenSection();
  ASSERT_TRUE(WaitForText(web_contents, "#email", kEmail));
  EXPECT_FALSE(Exists(web_contents, "#signIn"));
  EXPECT_TRUE(Exists(web_contents, "#signOut"));
  EXPECT_EQ(kInstallId, TextOf(web_contents, "#systemId"));
  EXPECT_EQ("Not started", TextOf(web_contents, "#sandbox"));

  // "Sign out" signs out; the page follows without being reloaded.
  ASSERT_TRUE(content::ExecJs(
      web_contents, base::StrCat({kDeepQuery,
                                  "deepQuery('#signOut').click();"})));
  ASSERT_TRUE(WaitForExistence(web_contents, "#signIn", true));
  EXPECT_FALSE(Exists(web_contents, "#email"));
  EXPECT_FALSE(service()->signed_in());
  EXPECT_EQ(1, unlink_calls_.load());
  EXPECT_EQ(1, revoke_calls_.load());
}

// The page follows a sign-in that finishes while it is open.
IN_PROC_BROWSER_TEST_F(CloudAccountSettingsBrowserTest, FollowsSignIn) {
  content::WebContents* web_contents = OpenSection();
  ASSERT_TRUE(WaitForExistence(web_contents, "#signIn", true));
  ASSERT_TRUE(SignInAndWaitForLink());
  ASSERT_TRUE(WaitForText(web_contents, "#email", kEmail));
}

// "Sync open tabs" is on by default and the toggle saves the profile pref.
IN_PROC_BROWSER_TEST_F(CloudAccountSettingsBrowserTest, TabSyncToggleSaves) {
  PrefService* prefs = browser()->GetProfile()->GetPrefs();
  EXPECT_TRUE(prefs->GetBoolean(prefs::kCloudChromeTabSyncEnabled));
  EXPECT_EQ("cloud_chrome.tab_sync_enabled",
            std::string(prefs::kCloudChromeTabSyncEnabled));

  content::WebContents* web_contents = OpenSection();
  ASSERT_TRUE(WaitForExistence(web_contents, "#tabSync", true));
  EXPECT_EQ("Sync open tabs",
            content::EvalJs(web_contents,
                            base::StrCat({kDeepQuery,
                                          "deepQuery('#tabSync').label"}))
                .ExtractString());

  const std::string click = base::StrCat(
      {kDeepQuery,
       "deepQuery('#tabSync').shadowRoot.querySelector('cr-toggle').click();"});
  ASSERT_TRUE(content::ExecJs(web_contents, click));
  ASSERT_TRUE(base::test::RunUntil([&] {
    return !prefs->GetBoolean(prefs::kCloudChromeTabSyncEnabled);
  }));
  ASSERT_TRUE(content::ExecJs(web_contents, click));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return prefs->GetBoolean(prefs::kCloudChromeTabSyncEnabled); }));
}

// Chromium's Google sign-in is not offered: the pref defaults to off, the
// "You and Google" section is gone from settings, and neither menu has a
// sign-in or sync promo.
IN_PROC_BROWSER_TEST_F(CloudAccountSettingsBrowserTest,
                       GoogleSigninIsNotOffered) {
  PrefService* prefs = browser()->GetProfile()->GetPrefs();
  EXPECT_FALSE(prefs->GetBoolean(prefs::kSigninAllowedOnNextStartup));
  EXPECT_FALSE(prefs->GetBoolean(prefs::kSigninAllowed));
  EXPECT_NE(signin::AccountConsistencyMethod::kDice,
            AccountConsistencyModeManager::GetMethodForProfile(
                browser()->GetProfile()));

  // Settings: the account section is there; "You and Google" is not.
  content::WebContents* web_contents = OpenSection();
  ASSERT_TRUE(WaitForExistence(web_contents, "settings-cloud-account-page",
                               true));
  EXPECT_FALSE(Exists(web_contents, "settings-people-page-index"));
  EXPECT_FALSE(Exists(web_contents, "settings-sync-account-control"));
  EXPECT_TRUE(content::EvalJs(web_contents,
                              base::StrCat({kDeepQuery,
                                            "deepQuery('#people').hidden"}))
                  .ExtractBool());

  // App menu: no sign-in or sync rows in the profile submenu.
  AppMenuModel model(AcceleratorProviderForBrowser(browser()),
                     browser());
  model.Init();
  const size_t profile_menu_index =
      model.GetIndexOfCommandId(AppMenuModel::kProfileMenuPlaceholder).value();
  auto* profile_menu = static_cast<ui::SimpleMenuModel*>(
      model.GetSubmenuModelAt(profile_menu_index));
  EXPECT_FALSE(profile_menu->GetIndexOfCommandId(IDC_SHOW_SIGNIN).has_value());
  EXPECT_FALSE(profile_menu->GetIndexOfCommandId(IDC_TURN_ON_SYNC).has_value());
}

}  // namespace
}  // namespace cloud_chrome::account
