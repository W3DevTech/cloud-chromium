// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// The real browser actions behind chrome://cloud-chrome-onboarding: import,
// Spaces, Cloud browsing, sync choices and the analytics answer. The account is
// a fake launcher on an EmbeddedTestServer, the file dialog is faked, and the
// default browser is never touched.

#include "chrome/browser/cloud_chrome/onboarding/onboarding_actions.h"

#include <memory>
#include <string>
#include <vector>

#include "base/command_line.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/raw_ptr.h"
#include "base/run_loop.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/single_thread_task_runner.h"
#include "base/test/run_until.h"
#include "base/test/scoped_feature_list.h"
#include "base/test/test_future.h"
#include "base/threading/thread_restrictions.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "chrome/browser/bookmarks/bookmark_model_factory.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/account/cloud_account_service.h"
#include "chrome/browser/cloud_chrome/cloud_browsing.h"
#include "chrome/browser/cloud_chrome/first_run_landing.h"
#include "chrome/browser/cloud_chrome/onboarding/space_setup.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "chrome/browser/cloud_chrome/spaces/space_window_switcher.h"
#include "chrome/browser/global_features.h"
#include "chrome/browser/prefs/session_startup_pref.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/sync/sync_service_factory.h"
#include "chrome/browser/themes/theme_service.h"
#include "chrome/browser/themes/theme_service_factory.h"
#include "chrome/browser/ui/browser.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/common/chrome_switches.h"
#include "chrome/common/pref_names.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "chrome/test/base/ui_test_utils.h"
#include "components/bookmarks/browser/bookmark_model.h"
#include "components/bookmarks/test/bookmark_test_helpers.h"
#include "components/prefs/pref_service.h"
#include "components/signin/public/identity_manager/account_info.h"
#include "components/sync/base/user_selectable_type.h"
#include "components/sync/service/sync_service.h"
#include "components/sync/service/sync_user_settings.h"
#include "content/public/test/browser_test.h"
#include "net/base/url_util.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "net/test/embedded_test_server/http_request.h"
#include "net/test/embedded_test_server/http_response.h"
#include "net/traffic_annotation/network_traffic_annotation_test_helper.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "ui/base/base_window.h"
#include "ui/shell_dialogs/fake_select_file_dialog.h"
#include "url/gurl.h"

#if BUILDFLAG(IS_LINUX)
#include "chrome/browser/cloud_chrome/analytics/analytics_browser.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_service.h"
#include "chrome/browser/ui/views/cloud_chrome/analytics_prompt.h"
#endif

namespace cloud_chrome::onboarding {
namespace {

namespace mojom = cloud_chrome_onboarding::mojom;

constexpr char kInstallToken[] =
    "cci_abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQ";
constexpr char kState[] = "state-0123456789abcdefghijklmnop";
constexpr char kCode[] = "code-0123456789abcdefghijklmnop";

class ImportWaiter : public OnboardingActions::Observer {
 public:
  void OnImportFinished(int32_t source_id,
                        mojom::ImportResult result) override {
    result_.SetValue(result);
  }
  void OnAccountChanged(const mojom::AccountState& account) override {}

  mojom::ImportResult Take() { return result_.Take(); }

 private:
  base::test::TestFuture<mojom::ImportResult> result_;
};

class OnboardingActionsTest : public InProcessBrowserTest {
 protected:
  void SetUpCommandLine(base::CommandLine* command_line) override {
    InProcessBrowserTest::SetUpCommandLine(command_line);
    launcher_.RegisterRequestHandler(base::BindRepeating(
        &OnboardingActionsTest::Serve, base::Unretained(this)));
    ASSERT_TRUE(launcher_.InitializeAndListen());
    command_line->AppendSwitchASCII(
        "cloudchromium-launcher-origin-for-testing",
        launcher_.base_url().GetWithEmptyPath().spec());
    // Spaces as a person has them, without forcing Cloud browsing on.
    command_line->AppendSwitch(switches::kSpacesFollowPrefForTesting);
  }

  void SetUpOnMainThread() override {
    launcher_.StartAcceptingConnections();
    InProcessBrowserTest::SetUpOnMainThread();
    actions_ = CreateOnboardingActions(
        browser()->GetTabStripModel()->GetActiveWebContents());
  }

