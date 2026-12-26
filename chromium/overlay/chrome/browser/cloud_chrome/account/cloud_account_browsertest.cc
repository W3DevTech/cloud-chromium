// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Browser tests for CloudAccountService against a fake launcher on an
// EmbeddedTestServer: the PKCE loopback sign-in, the encrypted session that
// survives a restart (the PRE_ test), linking this install to the account,
// sign-out and the account rows of chrome://cloud-chrome-status.

#include <arpa/inet.h>
#include <sys/socket.h>

#include <atomic>
#include <memory>
#include <string>
#include <string_view>

#include "base/base64.h"
#include "base/command_line.h"
#include "base/files/scoped_file.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/synchronization/lock.h"
#include "base/test/bind.h"
#include "base/test/run_until.h"
#include "base/test/test_future.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/account/cloud_account_service.h"
#include "chrome/browser/cloud_chrome/status/cloud_status_model.h"
#include "chrome/browser/cloud_chrome/status/cloud_status_provider.h"
#include "chrome/browser/ui/browser.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/common/chrome_switches.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "chrome/test/base/ui_test_utils.h"
#include "components/prefs/pref_service.h"
#include "content/public/browser/storage_partition.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "net/base/url_util.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "net/test/embedded_test_server/http_request.h"
#include "net/test/embedded_test_server/http_response.h"
#include "net/traffic_annotation/network_traffic_annotation_test_helper.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "url/origin.h"

namespace cloud_chrome::account {
namespace {

// A PRE_ test and the test that follows it must see the same origin, because a
// session is only valid for the origin that issued it. Only those chains use a
// fixed port (each its own, none shared with another suite); every other test
// takes an ephemeral one, so parallel test processes never race for a port.
constexpr int kRestartPort = 39517;
constexpr int kExpiredLinkedPort = 39523;
constexpr int kExpiredUnlinkedPort = 39524;
constexpr int kOtherOriginPreTestPort = 39525;
constexpr int kOtherOriginTestPort = 39526;

constexpr char kInstallId[] = "0b6f7c1e-8f3a-4a7e-9a52-3c1d2b4e5f60";
constexpr char kInstallToken[] =
    "cci_abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQ";
constexpr char kSessionToken[] = "session-token-0123456789abcdefghijklmnop";
constexpr char kEmail[] = "ada@example.test";
constexpr char kSubject[] = "https://example.test/auth#user-1";
constexpr char kState[] = "state-0123456789abcdefghijklmnop";
constexpr char kCode[] = "code-0123456789abcdefghijklmnop";
constexpr char kFlowId[] = "flow-0123456789abcdefghijklmnop";

// Stands in for https://cloudchromium.w3dev.app. Like the real site it serves
// only the trailing-slash routes and checks Origin on POSTs.
class CloudAccountBrowserTest : public InProcessBrowserTest {
 protected:
  // 0 is an ephemeral port.
  virtual int Port() const { return 0; }
  virtual base::TimeDelta SessionLifetime() const { return base::Days(1); }

