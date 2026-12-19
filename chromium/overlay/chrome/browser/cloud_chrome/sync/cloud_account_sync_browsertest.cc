// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Spike for design 04-account-sync, section F ("Browser auth"): Chromium's own
// sync engine runs for a CloudChromium account and not for a Google one.
//
// The browser signs in to the CloudChromium account through CloudAccountService
// against a fake launcher. Sync then starts against an in-test sync server (the
// FakeServer behind EmbeddedFakeServerAdapter) reached over HTTP with
// --sync-url. The tests check that the Authorization header of the sync
// requests carries this install's bearer, that the account is a consumer
// account (so HISTORY is not stopped), and that a bookmark added locally
// reaches the server.
//
// X1 ("Sync settings under the CloudChromium account") adds: the defaults (open
// tabs and device info only), no FCM, the sync URL following the profile sync
// ID, "Manage what you sync" and the passphrase options in Settings, a second
// profile decrypting data encrypted with a passphrase, and sign-out stopping
// sync and clearing the account password store.

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/run_loop.h"
#include "base/strings/strcat.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/path_service.h"
#include "base/strings/utf_string_conversions.h"
#include "base/synchronization/lock.h"
#include "base/test/run_until.h"
#include "base/test/test_future.h"
#include "base/time/time.h"
#include "base/values.h"
#include "chrome/browser/bookmarks/bookmark_model_factory.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/password_manager/factories/account_password_store_factory.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/profiles/profile_test_util.h"
#include "chrome/browser/sync/sync_invalidations_service_factory.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/test/base/ui_test_utils.h"
#include "components/password_manager/core/browser/password_store/password_store_interface.h"
#include "components/password_manager/core/browser/password_store/password_store_results_observer.h"
#include "components/password_manager/core/browser/password_store/stored_credential.h"
#include "components/password_manager/core/browser/password_string.h"
#include "components/sync/invalidations/sync_invalidations_service.h"
#include "components/sync/protocol/password_specifics.pb.h"
#include "components/safe_browsing/core/browser/sync/sync_utils.h"
#include "components/sync/service/sync_service_impl.h"
#include "components/sync/service/sync_service_utils.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/browser_test_utils.h"
#include "chrome/browser/cloud_chrome/account/cloud_account_service.h"
#include "chrome/browser/cloud_chrome/sync/cloud_tab_sync_model.h"
#include "chrome/common/pref_names.h"
#include "components/prefs/pref_service.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/sync/sync_service_factory.h"
#include "chrome/browser/ui/browser.h"
#include "chrome/common/chrome_paths.h"
#include "chrome/common/chrome_switches.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "components/bookmarks/browser/bookmark_model.h"
#include "components/signin/public/identity_manager/account_info.h"
#include "components/sync/base/command_line_switches.h"
#include "components/sync/base/data_type.h"
#include "components/sync/base/user_selectable_type.h"
#include "components/sync/protocol/entity_specifics.pb.h"
#include "components/sync/protocol/sync_entity.pb.h"
#include "components/sync/service/sync_service.h"
#include "components/sync/service/sync_token_status.h"
#include "components/sync/service/sync_user_settings.h"
#include "components/sync/test/embedded_fake_server_adapter.h"
#include "components/sync/test/fake_server.h"
#include "content/public/test/browser_test.h"
#include "net/base/url_util.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "net/test/embedded_test_server/http_request.h"
#include "net/test/embedded_test_server/http_response.h"
#include "net/traffic_annotation/network_traffic_annotation_test_helper.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "url/origin.h"

namespace cloud_chrome::tab_sync {
namespace {

constexpr char kInstallId[] = "0b6f7c1e-8f3a-4a7e-9a52-3c1d2b4e5f60";
constexpr char kInstallToken[] =
    "cci_abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQ";
constexpr char kSessionToken[] = "session-token-0123456789abcdefghijklmnop";
constexpr char kEmail[] = "ada@example.test";
constexpr char kSubject[] = "https://example.test/auth#user-1";
constexpr char kState[] = "state-0123456789abcdefghijklmnop";
constexpr char kCode[] = "code-0123456789abcdefghijklmnop";
constexpr char kFlowId[] = "flow-0123456789abcdefghijklmnop";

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

class CloudAccountSyncBrowserTest : public InProcessBrowserTest {
 protected:
  void SetUpCommandLine(base::CommandLine* command_line) override {
    InProcessBrowserTest::SetUpCommandLine(command_line);
    launcher_.RegisterRequestHandler(base::BindRepeating(
        &CloudAccountSyncBrowserTest::ServeLauncher, base::Unretained(this)));
    ASSERT_TRUE(launcher_.InitializeAndListen());
    command_line->AppendSwitchASCII(
        "cloudchromium-launcher-origin-for-testing",
        launcher_.base_url().GetWithEmptyPath().spec());
    command_line->AppendSwitch(switches::kEnableCloudBrowsing);

    // The sync server: records the Authorization header of every command, then
    // lets the FakeServer adapter (registered next) answer it.
    sync_server_.RegisterRequestHandler(base::BindRepeating(
        &CloudAccountSyncBrowserTest::RecordSyncRequest,
        base::Unretained(this)));
    ASSERT_TRUE(sync_server_.InitializeAndListen());
    if (UseSyncUrlOverride()) {
      command_line->AppendSwitchASCII(
          syncer::kSyncServiceURL,
          sync_server_
              .GetURL(
                  std::string(fake_server::EmbeddedFakeServerAdapter::kPath))
              .spec());
    }
    command_line->AppendSwitch(syncer::kSyncShortInitialRetryOverride);
    command_line->AppendSwitch(syncer::kSyncShortNudgeDelayForTest);
  }

  // Whether --sync-url points at the in-test sync server. Without it the sync
  // URL is the default one for the profile's sync ID.
  virtual bool UseSyncUrlOverride() const { return true; }