  void TearDownOnMainThread() override {
    actions_.reset();
    approval_loader_.reset();
    SpaceSetup::Get()->SetWindowCreatorForTesting({});
    EXPECT_TRUE(launcher_.ShutdownAndWaitUntilComplete());
    InProcessBrowserTest::TearDownOnMainThread();
  }

  std::unique_ptr<net::test_server::HttpResponse> Serve(
      const net::test_server::HttpRequest& request) {
    auto response = std::make_unique<net::test_server::BasicHttpResponse>();
    response->set_content_type("application/json");
    if (request.relative_url == "/api/installs/") {
      response->set_code(net::HTTP_CREATED);
      response->set_content(
          std::string(
              "{\"installId\":\"0b6f7c1e-8f3a-4a7e-9a52-3c1d2b4e5f60\","
              "\"installToken\":\"") +
          kInstallToken + "\"}");
    } else if (request.relative_url == "/api/product/login/start/") {
      response->set_code(net::HTTP_CREATED);
      response->set_content(
          std::string("{\"flowId\":\"flow-0123456789abcdefghijklmnop\","
                      "\"state\":\"") +
          kState + "\",\"authorizationUrl\":\"" +
          launcher_.GetURL("/auth/authorize").spec() + "?state=" + kState +
          "\"}");
    } else if (request.relative_url == "/api/product/login/complete/") {
      response->set_code(net::HTTP_CREATED);
      response->set_content(
          "{\"sessionId\":\"session-token-0123456789abcdefghijklmnop\","
          "\"subjectId\":\"https://example.test/auth#user-1\","
          "\"email\":\"ada@example.test\","
          "\"credentialType\":\"product-session\",\"expiresAtMs\":" +
          base::NumberToString((base::Time::Now() + base::Days(1))
                                   .InMillisecondsFSinceUnixEpoch()) +
          "}");
    } else if (request.relative_url == "/api/installs/link/") {
      response->set_content("{\"status\":\"linked\"}");
    } else {
      response->set_code(net::HTTP_NOT_FOUND);
    }
    return response;
  }

  // Signs in through the real loopback flow and waits for the link.
  void SignIn() {
    account::CloudAccountService* service =
        account::CloudAccountService::Get();
    ASSERT_TRUE(service);
    base::test::TestFuture<bool, const std::string&> result;
    service->SignIn(
        base::BindOnce(&OnboardingActionsTest::Approve,
                       base::Unretained(this)),
        result.GetCallback());
    ASSERT_TRUE(result.Get<0>());
    ASSERT_TRUE(base::test::RunUntil([&] { return service->linked(); }));
  }

  void Approve(const GURL& authorization) {
    auto request = std::make_unique<network::ResourceRequest>();
    request->url = GURL(std::string("http://127.0.0.1:49152/callback?code=") +
                        kCode + "&state=" + kState);
    approval_loader_ = network::SimpleURLLoader::Create(
        std::move(request), TRAFFIC_ANNOTATION_FOR_TESTS);
    approval_loader_->DownloadToString(
        g_browser_process->shared_url_loader_factory().get(),
        base::BindOnce([](std::optional<std::string>) {}), 4096);
  }

  spaces::SpaceWindowSwitcher* switcher() {
    return g_browser_process->GetFeatures()
        ->space_browser_service()
        ->window_switcher();
  }

  ProfileAttributesStorage& storage() {
    return g_browser_process->profile_manager()->GetProfileAttributesStorage();
  }

  static mojom::SpaceRequestPtr Request(mojom::SpaceTemplate id, bool own) {
    return mojom::SpaceRequest::New(id, own);
  }

  std::vector<mojom::SpaceResultPtr> Create(
      std::vector<mojom::SpaceRequestPtr> requests) {
    base::test::TestFuture<std::vector<mojom::SpaceResultPtr>> results;
    actions_->CreateSpaces(std::move(requests), results.GetCallback());
    return results.Take();
  }

  std::vector<mojom::SpaceResultPtr> Create(mojom::SpaceTemplate id, bool own) {
    std::vector<mojom::SpaceRequestPtr> requests;
    requests.push_back(Request(id, own));
    return Create(std::move(requests));
  }