  void SetUpCommandLine(base::CommandLine* command_line) override {
    InProcessBrowserTest::SetUpCommandLine(command_line);
    launcher_.RegisterRequestHandler(base::BindRepeating(
        &CloudAccountBrowserTest::Serve, base::Unretained(this)));
    ASSERT_TRUE(launcher_.InitializeAndListen(Port()));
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
    const std::string bearer = Header(request, "Authorization");
    const std::optional<base::DictValue> body =
        base::JSONReader::ReadDict(request.content, base::JSON_PARSE_RFC);

    if (request.relative_url == "/api/installs/") {
      response->set_code(net::HTTP_CREATED);
      response->set_content(std::string("{\"installId\":\"") + kInstallId +
                            "\",\"installToken\":\"" + kInstallToken + "\"}");
    } else if (request.relative_url == "/api/product/login/start/") {
      ++login_starts_;
      response->set_code(net::HTTP_CREATED);
      const std::string authorization =
          foreign_authorization_
              ? "https://evil.example/auth/authorize?flow=x"
              : launcher_.GetURL(std::string("/auth/authorize?flow=") +
                                 kFlowId + "&state=" + kState)
                    .spec();
      response->set_content(std::string("{\"flowId\":\"") + kFlowId +
                            "\",\"state\":\"" + kState +
                            "\",\"authorizationUrl\":\"" + authorization +
                            "\"}");
    } else if (request.relative_url == "/api/product/login/complete/") {
      const std::string* code = body ? body->FindString("code") : nullptr;
      const std::string* flow = body ? body->FindString("flowId") : nullptr;
      if (!code || *code != kCode || !flow || *flow != kFlowId) {
        response->set_code(net::HTTP_BAD_REQUEST);
        response->set_content("{\"error\":\"LOGIN_CODE_INVALID\"}");
        return response;
      }
      response->set_code(net::HTTP_CREATED);
      response->set_content(
          std::string("{\"sessionId\":\"") + kSessionToken +
          "\",\"subjectId\":\"" + kSubject + "\",\"email\":\"" + kEmail +
          "\",\"credentialType\":\"product-session\",\"expiresAtMs\":" +
          base::NumberToString(
              (base::Time::Now() + SessionLifetime())
                  .InMillisecondsFSinceUnixEpoch()) +
          "}");
    } else if (request.relative_url == "/api/installs/link/") {
      const std::string* install_token =
          body ? body->FindString("installToken") : nullptr;
      {
        base::AutoLock lock(lock_);
        last_link_bearer_ = bearer;
        last_link_install_token_ = install_token ? *install_token : "";
      }
      ++link_calls_;
      if (bearer != std::string("Bearer ") + kSessionToken ||
          !install_token || *install_token != kInstallToken) {
        response->set_code(net::HTTP_UNAUTHORIZED);
        response->set_content("{\"error\":\"NOT_AUTHORIZED\"}");
      } else if (linked_elsewhere_) {
        response->set_code(net::HTTP_CONFLICT);
        response->set_content(
            "{\"errorCode\":\"INSTALL_LINKED_TO_OTHER_ACCOUNT\"}");
      } else {
        response->set_code(static_cast<net::HttpStatusCode>(link_status_.load()));
        response->set_content("{\"status\":\"linked\"}");
      }
    } else if (request.relative_url == "/api/installs/unlink/") {
      ++unlink_calls_;
      {
        base::AutoLock lock(lock_);
        last_unlink_bearer_ = bearer;
      }
      response->set_code(
          static_cast<net::HttpStatusCode>(unlink_status_.load()));
      if (unlink_status_ == 200) {
        linked_elsewhere_ = false;
      }
      response->set_content("{\"status\":\"unlinked\"}");
    } else if (request.relative_url == "/api/product/logout/") {
      ++revoke_calls_;
      response->set_code(
          bearer != std::string("Bearer ") + kSessionToken
              ? net::HTTP_UNAUTHORIZED
              : static_cast<net::HttpStatusCode>(revoke_status_.load()));
      response->set_content("{\"status\":\"revoked\"}");
    } else {
      response->set_code(net::HTTP_NOT_FOUND);
    }
    return response;
  }

  static std::string Header(const net::test_server::HttpRequest& request,
                            const std::string& name) {
    const auto it = request.headers.find(name);
    return it == request.headers.end() ? std::string() : it->second;
  }

  CloudAccountService* service() { return CloudAccountService::Get(); }

  // Stands in for the user's browser: after the user approves on the sign-in
  // page, the site redirects the browser to the loopback callback.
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

  // Signs in through the real loopback flow. Returns the callback's result.
  bool SignIn(std::string* message = nullptr) {
    base::test::TestFuture<bool, const std::string&> result;
    service()->SignIn(
        base::BindOnce(&CloudAccountBrowserTest::ApproveInBrowser,
                       base::Unretained(this)),
        result.GetCallback());
    if (message) {
      *message = result.Get<1>();
    }
    return result.Get<0>();
  }