  void SetUpOnMainThread() override {
    // The sync service only reads --sync-url, and starts no engine before the
    // browser signs in, so the server can be created here.
    base::FilePath user_data_dir;
    base::PathService::Get(chrome::DIR_USER_DATA, &user_data_dir);
    fake_server_ = std::make_unique<fake_server::FakeServer>(
        user_data_dir.AppendASCII("FakeServer"));
    adapter_ = std::make_unique<fake_server::EmbeddedFakeServerAdapter>(
        fake_server_->AsWeakPtr());
    adapter_->RegisterRequestHandler(sync_server_);
    launcher_.StartAcceptingConnections();
    sync_server_handle_ =
        sync_server_.StartAcceptingConnectionsAndReturnHandle();
    InProcessBrowserTest::SetUpOnMainThread();
  }

  void TearDownOnMainThread() override {
    approval_loader_.reset();
    adapter_.reset();
    fake_server_.reset();
    EXPECT_TRUE(launcher_.ShutdownAndWaitUntilComplete());
    sync_server_handle_ = {};
    InProcessBrowserTest::TearDownOnMainThread();
  }

  std::unique_ptr<net::test_server::HttpResponse> ServeLauncher(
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
    const std::optional<base::DictValue> body =
        base::JSONReader::ReadDict(request.content, base::JSON_PARSE_RFC);
    if (request.relative_url == "/api/installs/") {
      response->set_code(net::HTTP_CREATED);
      response->set_content(std::string("{\"installId\":\"") + kInstallId +
                            "\",\"installToken\":\"" + kInstallToken + "\"}");
    } else if (request.relative_url == "/api/product/login/start/") {
      response->set_code(net::HTTP_CREATED);
      response->set_content(
          std::string("{\"flowId\":\"") + kFlowId + "\",\"state\":\"" + kState +
          "\",\"authorizationUrl\":\"" +
          launcher_
              .GetURL(std::string("/auth/authorize?flow=") + kFlowId +
                      "&state=" + kState)
              .spec() +
          "\"}");
    } else if (request.relative_url == "/api/product/login/complete/") {
      const std::string* code = body ? body->FindString("code") : nullptr;
      if (!code || *code != kCode) {
        response->set_code(net::HTTP_BAD_REQUEST);
        return response;
      }
      response->set_code(net::HTTP_CREATED);
      response->set_content(
          std::string("{\"sessionId\":\"") + kSessionToken +
          "\",\"subjectId\":\"" + Subject() + "\",\"email\":\"" + kEmail +
          "\",\"credentialType\":\"product-session\",\"expiresAtMs\":" +
          base::NumberToString(
              (base::Time::Now() + base::Days(1))
                  .InMillisecondsFSinceUnixEpoch()) +
          "}");
    } else if (request.relative_url == "/api/installs/link/") {
      response->set_code(net::HTTP_OK);
      response->set_content("{\"status\":\"linked\"}");
    } else if (request.relative_url == "/api/installs/unlink/") {
      response->set_code(net::HTTP_OK);
      response->set_content("{\"status\":\"unlinked\"}");
    } else if (request.relative_url == "/api/product/logout/") {
      response->set_code(net::HTTP_OK);
      response->set_content("{\"status\":\"revoked\"}");
    } else {
      response->set_code(net::HTTP_NOT_FOUND);
    }
    return response;
  }

  // Runs on the server's IO thread. Returns null so the next handler (the
  // FakeServer adapter) answers.
  std::unique_ptr<net::test_server::HttpResponse> RecordSyncRequest(
      const net::test_server::HttpRequest& request) {
    if (request.GetURL().path() ==
        std::string(fake_server::EmbeddedFakeServerAdapter::kPath) +
            "/command/") {
      const auto it = request.headers.find("Authorization");
      base::AutoLock lock(lock_);
      authorizations_.push_back(it == request.headers.end() ? std::string()
                                                            : it->second);
    }
    return nullptr;
  }

  // The account the fake launcher signs the next sign-in in as.
  std::string Subject() {
    base::AutoLock lock(lock_);
    return subject_;
  }
  void SetSubject(const std::string& subject) {
    base::AutoLock lock(lock_);
    subject_ = subject;
  }

  std::vector<std::string> SyncAuthorizations() {
    base::AutoLock lock(lock_);
    return authorizations_;
  }

  // Stands in for the user's browser after they approve on the sign-in page.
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
    account::CloudAccountService* service = account::CloudAccountService::Get();
    base::test::TestFuture<bool, const std::string&> result;
    service->SignIn(
        base::BindOnce(&CloudAccountSyncBrowserTest::ApproveInBrowser,
                       base::Unretained(this)),
        result.GetCallback());
    return result.Get<0>() &&
           base::test::RunUntil([&] { return service->linked(); });
  }

  syncer::SyncService* sync_service() {
    return SyncServiceFactory::GetForProfile(GetProfile());
  }

  // Signs in and waits until the sync transport is up.
  void SignInAndWaitForActive() {
    ASSERT_TRUE(SignInAndWaitForLink());
    ASSERT_TRUE(base::test::RunUntil([&] {
      return sync_service()->GetTransportState() ==
             syncer::SyncService::TransportState::ACTIVE;
    })) << "transport state "
        << static_cast<int>(sync_service()->GetTransportState());
  }

  // Settings -> CloudChromium account.
  content::WebContents* OpenSection() {
    EXPECT_TRUE(ui_test_utils::NavigateToURL(
        browser(), GURL("chrome://settings/cloudAccount")));
    return browser()->tab_strip_model()->GetActiveWebContents();
  }

  // Evaluates `expression` (a JS expression) with deepQuery() available.
  content::EvalJsResult Js(content::WebContents* web_contents,
                           const std::string& expression) {
    return content::EvalJs(web_contents,
                           base::StrCat({kDeepQuery, expression}));
  }

  bool WaitForElement(content::WebContents* web_contents,
                      const std::string& selector) {
    return base::test::RunUntil([&] {
      return Js(web_contents, "!!deepQuery('" + selector + "')").ExtractBool();
    });
  }

  void Click(content::WebContents* web_contents, const std::string& selector) {
    ASSERT_TRUE(content::ExecJs(
        web_contents,
        base::StrCat({kDeepQuery, "deepQuery('", selector, "').click();"})));
  }