  // Personal with the main sign-ins and Work with its own, as a first run.
  void CreatePersonalAndWork(bool work_own_sign_ins) {
    std::vector<mojom::SpaceRequestPtr> requests;
    requests.push_back(Request(mojom::SpaceTemplate::kPersonal, false));
    requests.push_back(
        Request(mojom::SpaceTemplate::kWork, work_own_sign_ins));
    const auto results = Create(std::move(requests));
    ASSERT_EQ(2u, results.size());
    EXPECT_EQ(mojom::SpaceResultCode::kCreated, results[0]->code);
    EXPECT_EQ(mojom::SpaceResultCode::kCreated, results[1]->code);
  }

  BrowserWindowInterface* SpaceNamed(const std::u16string& name) {
    for (BrowserWindowInterface* space : switcher()->GetSpaces()) {
      if (switcher()->GetName(space) == name) {
        return space;
      }
    }
    return nullptr;
  }

  mojom::OnboardingStatePtr State() {
    base::test::TestFuture<mojom::OnboardingStatePtr> state;
    actions_->GetState(state.GetCallback());
    return state.Take();
  }

  mojom::AccountStatePtr SetSync(mojom::SyncChoice choice, bool enabled) {
    base::test::TestFuture<mojom::AccountStatePtr> account;
    actions_->SetSyncChoice(choice, enabled, account.GetCallback());
    return account.Take();
  }

  static bool Selected(Profile* profile, syncer::UserSelectableType type) {
    syncer::SyncService* sync = SyncServiceFactory::GetForProfile(profile);
    return sync && !sync->GetAccountInfo().IsEmpty() &&
           sync->GetUserSettings()->GetSelectedTypes().Has(type);
  }

#if BUILDFLAG(IS_LINUX)
  analytics::AnalyticsService* service() {
    return analytics::GetAnalyticsService();
  }
  // Lifts the test run's block, so the question would be asked.
  void MakeEligible() {
    ASSERT_TRUE(service());
    service()->SetEligibilityForTesting(analytics::Eligibility());
    ASSERT_TRUE(service()->ShouldAsk());
  }
  views::AnalyticsPromptController* Prompt() {
    views::AnalyticsPromptController::MaybeStart(browser());
    auto* controller = views::AnalyticsPromptController::Get();
    if (controller) {
      controller->SetDelaysForTesting(base::Hours(1), base::Hours(1));
    }
    return controller;
  }
#endif