  bool SignInAndWaitForLink() {
    if (!SignIn()) {
      return false;
    }
    return base::test::RunUntil([&] { return service()->linked(); });
  }

  std::vector<status::CloudStatusCheck> StatusChecks() {
    return status::ComputeCloudStatusChecks(
        status::ComputeCloudStatusInputs(browser()));
  }

  static const status::CloudStatusCheck* Find(
      const std::vector<status::CloudStatusCheck>& checks,
      std::string_view label) {
    for (const status::CloudStatusCheck& check : checks) {
      if (check.label == label) {
        return &check;
      }
    }
    return nullptr;
  }

  // Starts a sign-in the user never approves, and returns once the loopback
  // listener is waiting for the browser.
  void StartUnapprovedSignIn(
      base::test::TestFuture<bool, const std::string&>& result) {
    bool opened = false;
    service()->SignIn(
        base::BindLambdaForTesting([&](const GURL&) { opened = true; }),
        result.GetCallback());
    ASSERT_TRUE(base::test::RunUntil([&] { return opened; }));
  }

  // A plain connection to the loopback listener, as any local program can make.
  static base::ScopedFD ConnectToListener() {
    base::ScopedFD fd(socket(AF_INET, SOCK_STREAM, 0));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(49152);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd.get(), reinterpret_cast<sockaddr*>(&address),
                sizeof(address)) != 0) {
      return {};
    }
    return fd;
  }

  net::EmbeddedTestServer launcher_;
  std::unique_ptr<network::SimpleURLLoader> approval_loader_;
  base::Lock lock_;
  std::string last_link_bearer_;
  std::string last_link_install_token_;
  std::string last_unlink_bearer_;
  std::atomic<int> login_starts_{0};
  std::atomic<int> link_calls_{0};
  std::atomic<int> unlink_calls_{0};
  std::atomic<int> revoke_calls_{0};
  std::atomic<int> link_status_{200};
  std::atomic<int> unlink_status_{200};
  std::atomic<int> revoke_status_{200};
  // The server still has this install linked to another account until an
  // unlink succeeds.
  std::atomic<bool> linked_elsewhere_{false};
  std::atomic<bool> foreign_authorization_{false};
};

// Restart chains: each keeps the same origin before and after the restart.
class CloudAccountRestartBrowserTest : public CloudAccountBrowserTest {
 protected:
  int Port() const override { return kRestartPort; }
};

// A session that runs out within seconds, as the real one does within
// minutes to hours (15 minutes by default, 24 hours at most).
class CloudAccountShortSessionBrowserTest : public CloudAccountBrowserTest {
 protected:
  base::TimeDelta SessionLifetime() const override { return base::Seconds(3); }
  bool SessionHasExpired() {
    return base::test::RunUntil([&] { return !service()->session_valid(); });
  }
};

class CloudAccountExpiredLinkedBrowserTest
    : public CloudAccountShortSessionBrowserTest {
 protected:
  int Port() const override { return kExpiredLinkedPort; }
};

class CloudAccountExpiredUnlinkedBrowserTest
    : public CloudAccountShortSessionBrowserTest {
 protected:
  int Port() const override { return kExpiredUnlinkedPort; }
};

// The saved session was issued by another product origin.
class CloudAccountOtherOriginBrowserTest : public CloudAccountBrowserTest {
 protected:
  int Port() const override {
    return std::string_view(::testing::UnitTest::GetInstance()
                                ->current_test_info()
                                ->name())
                   .starts_with("PRE_")
               ? kOtherOriginPreTestPort
               : kOtherOriginTestPort;
  }
};