  // The logins in the account password store of `profile`.
  std::vector<password_manager::StoredCredential> AccountLogins(
      Profile* profile) {
    password_manager::PasswordStoreResultsObserver observer;
    AccountPasswordStoreFactory::GetForProfile(
        profile, ServiceAccessType::EXPLICIT_ACCESS)
        ->GetAllLogins(observer.GetWeakPtr());
    return observer.WaitForResults();
  }

  // True when every entity of `type` on the server is encrypted, and there is
  // at least one that is not a permanent folder.
  bool ServerEntitiesEncrypted(syncer::DataType type,
                               const std::string& plaintext) {
    const std::vector<sync_pb::SyncEntity> entities =
        fake_server_->GetSyncEntitiesByDataType(type);
    bool any_encrypted = false;
    for (const sync_pb::SyncEntity& entity : entities) {
      if (entity.specifics().SerializeAsString().find(plaintext) !=
          std::string::npos) {
        return false;
      }
      any_encrypted |= entity.specifics().has_encrypted();
    }
    return any_encrypted;
  }

  net::EmbeddedTestServer launcher_;
  net::EmbeddedTestServer sync_server_;
  net::test_server::EmbeddedTestServerHandle sync_server_handle_;
  std::unique_ptr<fake_server::FakeServer> fake_server_;
  std::unique_ptr<fake_server::EmbeddedFakeServerAdapter> adapter_;
  std::unique_ptr<network::SimpleURLLoader> approval_loader_;
  base::Lock lock_;
  std::vector<std::string> authorizations_;
  std::string subject_ = kSubject;
};

// Before signing in there is no sync account and no sync request.
IN_PROC_BROWSER_TEST_F(CloudAccountSyncBrowserTest, NoAccountNoSync) {
  ASSERT_TRUE(base::test::RunUntil([&] {
    return account::CloudAccountService::Get()->loaded();
  }));
  ASSERT_NE(nullptr, sync_service());
  EXPECT_TRUE(sync_service()->GetAccountInfo().IsEmpty());
  EXPECT_TRUE(sync_service()->GetDisableReasons().Has(
      syncer::SyncService::DISABLE_REASON_NOT_SIGNED_IN));
  EXPECT_TRUE(SyncAuthorizations().empty());
}

// Signing in to the CloudChromium account starts sync with that account as a
// consumer account. The sync requests carry this install's bearer, history is
// not stopped by the managed-status check, and a local bookmark reaches the
// server.
IN_PROC_BROWSER_TEST_F(CloudAccountSyncBrowserTest,
                       SignInStartsSyncWithOurBearerAndUploadsBookmarks) {
  ASSERT_TRUE(SignInAndWaitForLink());

  // The sync account is the CloudChromium one, not a Google account.
  ASSERT_TRUE(base::test::RunUntil([&] {
    return !sync_service()->GetAccountInfo().IsEmpty();
  }));
  const CoreAccountInfo account = sync_service()->GetAccountInfo();
  EXPECT_EQ(kEmail, account.email);
  EXPECT_EQ(kSubject, account.gaia.ToString());
  EXPECT_FALSE(sync_service()->HasSyncConsent());

  // Turn on the types we check.
  syncer::SyncUserSettings* settings = sync_service()->GetUserSettings();
  settings->SetSelectedType(syncer::UserSelectableType::kBookmarks, true);
  settings->SetSelectedType(syncer::UserSelectableType::kHistory, true);

  ASSERT_TRUE(base::test::RunUntil([&] {
    return sync_service()->GetTransportState() ==
           syncer::SyncService::TransportState::ACTIVE;
  })) << "transport state "
      << static_cast<int>(sync_service()->GetTransportState());

  // Our bearer, and only ours, went to the sync server.
  const std::vector<std::string> authorizations = SyncAuthorizations();
  ASSERT_FALSE(authorizations.empty());
  for (const std::string& header : authorizations) {
    EXPECT_EQ(std::string("Bearer ") + kInstallToken, header);
  }

  // The consumer status resolved, so the enterprise rule for HISTORY did not
  // stop it.
  ASSERT_TRUE(base::test::RunUntil([&] {
    return sync_service()->GetActiveDataTypes().Has(syncer::HISTORY);
  }));
  EXPECT_TRUE(sync_service()->GetActiveDataTypes().Has(syncer::BOOKMARKS));

  // A bookmark added locally reaches the server.
  bookmarks::BookmarkModel* model =
      BookmarkModelFactory::GetForBrowserContext(GetProfile());
  ASSERT_TRUE(base::test::RunUntil([&] {
    return model->loaded() && model->account_bookmark_bar_node() != nullptr;
  }));
  model->AddURL(model->account_bookmark_bar_node(), 0, u"CloudChromium spike",
                GURL("https://example.test/spike"));
  ASSERT_TRUE(base::test::RunUntil([&] {
    for (const sync_pb::SyncEntity& entity :
         fake_server_->GetSyncEntitiesByDataType(syncer::BOOKMARKS)) {
      if (entity.specifics().bookmark().url() ==
          "https://example.test/spike") {
        return true;
      }
    }
    return false;
  }));
}

// Defaults after sign-in: only open tabs (SESSIONS) and device info sync;
// bookmarks, history, passwords and every other type are off until chosen.
// Google-only types are never offered. There is no FCM: the sync URL is the
// in-test server, no invalidation token exists, and sync is not in error.
IN_PROC_BROWSER_TEST_F(CloudAccountSyncBrowserTest,
                       DefaultsAreOpenTabsAndDeviceInfoOnly) {
  ASSERT_TRUE(SignInAndWaitForLink());
  ASSERT_TRUE(base::test::RunUntil([&] {
    return sync_service()->GetActiveDataTypes().Has(syncer::SESSIONS);
  }));
  syncer::SyncUserSettings* settings = sync_service()->GetUserSettings();

  EXPECT_FALSE(settings->IsSyncEverythingEnabled());
  EXPECT_EQ(syncer::UserSelectableTypeSet({syncer::UserSelectableType::kTabs}),
            settings->GetSelectedTypes());
  const syncer::DataTypeSet active = sync_service()->GetActiveDataTypes();
  EXPECT_TRUE(active.Has(syncer::SESSIONS));
  ASSERT_TRUE(base::test::RunUntil([&] {
    return sync_service()->GetActiveDataTypes().Has(syncer::DEVICE_INFO);
  }));
  for (syncer::DataType off :
       {syncer::BOOKMARKS, syncer::HISTORY, syncer::PASSWORDS,
        syncer::AUTOFILL, syncer::PREFERENCES, syncer::THEMES,
        syncer::EXTENSIONS, syncer::READING_LIST}) {
    EXPECT_FALSE(sync_service()->GetActiveDataTypes().Has(off))
        << syncer::DataTypeToDebugString(off);
  }

  // Wallet, contact info, shared tab groups and send-tab-to-self are not
  // registered at all, so no toggle can offer them.
  const syncer::DataTypeSet registered =
      SyncServiceFactory::GetAsSyncServiceImplForProfileForTesting(
          GetProfile())
          ->GetRegisteredDataTypesForTest();
  for (syncer::DataType google_only :
       {syncer::AUTOFILL_WALLET_DATA, syncer::AUTOFILL_WALLET_METADATA,
        syncer::AUTOFILL_WALLET_OFFER, syncer::AUTOFILL_WALLET_USAGE,
        syncer::AUTOFILL_WALLET_CREDENTIAL, syncer::SHARED_TAB_GROUP_DATA,
        syncer::SEND_TAB_TO_SELF}) {
    EXPECT_FALSE(registered.Has(google_only))
        << syncer::DataTypeToDebugString(google_only);
  }
  // Contact info is not Google-only: it carries the autofill addresses, and the
  // CloudChromium server stores it like any client-tagged type.
  EXPECT_TRUE(registered.Has(syncer::CONTACT_INFO));
  EXPECT_FALSE(settings->GetRegisteredSelectableTypes().Has(
      syncer::UserSelectableType::kPayments));
  EXPECT_TRUE(settings->GetRegisteredSelectableTypes().Has(
      syncer::UserSelectableType::kBookmarks));
  EXPECT_TRUE(settings->GetRegisteredSelectableTypes().Has(
      syncer::UserSelectableType::kPasswords));

  // --sync-url overrides the default server.
  EXPECT_EQ(
      sync_server_
          .GetURL(std::string(fake_server::EmbeddedFakeServerAdapter::kPath))
          .spec(),
      SyncServiceFactory::GetAsSyncServiceImplForProfileForTesting(
          GetProfile())
          ->GetSyncServiceUrlForDebugging()
          .spec());

  // No FCM: sync never registered for invalidations, and nothing is wrong.
  syncer::SyncInvalidationsService* invalidations =
      SyncInvalidationsServiceFactory::GetForProfile(GetProfile());
  ASSERT_NE(nullptr, invalidations);
  EXPECT_FALSE(invalidations->GetFCMRegistrationToken().has_value());
  EXPECT_EQ(syncer::SyncService::UserActionableError::kNone,
            sync_service()->GetUserActionableError());
  EXPECT_FALSE(sync_service()->HasUnrecoverableError());
}

// Features read an active sync type as consent to send the same data to Google
// (favicons of history and recent tabs, page images, Safe Browsing, URL-keyed
// data collection). A CloudChromium account syncs to our server, so none of
// them may see an upload to Google, whichever types are on.
IN_PROC_BROWSER_TEST_F(CloudAccountSyncBrowserTest,
                       SyncedTypesAreNeverAnUploadToGoogle) {
  SignInAndWaitForLink();
  syncer::SyncUserSettings* settings = sync_service()->GetUserSettings();
  settings->SetSelectedTypes(/*sync_everything=*/true, {});
  ASSERT_TRUE(base::test::RunUntil([&] {
    return sync_service()->GetTransportState() ==
               syncer::SyncService::TransportState::ACTIVE &&
           sync_service()->GetActiveDataTypes().Has(syncer::SESSIONS) &&
           sync_service()->GetActiveDataTypes().Has(syncer::HISTORY) &&
           sync_service()->HasCompletedSyncCycle();
  }));
  EXPECT_FALSE(sync_service()->UploadsToGoogle());
  for (syncer::DataType type :
       {syncer::SESSIONS, syncer::HISTORY, syncer::HISTORY_DELETE_DIRECTIVES,
        syncer::BOOKMARKS, syncer::PASSWORDS, syncer::DEVICE_INFO}) {
    EXPECT_EQ(syncer::UploadState::NOT_ACTIVE,
              syncer::GetUploadToGoogleState(sync_service(), type))
        << syncer::DataTypeToDebugString(type);
  }
  EXPECT_FALSE(safe_browsing::SyncUtils::IsHistorySyncEnabled(sync_service()));
}

// Autofill addresses sync as CONTACT_INFO. (The AUTOFILL_PROFILE controller has
// no account storage in transport mode, so addresses would otherwise never
// leave the device although "Addresses and more" is offered.)
IN_PROC_BROWSER_TEST_F(CloudAccountSyncBrowserTest, AddressesSyncAsContactInfo) {
  SignInAndWaitForActive();
  syncer::SyncUserSettings* settings = sync_service()->GetUserSettings();
  settings->SetSelectedType(syncer::UserSelectableType::kAutofill, true);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return sync_service()->GetActiveDataTypes().Has(syncer::CONTACT_INFO);
  })) << "active types: " << sync_service()->GetActiveDataTypes().size();
  // (AUTOFILL, the form-entry type, needs web data services this fixture
  // does not run; addresses travel as CONTACT_INFO.)
  settings->SetSelectedType(syncer::UserSelectableType::kAutofill, false);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return !sync_service()->GetActiveDataTypes().Has(syncer::CONTACT_INFO);
  }));
}