  net::EmbeddedTestServer launcher_;
  std::unique_ptr<network::SimpleURLLoader> approval_loader_;
  std::unique_ptr<OnboardingActions> actions_;
};

IN_PROC_BROWSER_TEST_F(OnboardingActionsTest, ImportsBookmarksFile) {
  base::ScopedTempDir dir;
  base::FilePath file;
  {
    base::ScopedAllowBlockingForTesting allow_blocking;
    ASSERT_TRUE(dir.CreateUniqueTempDir());
    file = dir.GetPath().AppendASCII("bookmarks.html");
    ASSERT_TRUE(base::WriteFile(
        file,
        "<!DOCTYPE NETSCAPE-Bookmark-file-1>\n<TITLE>Bookmarks</TITLE>\n"
        "<H1>Bookmarks</H1>\n<DL><p>\n"
        "<DT><A HREF=\"https://imported.example/\">Imported</A>\n</DL><p>\n"));
  }
  ui::FakeSelectFileDialog::Factory* dialogs =
      ui::FakeSelectFileDialog::RegisterFactory();
  dialogs->SetOpenCallback(base::DoNothing());

  const mojom::OnboardingStatePtr state = State();
  int32_t id = -1;
  for (const auto& source : state->sources) {
    if (source->is_bookmarks_file) {
      id = source->id;
      EXPECT_TRUE(source->bookmarks);
      EXPECT_FALSE(source->imported);
    }
  }
  ASSERT_GE(id, 0);

  ImportWaiter waiter;
  actions_->AddObserver(&waiter);
  // Cancelling is not an error and imports nothing.
  actions_->StartImport(id);
  ASSERT_TRUE(dialogs->GetLastDialog());
  dialogs->GetLastDialog()->CallFileSelectionCanceled();
  EXPECT_EQ(mojom::ImportResult::kCancelled, waiter.Take());

  actions_->StartImport(id);
  ASSERT_TRUE(dialogs->GetLastDialog());
  ASSERT_TRUE(dialogs->GetLastDialog()->CallFileSelected(file, "html"));
  EXPECT_EQ(mojom::ImportResult::kSucceeded, waiter.Take());

  bookmarks::BookmarkModel* model =
      BookmarkModelFactory::GetForBrowserContext(browser()->GetProfile());
  bookmarks::test::WaitForBookmarkModelToLoad(model);
  EXPECT_TRUE(base::test::RunUntil([&] {
    return model->IsBookmarked(GURL("https://imported.example/"));
  }));
  for (const auto& source : State()->sources) {
    EXPECT_EQ(source->id == id, source->imported);
  }
  actions_->RemoveObserver(&waiter);
}

IN_PROC_BROWSER_TEST_F(OnboardingActionsTest, SharedSpaceUsesSameProfile) {
  const size_t profiles = storage().GetNumberOfProfiles();
  CreatePersonalAndWork(/*work_own_sign_ins=*/false);

  EXPECT_EQ(profiles, storage().GetNumberOfProfiles());
  ASSERT_EQ(2u, switcher()->GetSpaces().size());
  // The first Space is the window the person was already in.
  EXPECT_EQ(u"Personal", switcher()->GetName(browser()));
  BrowserWindowInterface* work = SpaceNamed(u"Work");
  ASSERT_TRUE(work);
  EXPECT_NE(work, static_cast<BrowserWindowInterface*>(browser()));
  EXPECT_EQ(browser()->GetProfile(), work->GetProfile());
  EXPECT_EQ(SessionStartupPref::LAST,
            SessionStartupPref::GetStartupPref(browser()->GetProfile()).type);
}

IN_PROC_BROWSER_TEST_F(OnboardingActionsTest,
                       OwnSignInsCreatesNamedProfileWithColor) {
  const size_t profiles = storage().GetNumberOfProfiles();
  CreatePersonalAndWork(/*work_own_sign_ins=*/true);

  EXPECT_EQ(profiles + 1, storage().GetNumberOfProfiles());
  BrowserWindowInterface* work = SpaceNamed(u"Work");
  ASSERT_TRUE(work);
  Profile* profile = work->GetProfile();
  ASSERT_NE(browser()->GetProfile(), profile);
  ProfileAttributesEntry* entry =
      storage().GetProfileAttributesWithPath(profile->GetPath());
  ASSERT_TRUE(entry);
  EXPECT_EQ(u"Work", entry->GetName());
  EXPECT_FALSE(entry->IsOmitted());
  EXPECT_EQ(SkColorSetRGB(0x1f, 0x6b, 0x45),
            ThemeServiceFactory::GetForProfile(profile)->GetUserColor());
  // The person's own profile is not recoloured.
  EXPECT_FALSE(ThemeServiceFactory::GetForProfile(browser()->GetProfile())
                   ->GetUserColor()
                   .has_value());
  EXPECT_EQ(SessionStartupPref::LAST,
            SessionStartupPref::GetStartupPref(profile).type);
}

IN_PROC_BROWSER_TEST_F(OnboardingActionsTest,
                       OnboardingWindowStaysVisibleAfterCreate) {
  CreatePersonalAndWork(/*work_own_sign_ins=*/true);
  EXPECT_TRUE(base::test::RunUntil([&] {
    int visible = 0;
    for (BrowserWindowInterface* space : switcher()->GetSpaces()) {
      visible += space->GetWindow()->IsVisible() ? 1 : 0;
    }
    return visible == 1 && browser()->GetWindow()->IsVisible() &&
           switcher()->visible_space() ==
               static_cast<BrowserWindowInterface*>(browser());
  }));
}

IN_PROC_BROWSER_TEST_F(OnboardingActionsTest, SecondCreateMakesNoDuplicates) {
  CreatePersonalAndWork(/*work_own_sign_ins=*/true);
  const size_t profiles = storage().GetNumberOfProfiles();
  const size_t spaces = switcher()->GetSpaces().size();

  const auto again = Create(mojom::SpaceTemplate::kWork, true);
  ASSERT_EQ(1u, again.size());
  EXPECT_EQ(mojom::SpaceResultCode::kAlreadyCreated, again[0]->code);
  EXPECT_EQ(profiles, storage().GetNumberOfProfiles());
  EXPECT_EQ(spaces, switcher()->GetSpaces().size());

  const auto created = State()->created_spaces.size();
  EXPECT_EQ(2u, created);
}

IN_PROC_BROWSER_TEST_F(OnboardingActionsTest,
                       RetryReusesProfileAfterWindowFailure) {
  const size_t profiles = storage().GetNumberOfProfiles();
  SpaceSetup::Get()->SetWindowCreatorForTesting(base::BindRepeating(
      [](Profile*, base::OnceCallback<void(BrowserWindowInterface*)> done) {
        std::move(done).Run(nullptr);
      }));
  const auto failed = Create(mojom::SpaceTemplate::kWork, true);
  ASSERT_EQ(1u, failed.size());
  EXPECT_EQ(mojom::SpaceResultCode::kFailed, failed[0]->code);
  EXPECT_EQ(profiles + 1, storage().GetNumberOfProfiles());
  EXPECT_TRUE(State()->created_spaces.empty());

  SpaceSetup::Get()->SetWindowCreatorForTesting({});
  const auto retried = Create(mojom::SpaceTemplate::kWork, true);
  ASSERT_EQ(1u, retried.size());
  EXPECT_EQ(mojom::SpaceResultCode::kCreated, retried[0]->code);
  EXPECT_EQ(profiles + 1, storage().GetNumberOfProfiles());
  EXPECT_TRUE(SpaceNamed(u"Work"));
}

IN_PROC_BROWSER_TEST_F(OnboardingActionsTest, DoesNotRenameNamedWindow) {
  switcher()->SetName(browser(), u"Mine");
  const auto results = Create(mojom::SpaceTemplate::kPersonal, false);
  ASSERT_EQ(1u, results.size());
  EXPECT_EQ(mojom::SpaceResultCode::kCreated, results[0]->code);
  EXPECT_EQ(u"Mine", switcher()->GetName(browser()));
  ASSERT_EQ(2u, switcher()->GetSpaces().size());
  EXPECT_TRUE(SpaceNamed(u"Personal"));
}

IN_PROC_BROWSER_TEST_F(OnboardingActionsTest, KeepsStartupChoiceMadeByUser) {
  SessionStartupPref::SetStartupPref(
      browser()->GetProfile(),
      SessionStartupPref(SessionStartupPref::DEFAULT));
  CreatePersonalAndWork(/*work_own_sign_ins=*/true);
  EXPECT_EQ(SessionStartupPref::DEFAULT,
            SessionStartupPref::GetStartupPref(browser()->GetProfile()).type);
  BrowserWindowInterface* work = SpaceNamed(u"Work");
  ASSERT_TRUE(work);
  EXPECT_EQ(SessionStartupPref::LAST,
            SessionStartupPref::GetStartupPref(work->GetProfile()).type);
}

IN_PROC_BROWSER_TEST_F(OnboardingActionsTest,
                       CloudBrowsingAppliesToCreatedProfilesWithoutRelaunch) {
  CreatePersonalAndWork(/*work_own_sign_ins=*/true);
  Profile* work = SpaceNamed(u"Work")->GetProfile();
  ASSERT_FALSE(IsCloudBrowsingEnabled(browser()->GetProfile()));
  ASSERT_FALSE(IsCloudBrowsingEnabled(work));

  base::test::TestFuture<bool> enabled;
  actions_->SetCloudBrowsingEnabled(true, enabled.GetCallback());
  EXPECT_TRUE(enabled.Get());
  EXPECT_TRUE(IsCloudBrowsingEnabled(browser()->GetProfile()));
  EXPECT_TRUE(IsCloudBrowsingEnabled(work));

  // A profile made afterwards gets the choice too.
  const auto results = Create(mojom::SpaceTemplate::kStudy, true);
  ASSERT_EQ(mojom::SpaceResultCode::kCreated, results[0]->code);
  EXPECT_TRUE(IsCloudBrowsingEnabled(SpaceNamed(u"Study")->GetProfile()));

  base::test::TestFuture<bool> disabled;
  actions_->SetCloudBrowsingEnabled(false, disabled.GetCallback());
  EXPECT_FALSE(disabled.Get());
  EXPECT_FALSE(IsCloudBrowsingEnabled(work));
}

IN_PROC_BROWSER_TEST_F(OnboardingActionsTest,
                       SyncChoicesApplyToCreatedProfiles) {
  SignIn();
  Profile* page = browser()->GetProfile();
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return Selected(page, syncer::UserSelectableType::kTabs); }));
  CreatePersonalAndWork(/*work_own_sign_ins=*/true);
  Profile* work = SpaceNamed(u"Work")->GetProfile();

  SetSync(mojom::SyncChoice::kPasswords, true);
  SetSync(mojom::SyncChoice::kOpenTabs, false);
  for (Profile* profile : {page, work}) {
    EXPECT_TRUE(base::test::RunUntil([&] {
      return Selected(profile, syncer::UserSelectableType::kPasswords) &&
             !Selected(profile, syncer::UserSelectableType::kTabs);
    }));
    EXPECT_FALSE(
        profile->GetPrefs()->GetBoolean(prefs::kCloudChromeTabSyncEnabled));
  }

  // A profile made afterwards gets the same choices.
  const auto results = Create(mojom::SpaceTemplate::kStudy, true);
  ASSERT_EQ(mojom::SpaceResultCode::kCreated, results[0]->code);
  Profile* study = SpaceNamed(u"Study")->GetProfile();
  EXPECT_TRUE(base::test::RunUntil([&] {
    return Selected(study, syncer::UserSelectableType::kPasswords) &&
           !Selected(study, syncer::UserSelectableType::kTabs) &&
           !Selected(study, syncer::UserSelectableType::kBookmarks);
  }));
  EXPECT_TRUE(base::test::RunUntil([&] {
    const mojom::AccountStatePtr account = State()->account.Clone();
    return account->sync_ready && account->passwords && !account->open_tabs &&
           !account->bookmarks_and_history;
  }));
}