// Signing in works end to end and links this install, with the install token
// from the install client. The session is stored encrypted. The next test
// restarts the browser and finds it again.
IN_PROC_BROWSER_TEST_F(CloudAccountRestartBrowserTest,
                       PRE_SessionPersistsAcrossRestart) {
  ASSERT_TRUE(base::test::RunUntil([&] { return service()->loaded(); }));
  EXPECT_FALSE(service()->signed_in());
  const auto before = StatusChecks();
  ASSERT_NE(nullptr, Find(before, "Account"));
  EXPECT_EQ("Not signed in", Find(before, "Account")->detail);
  EXPECT_EQ(status::CloudStatusState::kUnknown, Find(before, "Account")->state);

  ASSERT_TRUE(SignInAndWaitForLink());
  EXPECT_TRUE(service()->signed_in());
  EXPECT_EQ(kEmail, service()->email());
  EXPECT_EQ(kSubject, service()->subject_id());
  EXPECT_EQ(1, login_starts_.load());

  // The link carried the account session as bearer and this install's token.
  EXPECT_EQ(1, link_calls_.load());
  {
    base::AutoLock lock(lock_);
    EXPECT_EQ(std::string("Bearer ") + kSessionToken, last_link_bearer_);
    EXPECT_EQ(kInstallToken, last_link_install_token_);
  }

  // The session, email and subject are in Local State only as ciphertext.
  PrefService* local_state = g_browser_process->local_state();
  const std::string stored =
      local_state->GetString("cloud_chrome.account.session_encrypted");
  ASSERT_FALSE(stored.empty());
  std::string raw;
  ASSERT_TRUE(base::Base64Decode(stored, &raw));
  for (const std::string_view secret : {std::string_view(kSessionToken),
                                        std::string_view(kEmail),
                                        std::string_view(kSubject)}) {
    EXPECT_EQ(std::string::npos, stored.find(secret)) << secret;
    EXPECT_EQ(std::string::npos, raw.find(secret)) << secret;
  }
  EXPECT_TRUE(local_state->GetBoolean("cloud_chrome.account.linked"));

  // Status rows.
  const auto checks = StatusChecks();
  const status::CloudStatusCheck* account = Find(checks, "Account");
  ASSERT_NE(nullptr, account);
  EXPECT_EQ(status::CloudStatusState::kPass, account->state);
  EXPECT_EQ(kEmail, account->detail);
  const status::CloudStatusCheck* linked = Find(checks, "Linked");
  ASSERT_NE(nullptr, linked);
  EXPECT_EQ(status::CloudStatusState::kPass, linked->state);
  EXPECT_EQ("Yes", linked->detail);
  EXPECT_NE(nullptr, Find(checks, "Cloud sandbox"));
}

IN_PROC_BROWSER_TEST_F(CloudAccountRestartBrowserTest,
                       SessionPersistsAcrossRestart) {
  ASSERT_TRUE(base::test::RunUntil([&] { return service()->loaded(); }));
  EXPECT_TRUE(service()->signed_in());
  EXPECT_EQ(kEmail, service()->email());
  EXPECT_EQ(kSubject, service()->subject_id());
  EXPECT_EQ(kSessionToken, service()->session_token());
  EXPECT_TRUE(service()->linked());

  // Nothing signed in again, and a linked install does not link twice.
  EXPECT_EQ(0, login_starts_.load());
  EXPECT_EQ(0, link_calls_.load());

  const auto checks = StatusChecks();
  EXPECT_EQ(kEmail, Find(checks, "Account")->detail);
  EXPECT_EQ(status::CloudStatusState::kPass, Find(checks, "Linked")->state);
}

// Signing out unlinks this install (with its own token), revokes the session
// and forgets everything.
IN_PROC_BROWSER_TEST_F(CloudAccountBrowserTest, SignOutClearsTheSession) {
  ASSERT_TRUE(SignInAndWaitForLink());

  base::test::TestFuture<bool> result;
  service()->SignOut(result.GetCallback());
  EXPECT_TRUE(result.Get());

  EXPECT_EQ(1, unlink_calls_.load());
  {
    base::AutoLock lock(lock_);
    EXPECT_EQ(std::string("Bearer ") + kInstallToken, last_unlink_bearer_);
  }
  EXPECT_EQ(1, revoke_calls_.load());
  EXPECT_FALSE(service()->signed_in());
  EXPECT_FALSE(service()->linked());
  EXPECT_TRUE(service()->session_token().empty());
  EXPECT_TRUE(service()->email().empty());

  PrefService* local_state = g_browser_process->local_state();
  EXPECT_TRUE(
      local_state->GetString("cloud_chrome.account.session_encrypted").empty());
  EXPECT_FALSE(local_state->GetBoolean("cloud_chrome.account.linked"));

  const auto checks = StatusChecks();
  EXPECT_EQ("Not signed in", Find(checks, "Account")->detail);
  EXPECT_EQ("No", Find(checks, "Linked")->detail);

  // Signing out again is a no-op that still succeeds.
  base::test::TestFuture<bool> again;
  service()->SignOut(again.GetCallback());
  EXPECT_TRUE(again.Get());
  EXPECT_EQ(1, revoke_calls_.load());
}