// One profile, two accounts in turn. A profile sync ID names the profile's data
// on one account's server store and the server gives it to one account only, so
// the second account must not reuse the first one's ID (it would be refused,
// and so would everything else it uploads). Each account keeps its own, and
// signing back in finds it again.
IN_PROC_BROWSER_TEST_F(CloudAccountSyncBrowserTest,
                       AnotherAccountOnTheSameProfileGetsItsOwnProfileSyncId) {
  PrefService* prefs = GetProfile()->GetPrefs();
  const std::string ada = "https://example.test/auth#ada";
  const std::string bob = "https://example.test/auth#bob";
  const auto sign_out = [&] {
    base::test::TestFuture<bool> signed_out;
    account::CloudAccountService::Get()->SignOut(signed_out.GetCallback());
    ASSERT_TRUE(signed_out.Get());
    ASSERT_TRUE(base::test::RunUntil([&] {
      return sync_service()->GetAccountInfo().IsEmpty();
    }));
  };

  SetSubject(ada);
  SignInAndWaitForActive();
  ASSERT_TRUE(base::test::RunUntil([&] {
    return !prefs->GetString(prefs::kCloudChromeProfileSyncId).empty();
  }));
  const std::string ada_id = prefs->GetString(prefs::kCloudChromeProfileSyncId);
  EXPECT_EQ(ada, prefs->GetString(prefs::kCloudChromeProfileSyncIdOwner));
  sign_out();

  SetSubject(bob);
  SignInAndWaitForActive();
  ASSERT_TRUE(base::test::RunUntil([&] {
    return prefs->GetString(prefs::kCloudChromeProfileSyncIdOwner) == bob &&
           !prefs->GetString(prefs::kCloudChromeProfileSyncId).empty();
  }));
  const std::string bob_id = prefs->GetString(prefs::kCloudChromeProfileSyncId);
  EXPECT_TRUE(IsValidProfileSyncId(bob_id));
  EXPECT_NE(ada_id, bob_id);
  EXPECT_EQ(bob, sync_service()->GetAccountInfo().gaia.ToString());
  sign_out();

  // Back to the first account: its own ID again.
  SetSubject(ada);
  SignInAndWaitForActive();
  ASSERT_TRUE(base::test::RunUntil([&] {
    return prefs->GetString(prefs::kCloudChromeProfileSyncIdOwner) == ada;
  }));
  EXPECT_EQ(ada_id, prefs->GetString(prefs::kCloudChromeProfileSyncId));
  const base::DictValue& by_account =
      prefs->GetDict(prefs::kCloudChromeProfileSyncIdsByAccount);
  EXPECT_EQ(ada_id, *by_account.FindString(ada));
  EXPECT_EQ(bob_id, *by_account.FindString(bob));
}