IN_PROC_BROWSER_TEST_F(OnboardingActionsTest,
                       SyncChoiceWhileSignedOutIsRefused) {
  const mojom::AccountStatePtr account =
      SetSync(mojom::SyncChoice::kOpenTabs, false);
  EXPECT_FALSE(account->signed_in);
  EXPECT_FALSE(account->passwords);
  // Nothing was written.
  EXPECT_TRUE(browser()
                  ->GetProfile()
                  ->GetPrefs()
                  ->FindPreference(prefs::kCloudChromeTabSyncEnabled)
                  ->IsDefaultValue());
  SetSync(mojom::SyncChoice::kPasswords, true);
}

#if BUILDFLAG(IS_LINUX)
IN_PROC_BROWSER_TEST_F(OnboardingActionsTest, AnalyticsAnswerStopsPrompt) {
  MakeEligible();
  EXPECT_EQ(mojom::AnalyticsState::kUnanswered, State()->analytics);
  base::test::TestFuture<mojom::AnalyticsState> answer;
  actions_->SetAnalyticsEnabled(false, answer.GetCallback());
  EXPECT_EQ(mojom::AnalyticsState::kNotSharing, answer.Get());
  EXPECT_FALSE(service()->ShouldAsk());
  EXPECT_FALSE(service()->enabled());
}