// A failed link is reported on the status page, and Link() retries it.
IN_PROC_BROWSER_TEST_F(CloudAccountBrowserTest, LinkFailureIsRetried) {
  link_status_ = 500;
  ASSERT_TRUE(SignIn());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return !service()->link_error().empty(); }));
  EXPECT_TRUE(service()->signed_in());
  EXPECT_FALSE(service()->linked());
  const auto failed = StatusChecks();
  EXPECT_EQ(status::CloudStatusState::kPass, Find(failed, "Account")->state);
  EXPECT_EQ(status::CloudStatusState::kFail, Find(failed, "Linked")->state);

  link_status_ = 200;
  service()->Link();
  ASSERT_TRUE(base::test::RunUntil([&] { return service()->linked(); }));
  EXPECT_TRUE(service()->link_error().empty());
  EXPECT_EQ(2, link_calls_.load());
  EXPECT_EQ(status::CloudStatusState::kPass,
            Find(StatusChecks(), "Linked")->state);
}

// The unlink failing (server error) must not forget the account: the server
// still has the install linked, so sign-out reports failure and everything
// stays for a retry.
IN_PROC_BROWSER_TEST_F(CloudAccountBrowserTest, SignOutKeepsAccountWhenUnlinkFails) {
  ASSERT_TRUE(SignInAndWaitForLink());
  unlink_status_ = 500;

  base::test::TestFuture<bool> failed;
  service()->SignOut(failed.GetCallback());
  EXPECT_FALSE(failed.Get());
  EXPECT_EQ(1, unlink_calls_.load());
  EXPECT_EQ(0, revoke_calls_.load());
  EXPECT_TRUE(service()->signed_in());
  EXPECT_TRUE(service()->linked());
  EXPECT_EQ(kSessionToken, service()->session_token());
  EXPECT_TRUE(
      g_browser_process->local_state()->GetBoolean("cloud_chrome.account.linked"));
  EXPECT_FALSE(service()->sign_out_in_progress());

  // Retrying once the server answers finishes the sign-out.
  unlink_status_ = 200;
  base::test::TestFuture<bool> retried;
  service()->SignOut(retried.GetCallback());
  EXPECT_TRUE(retried.Get());
  EXPECT_FALSE(service()->signed_in());
  EXPECT_EQ(1, revoke_calls_.load());
}

// Revoking the session failing keeps the session so the user can retry. The
// install is already unlinked by then.
IN_PROC_BROWSER_TEST_F(CloudAccountBrowserTest, SignOutKeepsSessionWhenRevokeFails) {
  ASSERT_TRUE(SignInAndWaitForLink());
  revoke_status_ = 500;

  base::test::TestFuture<bool> failed;
  service()->SignOut(failed.GetCallback());
  EXPECT_FALSE(failed.Get());
  EXPECT_EQ(1, unlink_calls_.load());
  EXPECT_EQ(1, revoke_calls_.load());
  EXPECT_FALSE(service()->linked());
  EXPECT_TRUE(service()->signed_in());
  EXPECT_EQ(kSessionToken, service()->session_token());
  EXPECT_FALSE(
      g_browser_process->local_state()
          ->GetString("cloud_chrome.account.session_encrypted")
          .empty());

  revoke_status_ = 200;
  base::test::TestFuture<bool> retried;
  service()->SignOut(retried.GetCallback());
  EXPECT_TRUE(retried.Get());
  EXPECT_FALSE(service()->signed_in());
  EXPECT_TRUE(g_browser_process->local_state()
                  ->GetString("cloud_chrome.account.session_encrypted")
                  .empty());
}