// "Sync everything" is off until chosen, belongs to the account, and syncs the
// registered types.
IN_PROC_BROWSER_TEST_F(CloudAccountSyncBrowserTest, SyncEverythingIsAnOptIn) {
  SignInAndWaitForActive();
  syncer::SyncUserSettings* settings = sync_service()->GetUserSettings();
  EXPECT_FALSE(settings->IsSyncEverythingEnabled());

  settings->SetSelectedTypes(/*sync_everything=*/true, {});
  EXPECT_TRUE(settings->IsSyncEverythingEnabled());
  EXPECT_EQ(settings->GetRegisteredSelectableTypes(),
            settings->GetSelectedTypes());
  ASSERT_TRUE(base::test::RunUntil([&] {
    return sync_service()->GetActiveDataTypes().Has(syncer::BOOKMARKS) &&
           sync_service()->GetActiveDataTypes().Has(syncer::PASSWORDS);
  }));

  // Turning one type off ends "Sync everything"; the rest stay on.
  settings->SetSelectedType(syncer::UserSelectableType::kBookmarks, false);
  EXPECT_FALSE(settings->IsSyncEverythingEnabled());
  EXPECT_FALSE(settings->GetSelectedTypes().Has(
      syncer::UserSelectableType::kBookmarks));
  EXPECT_TRUE(settings->GetSelectedTypes().Has(
      syncer::UserSelectableType::kPasswords));
}