class OnboardingAnalyticsPromptTest : public OnboardingActionsTest {
 public:
  OnboardingAnalyticsPromptTest() {
    prompt_feature_.InitAndEnableFeature(views::kCloudChromeAnalyticsPrompt);
  }

 private:
  base::test::ScopedFeatureList prompt_feature_;
};

IN_PROC_BROWSER_TEST_F(OnboardingAnalyticsPromptTest,
                       PromptWaitsWhileOnboardingIsOpen) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), GURL(kOnboardingUrl)));
  MakeEligible();
  views::AnalyticsPromptController* prompt = Prompt();
  ASSERT_TRUE(prompt);
  prompt->ShowNowForTesting();
  EXPECT_FALSE(prompt->HasOpenDialog());

  // Another tab in front, as during sign-in: still held back.
  ASSERT_TRUE(AddTabAtIndexToBrowser(browser(), 1, GURL("about:blank"),
                                     ui::PAGE_TRANSITION_TYPED));
  prompt->ShowNowForTesting();
  EXPECT_FALSE(prompt->HasOpenDialog());

  browser()->GetTabStripModel()->ActivateTabAt(0);
  ASSERT_TRUE(
      ui_test_utils::NavigateToURL(browser(), GURL("chrome://version/")));
  prompt->ShowNowForTesting();
  EXPECT_TRUE(prompt->HasOpenDialog());
}
#endif  // BUILDFLAG(IS_LINUX)

}  // namespace
}  // namespace cloud_chrome::onboarding