// The server refusing the session on link (revoked) forgets it.
IN_PROC_BROWSER_TEST_F(CloudAccountBrowserTest, LinkUnauthorizedClearsTheSession) {
  link_status_ = 401;
  ASSERT_TRUE(SignIn());
  ASSERT_TRUE(base::test::RunUntil([&] { return !service()->signed_in(); }));
  EXPECT_TRUE(service()->session_token().empty());
  EXPECT_FALSE(service()->linked());
  EXPECT_TRUE(g_browser_process->local_state()
                  ->GetString("cloud_chrome.account.session_encrypted")
                  .empty());
  EXPECT_EQ(1, link_calls_.load());
}

// The install is still linked to another account on the server (that
// account's session ran out here): signing in as someone else releases the old
// link with the install token and links again.
IN_PROC_BROWSER_TEST_F(CloudAccountBrowserTest, LinkConflictReleasesTheOldLink) {
  linked_elsewhere_ = true;
  ASSERT_TRUE(SignInAndWaitForLink());
  EXPECT_EQ(2, link_calls_.load());
  EXPECT_EQ(1, unlink_calls_.load());
  {
    base::AutoLock lock(lock_);
    EXPECT_EQ(std::string("Bearer ") + kInstallToken, last_unlink_bearer_);
  }
  EXPECT_TRUE(service()->link_error().empty());
}

// If the old link cannot be released, the user is told and nothing is linked.
IN_PROC_BROWSER_TEST_F(CloudAccountBrowserTest, LinkConflictThatCannotBeReleasedIsReported) {
  linked_elsewhere_ = true;
  unlink_status_ = 500;
  ASSERT_TRUE(SignIn());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return !service()->link_error().empty(); }));
  EXPECT_FALSE(service()->linked());
  EXPECT_EQ(1, link_calls_.load());
  EXPECT_EQ(1, unlink_calls_.load());
}

// The product session lasts minutes to hours; the install stays linked, still
// shows the account, and signing out still unlinks it with the install token.
IN_PROC_BROWSER_TEST_F(CloudAccountShortSessionBrowserTest,
                       SignOutAfterTheSessionExpiredStillUnlinks) {
  ASSERT_TRUE(SignInAndWaitForLink());
  ASSERT_TRUE(SessionHasExpired());
  EXPECT_FALSE(service()->session_valid());
  EXPECT_TRUE(service()->signed_in());
  EXPECT_TRUE(service()->linked());
  EXPECT_EQ(kEmail, service()->display_name());
  const auto checks = StatusChecks();
  EXPECT_EQ(kEmail, Find(checks, "Account")->detail);
  EXPECT_EQ(status::CloudStatusState::kPass, Find(checks, "Linked")->state);

  base::test::TestFuture<bool> result;
  service()->SignOut(result.GetCallback());
  EXPECT_TRUE(result.Get());
  EXPECT_EQ(1, unlink_calls_.load());
  {
    base::AutoLock lock(lock_);
    EXPECT_EQ(std::string("Bearer ") + kInstallToken, last_unlink_bearer_);
  }
  // The expired session is not sent for revoking.
  EXPECT_EQ(0, revoke_calls_.load());
  EXPECT_FALSE(service()->signed_in());
  EXPECT_FALSE(service()->linked());
  EXPECT_FALSE(g_browser_process->local_state()->GetBoolean(
      "cloud_chrome.account.linked"));
}

// An expired session while linked survives a restart: the account stays, and
// sign-out then unlinks the install.
IN_PROC_BROWSER_TEST_F(CloudAccountExpiredLinkedBrowserTest,
                       PRE_ExpiredSessionStaysLinkedAcrossRestart) {
  ASSERT_TRUE(SignInAndWaitForLink());
  ASSERT_TRUE(SessionHasExpired());
}