// Settings -> CloudChromium account -> "Manage what you sync": the toggles
// save and change the selected types, and "Sync everything" selects all.
IN_PROC_BROWSER_TEST_F(CloudAccountSyncBrowserTest, ManageWhatYouSyncToggles) {
  SignInAndWaitForActive();
  syncer::SyncUserSettings* settings = sync_service()->GetUserSettings();
  content::WebContents* web_contents = OpenSection();

  // The sync controls and the encryption options are on the account page.
  ASSERT_TRUE(WaitForElement(web_contents, "settings-sync-controls"));
  ASSERT_TRUE(WaitForElement(web_contents, "settings-sync-encryption-options"));
  EXPECT_EQ("Manage what you sync",
            Js(web_contents, "deepQuery('#syncHeader h2').textContent.trim()")
                .ExtractString());
  EXPECT_EQ("Encrypt synced data with your own passphrase",
            Js(web_contents,
               "deepQuery('#encryptionHeader h2').textContent.trim()")
                .ExtractString());

  // Open tabs is on and the other types are off, as after sign-in.
  ASSERT_TRUE(WaitForElement(web_contents, "#historyToggle"));
  ASSERT_TRUE(base::test::RunUntil([&] {
    return Js(web_contents,
              "deepQuery('settings-sync-controls').syncPrefs !== undefined")
        .ExtractBool();
  }));
  EXPECT_EQ(false, Js(web_contents, "deepQuery('settings-sync-controls')"
                                    ".syncPrefs.syncAllDataTypes"));
  EXPECT_EQ(true, Js(web_contents, "deepQuery('settings-sync-controls')"
                                   ".syncPrefs.tabsSynced"));
  EXPECT_EQ(false, Js(web_contents, "deepQuery('settings-sync-controls')"
                                    ".syncPrefs.bookmarksSynced"));
  // Wallet is not offered.
  EXPECT_EQ(false, Js(web_contents, "deepQuery('settings-sync-controls')"
                                    ".syncPrefs.paymentsRegistered"));

  const std::string kBookmarksToggle = "cr-toggle[data-pref=bookmarksSynced]";
  const std::string kPasswordsToggle = "cr-toggle[data-pref=passwordsSynced]";

  // Each toggle saves and changes the selected types.
  Click(web_contents, kBookmarksToggle);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return settings->GetSelectedTypes().Has(
        syncer::UserSelectableType::kBookmarks);
  }));
  EXPECT_FALSE(settings->GetSelectedTypes().Has(
      syncer::UserSelectableType::kPasswords));
  Click(web_contents, kPasswordsToggle);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return settings->GetSelectedTypes().Has(
        syncer::UserSelectableType::kPasswords);
  }));
  Click(web_contents, "#historyToggle");
  ASSERT_TRUE(base::test::RunUntil([&] {
    return settings->GetSelectedTypes().Has(
        syncer::UserSelectableType::kHistory);
  }));
  EXPECT_TRUE(settings->GetSelectedTypes().Has(
      syncer::UserSelectableType::kTabs));
  ASSERT_TRUE(base::test::RunUntil([&] {
    return sync_service()->GetActiveDataTypes().Has(syncer::BOOKMARKS) &&
           sync_service()->GetActiveDataTypes().Has(syncer::PASSWORDS) &&
           sync_service()->GetActiveDataTypes().Has(syncer::HISTORY);
  }));

  // And back off.
  Click(web_contents, kBookmarksToggle);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return !settings->GetSelectedTypes().Has(
        syncer::UserSelectableType::kBookmarks);
  }));
  EXPECT_TRUE(settings->GetSelectedTypes().Has(
      syncer::UserSelectableType::kPasswords));

  // "Sync everything" selects every registered type, but not Wallet.
  Click(web_contents, "cr-radio-button[name=sync-everything]");
  ASSERT_TRUE(base::test::RunUntil([&] {
    return settings->IsSyncEverythingEnabled();
  }));
  EXPECT_EQ(settings->GetRegisteredSelectableTypes(),
            settings->GetSelectedTypes());
  EXPECT_FALSE(settings->GetSelectedTypes().Has(
      syncer::UserSelectableType::kPayments));

  // "Customize" ends it again.
  Click(web_contents, "cr-radio-button[name=customize-sync]");
  ASSERT_TRUE(base::test::RunUntil([&] {
    return !settings->IsSyncEverythingEnabled();
  }));
}

// The signed-out page has no sync controls, and no Google wording is left in
// the encryption options.
IN_PROC_BROWSER_TEST_F(CloudAccountSyncBrowserTest,
                       SyncControlsAppearOnlyWhenSignedIn) {
  content::WebContents* web_contents = OpenSection();
  ASSERT_TRUE(WaitForElement(web_contents, "#signIn"));
  EXPECT_FALSE(Js(web_contents, "!!deepQuery('settings-sync-controls')")
                   .ExtractBool());
  SignInAndWaitForActive();
  ASSERT_TRUE(WaitForElement(web_contents, "settings-sync-encryption-options"));
  const std::string text =
      Js(web_contents,
         "(() => { const e = deepQuery('settings-sync-encryption-options');"
         " return e.shadowRoot.textContent; })()")
          .ExtractString();
  EXPECT_EQ(std::string::npos, text.find("Google")) << text;
  EXPECT_NE(std::string::npos, text.find("CloudChromium account")) << text;
}

// Encrypting with an own passphrase: the server cannot read the data, history
// stops syncing (as in Chrome), and a second profile on the same sync data
// needs the passphrase and then decrypts.
IN_PROC_BROWSER_TEST_F(CloudAccountSyncBrowserTest,
                       PassphraseEncryptsAndSecondProfileDecrypts) {
  SignInAndWaitForActive();
  syncer::SyncUserSettings* settings = sync_service()->GetUserSettings();
  settings->SetSelectedType(syncer::UserSelectableType::kBookmarks, true);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return sync_service()->GetActiveDataTypes().Has(syncer::BOOKMARKS);
  }));

  bookmarks::BookmarkModel* model =
      BookmarkModelFactory::GetForBrowserContext(GetProfile());
  ASSERT_TRUE(base::test::RunUntil([&] {
    return model->loaded() && model->account_bookmark_bar_node() != nullptr;
  }));
  model->AddURL(model->account_bookmark_bar_node(), 0, u"Secret page",
                GURL("https://example.test/secret-page"));
  const auto on_server = [&](const std::string& needle) {
    for (const sync_pb::SyncEntity& entity :
         fake_server_->GetSyncEntitiesByDataType(syncer::BOOKMARKS)) {
      if (entity.specifics().SerializeAsString().find(needle) !=
          std::string::npos) {
        return true;
      }
    }
    return false;
  };
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return on_server("example.test/secret-page"); }));

  // Own passphrase, as the encryption options do it.
  EXPECT_TRUE(settings->IsCustomPassphraseAllowed());
  settings->SetEncryptionPassphrase("hunter2 hunter2");
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return settings->IsUsingExplicitPassphrase(); }));
  ASSERT_TRUE(base::test::RunUntil([&] {
    return ServerEntitiesEncrypted(syncer::BOOKMARKS,
                                   "example.test/secret-page");
  }));
  EXPECT_FALSE(on_server("Secret page"));

  // A second profile on the same sync data.
  ProfileManager* profile_manager = g_browser_process->profile_manager();
  base::FilePath user_data_dir;
  ASSERT_TRUE(base::PathService::Get(chrome::DIR_USER_DATA, &user_data_dir));
  Profile& other = profiles::testing::CreateProfileSync(
      profile_manager, user_data_dir.AppendASCII("Profile 2"));
  other.GetPrefs()->SetString(
      prefs::kCloudChromeProfileSyncId,
      GetProfile()->GetPrefs()->GetString(prefs::kCloudChromeProfileSyncId));
  syncer::SyncService* other_sync = SyncServiceFactory::GetForProfile(&other);
  ASSERT_NE(nullptr, other_sync);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return !other_sync->GetAccountInfo().IsEmpty() &&
           other_sync->GetTransportState() ==
               syncer::SyncService::TransportState::ACTIVE;
  }));
  syncer::SyncUserSettings* other_settings = other_sync->GetUserSettings();
  other_settings->SetSelectedType(syncer::UserSelectableType::kBookmarks, true);

  // It cannot read anything until it has the passphrase.
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return other_settings->IsPassphraseRequired(); }));
  bookmarks::BookmarkModel* other_model =
      BookmarkModelFactory::GetForBrowserContext(&other);
  ASSERT_TRUE(base::test::RunUntil([&] { return other_model->loaded(); }));
  EXPECT_TRUE(other_model->account_bookmark_bar_node() == nullptr ||
              other_model->account_bookmark_bar_node()->children().empty());
  EXPECT_FALSE(other_settings->SetDecryptionPassphrase("wrong passphrase"));
  EXPECT_TRUE(other_settings->IsPassphraseRequired());

  EXPECT_TRUE(other_settings->SetDecryptionPassphrase("hunter2 hunter2"));
  ASSERT_TRUE(base::test::RunUntil([&] {
    return !other_settings->IsPassphraseRequired() &&
           other_model->account_bookmark_bar_node() != nullptr &&
           !other_model->account_bookmark_bar_node()->children().empty();
  }));
  EXPECT_EQ(u"Secret page",
            other_model->account_bookmark_bar_node()->children()[0]->GetTitle());
  EXPECT_EQ(GURL("https://example.test/secret-page"),
            other_model->account_bookmark_bar_node()->children()[0]->url());
}

// A second install on data under a passphrase is asked for it in Settings (the
// page's own prompt, not the C++ settings object): a wrong passphrase marks the
// input invalid and changes nothing, the right one makes the prompt go away and
// the profile decrypts.
IN_PROC_BROWSER_TEST_F(CloudAccountSyncBrowserTest,
                       ExistingPassphrasePromptInSettings) {
  SignInAndWaitForActive();
  syncer::SyncUserSettings* settings = sync_service()->GetUserSettings();
  settings->SetSelectedType(syncer::UserSelectableType::kBookmarks, true);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return sync_service()->GetActiveDataTypes().Has(syncer::BOOKMARKS);
  }));
  settings->SetEncryptionPassphrase("hunter2 hunter2");
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return settings->IsUsingExplicitPassphrase(); }));

  // A second profile on the same sync data, which needs the passphrase.
  base::FilePath user_data_dir;
  ASSERT_TRUE(base::PathService::Get(chrome::DIR_USER_DATA, &user_data_dir));
  Profile& other = profiles::testing::CreateProfileSync(
      g_browser_process->profile_manager(), user_data_dir.AppendASCII("Profile 2"));
  other.GetPrefs()->SetString(
      prefs::kCloudChromeProfileSyncId,
      GetProfile()->GetPrefs()->GetString(prefs::kCloudChromeProfileSyncId));
  syncer::SyncService* other_sync = SyncServiceFactory::GetForProfile(&other);
  ASSERT_NE(nullptr, other_sync);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return other_sync->GetTransportState() ==
           syncer::SyncService::TransportState::ACTIVE;
  }));
  syncer::SyncUserSettings* other_settings = other_sync->GetUserSettings();
  other_settings->SetSelectedType(syncer::UserSelectableType::kBookmarks, true);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return other_settings->IsPassphraseRequired(); }));

  BrowserWindowInterface* other_browser = CreateBrowser(&other);
  ASSERT_NE(other_browser, nullptr);
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      other_browser, GURL("chrome://settings/cloudAccount")));
  content::WebContents* page =
      other_browser->GetTabStripModel()->GetActiveWebContents();
  ASSERT_TRUE(WaitForElement(page, "#existingPassphraseInput"));
  EXPECT_TRUE(Js(page, "!!deepQuery('#existingPassphrase')").ExtractBool());

  const auto type = [&](const std::string& text) {
    ASSERT_TRUE(content::ExecJs(page, base::StrCat({kDeepQuery, R"JS(
      const input = deepQuery('#existingPassphraseInput');
      const inner = input.shadowRoot.querySelector('input');
      inner.value = ')JS", text, R"JS(';
      inner.dispatchEvent(new Event('input', {bubbles: true, composed: true}));
    )JS"})));
    // The button enables once the page has taken the value.
    ASSERT_TRUE(base::test::RunUntil([&] {
      return Js(page, "!deepQuery('#submitExistingPassphrase').disabled")
          .ExtractBool();
    }));
  };

  // A wrong passphrase: the input is marked invalid, and the prompt stays.
  type("not the passphrase");
  Click(page, "#submitExistingPassphrase");
  ASSERT_TRUE(base::test::RunUntil([&] {
    return Js(page, "deepQuery('#existingPassphraseInput').invalid")
        .ExtractBool();
  }));
  EXPECT_TRUE(other_settings->IsPassphraseRequired());
  EXPECT_TRUE(Js(page, "!!deepQuery('#existingPassphrase')").ExtractBool());

  // Typing again clears the error; the right passphrase removes the prompt.
  type("hunter2 hunter2");
  EXPECT_FALSE(Js(page, "deepQuery('#existingPassphraseInput').invalid")
                   .ExtractBool());
  Click(page, "#submitExistingPassphrase");
  ASSERT_TRUE(base::test::RunUntil([&] {
    return !Js(page, "!!deepQuery('#existingPassphrase')").ExtractBool();
  }));
  EXPECT_FALSE(other_settings->IsPassphraseRequired());
}

// The own-passphrase option of the page works from the UI: the radio button
// opens the passphrase fields, and saving encrypts.
IN_PROC_BROWSER_TEST_F(CloudAccountSyncBrowserTest,
                       PassphraseFromSettingsEncrypts) {
  SignInAndWaitForActive();
  content::WebContents* web_contents = OpenSection();
  ASSERT_TRUE(WaitForElement(web_contents, "settings-sync-encryption-options"));
  ASSERT_TRUE(base::test::RunUntil([&] {
    return Js(web_contents,
              "deepQuery('settings-sync-encryption-options').syncPrefs "
              "!== null")
        .ExtractBool();
  }));
  Click(web_contents, "cr-radio-button[name=encrypt-with-passphrase]");
  ASSERT_TRUE(WaitForElement(web_contents, "#passphraseInput"));
  ASSERT_TRUE(content::ExecJs(
      web_contents, base::StrCat({kDeepQuery, R"JS(
        const options = deepQuery('settings-sync-encryption-options');
        const pass = options.shadowRoot.querySelector('#passphraseInput');
        const confirm =
            options.shadowRoot.querySelector('#passphraseConfirmationInput');
        pass.value = 'correct horse';
        confirm.value = 'correct horse';
        pass.dispatchEvent(new CustomEvent('value-changed',
            {detail: {value: 'correct horse'}}));
        confirm.dispatchEvent(new CustomEvent('value-changed',
            {detail: {value: 'correct horse'}}));
      )JS"})));
  ASSERT_TRUE(base::test::RunUntil([&] {
    return !Js(web_contents,
               "deepQuery('settings-sync-encryption-options')"
               ".shadowRoot.querySelector('#saveNewPassphrase').disabled")
                .ExtractBool();
  }));
  ASSERT_TRUE(content::ExecJs(
      web_contents,
      base::StrCat({kDeepQuery,
                    "deepQuery('settings-sync-encryption-options')"
                    ".shadowRoot.querySelector('#saveNewPassphrase')"
                    ".click();"})));
  ASSERT_TRUE(base::test::RunUntil([&] {
    return sync_service()->GetUserSettings()->IsUsingExplicitPassphrase();
  }));
}

// Signing out stops sync and, as in Chrome, clears the account-scoped password
// storage; what the server holds stays.
IN_PROC_BROWSER_TEST_F(CloudAccountSyncBrowserTest,
                       SignOutStopsSyncAndClearsAccountPasswords) {
  SignInAndWaitForActive();
  syncer::SyncUserSettings* settings = sync_service()->GetUserSettings();
  settings->SetSelectedType(syncer::UserSelectableType::kPasswords, true);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return sync_service()->GetActiveDataTypes().Has(syncer::PASSWORDS);
  }));

  password_manager::StoredCredential credential;
  credential.signon_realm = "https://example.test/";
  credential.url = GURL("https://example.test/login");
  credential.username_element = u"user";
  credential.password_element = u"pass";
  credential.username_value = u"ada";
  credential.password_value = password_manager::PasswordString(u"s3cret");
  credential.date_created = base::Time::Now();
  credential.in_store = password_manager::PasswordForm::Store::kAccountStore;
  AccountPasswordStoreFactory::GetForProfile(
      GetProfile(), ServiceAccessType::EXPLICIT_ACCESS)
      ->AddLogin(std::move(credential));

  // It reaches the server, which holds it encrypted.
  ASSERT_TRUE(base::test::RunUntil([&] {
    return !fake_server_->GetSyncEntitiesByDataType(syncer::PASSWORDS).empty();
  }));
  for (const sync_pb::SyncEntity& entity :
       fake_server_->GetSyncEntitiesByDataType(syncer::PASSWORDS)) {
    EXPECT_TRUE(entity.specifics().password().has_encrypted());
    EXPECT_EQ(std::string::npos,
              entity.specifics().SerializeAsString().find("s3cret"));
  }
  ASSERT_EQ(1u, AccountLogins(GetProfile()).size());

  // Sign out.
  base::test::TestFuture<bool> signed_out;
  account::CloudAccountService::Get()->SignOut(signed_out.GetCallback());
  ASSERT_TRUE(signed_out.Get());

  ASSERT_TRUE(base::test::RunUntil([&] {
    return sync_service()->GetAccountInfo().IsEmpty() &&
           sync_service()->GetDisableReasons().Has(
               syncer::SyncService::DISABLE_REASON_NOT_SIGNED_IN);
  }));
  EXPECT_EQ(syncer::SyncService::TransportState::DISABLED,
            sync_service()->GetTransportState());
  EXPECT_TRUE(sync_service()->GetActiveDataTypes().empty());

  // The account password store was cleared.
  ASSERT_TRUE(base::test::RunUntil([&] {
    return AccountLogins(GetProfile()).empty();
  }));

  // No sync request goes out after sign-out.
  const size_t requests = SyncAuthorizations().size();
  base::RunLoop wait;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, wait.QuitClosure(), base::Seconds(1));
  wait.Run();
  EXPECT_EQ(requests, SyncAuthorizations().size());
  // What the server holds stays.
  EXPECT_FALSE(
      fake_server_->GetSyncEntitiesByDataType(syncer::PASSWORDS).empty());
}

// Without --sync-url the sync server is the CloudChromium one, under the
// profile's sync ID. The test's launcher stands in for the product origin
// (--cloudchromium-launcher-origin-for-testing moves the sync server with it).
class CloudAccountSyncDefaultUrlBrowserTest
    : public CloudAccountSyncBrowserTest {
 protected:
  bool UseSyncUrlOverride() const override { return false; }
};

IN_PROC_BROWSER_TEST_F(CloudAccountSyncDefaultUrlBrowserTest,
                       DefaultServerFollowsProfileSyncId) {
  PrefService* prefs = GetProfile()->GetPrefs();
  // Nothing is made before sign-in.
  EXPECT_TRUE(prefs->GetString(prefs::kCloudChromeProfileSyncId).empty());
  ASSERT_TRUE(SignInAndWaitForLink());
  ASSERT_TRUE(base::test::RunUntil([&] {
    return !prefs->GetString(prefs::kCloudChromeProfileSyncId).empty();
  }));
  const std::string id = prefs->GetString(prefs::kCloudChromeProfileSyncId);
  EXPECT_TRUE(IsValidProfileSyncId(id));
  syncer::SyncServiceImpl* impl =
      SyncServiceFactory::GetAsSyncServiceImplForProfileForTesting(
          GetProfile());
  ASSERT_TRUE(base::test::RunUntil([&] {
    return impl->GetSyncServiceUrlForDebugging().spec() ==
           launcher_.GetURL("/api/sync/" + id).spec();
  })) << impl->GetSyncServiceUrlForDebugging().spec();
}

}  // namespace
}  // namespace cloud_chrome::tab_sync