IN_PROC_BROWSER_TEST_F(CloudAccountExpiredLinkedBrowserTest,
                       ExpiredSessionStaysLinkedAcrossRestart) {
  ASSERT_TRUE(base::test::RunUntil([&] { return service()->loaded(); }));
  EXPECT_FALSE(service()->session_valid());
  EXPECT_TRUE(service()->signed_in());
  EXPECT_TRUE(service()->linked());
  EXPECT_EQ(kEmail, service()->email());
  // Nothing signed in or linked again, and nothing was unlinked behind the
  // user's back.
  EXPECT_EQ(0, link_calls_.load());
  EXPECT_EQ(0, unlink_calls_.load());

  base::test::TestFuture<bool> result;
  service()->SignOut(result.GetCallback());
  EXPECT_TRUE(result.Get());
  EXPECT_EQ(1, unlink_calls_.load());
  EXPECT_FALSE(service()->signed_in());
}

// An expired session that never got linked leaves nothing on the server, so
// the next start forgets it.
IN_PROC_BROWSER_TEST_F(CloudAccountExpiredUnlinkedBrowserTest,
                       PRE_ExpiredUnlinkedSessionIsCleared) {
  link_status_ = 500;
  ASSERT_TRUE(SignIn());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return !service()->link_error().empty(); }));
  ASSERT_TRUE(SessionHasExpired());
  EXPECT_FALSE(service()->signed_in());
  EXPECT_FALSE(g_browser_process->local_state()
                   ->GetString("cloud_chrome.account.session_encrypted")
                   .empty());
}

IN_PROC_BROWSER_TEST_F(CloudAccountExpiredUnlinkedBrowserTest,
                       ExpiredUnlinkedSessionIsCleared) {
  ASSERT_TRUE(base::test::RunUntil([&] { return service()->loaded(); }));
  EXPECT_FALSE(service()->signed_in());
  EXPECT_TRUE(service()->session_token().empty());
  PrefService* local_state = g_browser_process->local_state();
  EXPECT_TRUE(
      local_state->GetString("cloud_chrome.account.session_encrypted").empty());
  EXPECT_FALSE(local_state->GetBoolean("cloud_chrome.account.linked"));
  EXPECT_EQ(0, unlink_calls_.load());
}

// A session from another product origin is left alone, and is not ours.
IN_PROC_BROWSER_TEST_F(CloudAccountOtherOriginBrowserTest,
                       PRE_SessionOfAnotherOriginIsKeptButNotUsed) {
  ASSERT_TRUE(SignInAndWaitForLink());
}

IN_PROC_BROWSER_TEST_F(CloudAccountOtherOriginBrowserTest,
                       SessionOfAnotherOriginIsKeptButNotUsed) {
  ASSERT_TRUE(base::test::RunUntil([&] { return service()->loaded(); }));
  EXPECT_FALSE(service()->signed_in());
  EXPECT_TRUE(service()->session_token().empty());
  EXPECT_FALSE(g_browser_process->local_state()
                   ->GetString("cloud_chrome.account.session_encrypted")
                   .empty());
  EXPECT_EQ(0, unlink_calls_.load());
  EXPECT_EQ(0, link_calls_.load());
}

// An authorization URL on another origin is never opened.
IN_PROC_BROWSER_TEST_F(CloudAccountBrowserTest, ForeignAuthorizationIsRejected) {
  foreign_authorization_ = true;
  std::string message;
  EXPECT_FALSE(SignIn(&message));
  EXPECT_FALSE(message.empty());
  EXPECT_FALSE(service()->signed_in());
  EXPECT_FALSE(service()->sign_in_in_progress());
  EXPECT_EQ(0, link_calls_.load());
}

IN_PROC_BROWSER_TEST_F(CloudAccountBrowserTest, CancelSignInReportsFailure) {
  base::test::TestFuture<bool, const std::string&> result;
  // The "browser" never approves.
  service()->SignIn(base::BindOnce([](const GURL&) {}), result.GetCallback());
  ASSERT_TRUE(base::test::RunUntil([&] { return login_starts_.load() == 1; }));
  service()->CancelSignIn();
  EXPECT_FALSE(result.Get<0>());
  EXPECT_FALSE(service()->signed_in());

  // The loopback port is free again for the next sign-in.
  EXPECT_TRUE(SignIn());
}

// Starting again at once works, although the canceled sign-in's listener is
// still waiting for the browser and holds the port for a moment.
IN_PROC_BROWSER_TEST_F(CloudAccountBrowserTest, SignInAgainRightAfterCancel) {
  base::test::TestFuture<bool, const std::string&> first;
  StartUnapprovedSignIn(first);
  // An answered request shows that the listener is waiting for the next one.
  {
    base::ScopedFD client = ConnectToListener();
    ASSERT_TRUE(client.is_valid());
    constexpr std::string_view kRequest =
        "GET /nothing HTTP/1.1\r\nHost: 127.0.0.1:49152\r\n\r\n";
    ASSERT_EQ(static_cast<ssize_t>(kRequest.size()),
              send(client.get(), kRequest.data(), kRequest.size(), 0));
    char buffer[1024];
    std::string answer;
    ssize_t count = 0;
    while ((count = recv(client.get(), buffer, sizeof(buffer), 0)) > 0) {
      answer.append(buffer, static_cast<size_t>(count));
    }
    ASSERT_TRUE(answer.starts_with("HTTP/1.1 400 ")) << answer;
  }
  service()->CancelSignIn();
  EXPECT_FALSE(first.Get<0>());

  // One canceled while it still waits for the port never reaches the service.
  base::test::TestFuture<bool, const std::string&> second;
  service()->SignIn(base::BindOnce([](const GURL&) { ADD_FAILURE(); }),
                    second.GetCallback());
  EXPECT_TRUE(service()->sign_in_in_progress());
  service()->CancelSignIn();
  EXPECT_FALSE(second.Get<0>());
  EXPECT_EQ("Sign-in canceled.", second.Get<1>());

  std::string message;
  EXPECT_TRUE(SignIn(&message)) << message;
  EXPECT_EQ(2, login_starts_.load());
}

// A local program that keeps sending to a canceled listener cannot hold up the
// next sign-in.
IN_PROC_BROWSER_TEST_F(CloudAccountBrowserTest,
                       SlowLocalClientDoesNotHoldUpTheNextSignIn) {
  base::test::TestFuture<bool, const std::string&> first;
  StartUnapprovedSignIn(first);
  base::ScopedFD client = ConnectToListener();
  ASSERT_TRUE(client.is_valid());
  // A request that never ends, one byte at a time.
  int sent = 0;
  base::RepeatingTimer trickle;
  trickle.Start(FROM_HERE, base::Milliseconds(100),
                base::BindLambdaForTesting([&] {
                  send(client.get(), "a", 1, 0);
                  ++sent;
                }));
  // Long enough for the listener to have taken the connection.
  ASSERT_TRUE(base::test::RunUntil([&] { return sent >= 10; }));
  service()->CancelSignIn();
  EXPECT_FALSE(first.Get<0>());

  std::string message;
  EXPECT_TRUE(SignIn(&message)) << message;
}

// The cloud page says who is signed in.
IN_PROC_BROWSER_TEST_F(CloudAccountBrowserTest, CloudPageShowsSignedInAs) {
  ASSERT_TRUE(SignInAndWaitForLink());
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      browser(), GURL("chrome://cloud-chrome-remote/")));
  content::WebContents* web_contents =
      browser()->tab_strip_model()->GetActiveWebContents();
  EXPECT_TRUE(base::test::RunUntil([&] {
    return content::EvalJs(
               web_contents,
               "document.querySelector('#account-status')?.textContent || ''")
               .ExtractString() == std::string("Signed in as ") + kEmail;
  }));
}

}  // namespace
}  // namespace cloud_chrome::account
