// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Signing in for a local agent in a real browser, over its real socket: saved
// logins of a real password store, and what the person types on a card that is
// the test. Every password here is made up, and every page is the test's own.

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/environment.h"
#include "base/no_destructor.h"
#include "base/strings/strcat.h"
#include "base/test/bind.h"
#include "base/test/run_until.h"
#include "base/test/scoped_feature_list.h"
#include "base/test/test_future.h"
#include "base/test/values_test_util.h"
#include "chrome/browser/cloud_chrome/local_agent/agent_logins.h"
#include "chrome/browser/cloud_chrome/local_agent/agent_secrets.h"
#include "chrome/browser/cloud_chrome/local_agent/agent_sign_in.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_browsertest_base.h"
#include "chrome/browser/history/history_service_factory.h"
#include "chrome/browser/password_manager/factories/profile_password_store_factory.h"
#include "chrome/browser/sessions/session_common_utils.h"
#include "chrome/browser/themes/theme_service.h"
#include "chrome/browser/themes/theme_service_factory.h"
#include "chrome/browser/ui/views/cloud_chrome/agent_notice_controller.h"
#include "chrome/browser/ui/views/cloud_chrome/agent_secret_card_view.h"
#include "chrome/browser/ui/views/cloud_chrome/space_overview_view.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/views/toolbar/toolbar_view.h"
#include "chrome/browser/webdata_services/web_data_service_factory.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/passwords/manage_passwords_ui_controller.h"
#include "chrome/common/chrome_features.h"
#include "components/autofill/core/browser/webdata/autocomplete/autocomplete_entry.h"
#include "components/autofill/core/browser/webdata/autofill_webdata_service.h"
#include "components/device_reauth/mock_device_authenticator.h"
#include "components/webdata/common/web_data_results.h"
#include "components/history/core/browser/history_service.h"
#include "components/history/core/browser/history_types.h"
#include "components/password_manager/core/browser/password_store/password_store_interface.h"
#include "components/password_manager/core/browser/password_store/stored_credential.h"
#include "content/public/test/hit_test_region_observer.h"
#include "content/public/test/test_navigation_observer.h"
#include "net/dns/mock_host_resolver.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "ui/aura/window.h"
#include "ui/base/ime/text_input_client.h"
#include "ui/events/base_event_utils.h"
#include "ui/events/test/event_generator.h"
#include "ui/snapshot/snapshot.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/controls/button/checkbox.h"
#include "ui/views/controls/button/image_button.h"
#include "ui/views/controls/button/md_text_button.h"
#include "ui/views/controls/label.h"
#include "ui/views/controls/textfield/textfield.h"
#include "ui/views/test/button_test_api.h"
#include "ui/views/view_utils.h"

namespace cloud_chrome::local_agent {
namespace {

constexpr char kSite[] = "site.com";
constexpr char kSaved[] = "made-up-saved-9";
constexpr char16_t kSaved16[] = u"made-up-saved-9";
constexpr char kTyped[] = "made-up-typed-7";
constexpr char16_t kTyped16[] = u"made-up-typed-7";

std::string Input(const char* type, const char* name, const char* extra = "") {
  return base::StrCat({"<input type=", type, " aria-label='", name, "' name='",
                       name, "' id='", name, "' ", extra, ">"});
}

std::unique_ptr<net::test_server::HttpResponse> SignInPages(
    const net::test_server::HttpRequest& request) {
  const std::string path =
      request.relative_url.substr(0, request.relative_url.find('?'));
  std::string body = "<!doctype html><meta charset=utf-8>";
  auto form = [&](const std::string& title, const std::string& fields,
                  const std::string& action = "/done",
                  const std::string& method = "post") {
    base::StrAppend(&body, {"<title>", title, "</title><form action='", action,
                            "' method=", method, ">", fields,
                            "<button>Sign in</button></form>"});
  };
  // What is typed is shown back, as a careless page might.
  const std::string echo =
      "<p id=echo></p><script>addEventListener('input', e => "
      "echo.textContent = 'You typed ' + e.target.value)</script>";
  if (path == "/login") {
    form("Sign in", Input("text", "Username") + Input("password", "Password"));
    body += echo;
  } else if (path == "/get") {
    // A form sent with GET puts the password into the address.
    form("Sign in", Input("text", "Username") + Input("password", "Password"),
         "/sent", "get");
  } else if (path == "/sent") {
    body +=
        "<title></title><p>in</p><script>document.title = 'For ' + "
        "new URLSearchParams(location.search).get('Password')</script>";
  } else if (path == "/username") {
    form("Who", Input("text", "Username"), "/password", "get");
  } else if (path == "/who") {
    form("Who", Input("text", "Username"), "/spinner", "get");
  } else if (path == "/spinner") {
    body += "<title>Wait</title><p>We could not find that account</p>";
  } else if (path == "/retry") {
    // A wrong password brings the form back.
    form("Again", Input("text", "Username") + Input("password", "Password"),
         "/retry");
  } else if (path == "/retry-asks") {
    // As "/retry", on a page the browser asks before it closes.
    form("Again", Input("text", "Username") + Input("password", "Password"),
         "/retry-asks");
    body += "<script>addEventListener('beforeunload', () => {})</script>";
  } else if (path == "/number") {
    form("Bank",
         Input("number", "Username") + Input("password", "Password"));
  } else if (path == "/password") {
    form("Password", Input("password", "Password"));
  } else if (path == "/change") {
    form("Change", Input("password", "Current") + Input("password", "New") +
                       Input("password", "Confirm"));
  } else if (path == "/code") {
    std::string boxes;
    for (const char* name : {"D1", "D2", "D3", "D4", "D5", "D6"}) {
      boxes += Input("text", name, "maxlength=1");
    }
    form("Code", boxes + Input("text", "Other"));
  } else if (path == "/code1") {
    form("Code", Input("text", "Code", "autocomplete=one-time-code"));
  } else if (path == "/abroad") {
    form("Sign in", Input("password", "Password"),
         "https://other.com/collect");
  } else if (path == "/downgrade") {
    form("Sign in", Input("password", "Password"), "http://site.com/collect");
  } else if (path == "/renew") {
    form("Change",
         Input("password", "Old", "autocomplete=current-password") +
             Input("password", "New", "autocomplete=new-password") +
             Input("password", "Again", "autocomplete=new-password"));
  } else if (path == "/town") {
    form("Town", Input("text", "town"));
  } else if (path == "/shadow") {
    body +=
        "<title>Shadow</title><div id=host></div><script>const root = "
        "host.attachShadow({mode: 'open'}); root.innerHTML = \"<input "
        "type=password id=pw aria-label=Hidden>\"; window.field = "
        "root.getElementById('pw')</script>";
  } else if (path == "/opener") {
    // Sign-in with another provider, in a pop-up that reports back.
    body +=
        "<title>Opener</title><button onclick=\"window.open("
        "location.origin.replace('site.com', 'other.com') + '/provider', 'p', "
        "'width=400,height=500')\">Sign in with Provider</button><script>"
        "window.log = []; addEventListener('message', e => log.push(e.data));"
        "</script>";
  } else if (path == "/provider") {
    form("Provider", Input("text", "Username") + Input("password", "Password"),
         "/provider-done");
  } else if (path == "/provider-done") {
    body +=
        "<title>Done</title><script>opener.postMessage('signed in', '*'); "
        "window.close()</script>";
  } else if (path == "/repeat") {
    // A page that puts the password wherever it can.
    form("Repeat", Input("text", "Username") + Input("password", "Password"));
    body += R"HTML(
<button onclick="alert('You typed ' + Password.value + ' '
    + 'x'.repeat(5000))">Repeat it</button>
<button onclick="prompt('Again?', Password.value)">Ask again</button>
<button id=named>Log in as</button>
<button onclick="window.open('/sent?Password=' + Password.value)">Open sent
</button>
<script>addEventListener('input',
    () => named.textContent = 'Log in as ' + Password.value)</script>)HTML";
  } else if (path == "/done") {
    body += "<title>Welcome</title><p>Welcome in</p>";
  } else {
    return nullptr;
  }
  auto response = std::make_unique<net::test_server::BasicHttpResponse>();
  response->set_content_type("text/html; charset=utf-8");
  response->set_content(body);
  return response;
}

class AgentSignInTest : public LocalAgentBrowserTest {
 public:
  // So that a page over http stays one.
  AgentSignInTest() { features_.InitAndDisableFeature(features::kHttpsUpgrades); }

 protected:
  void SetUpOnMainThread() override {
    LocalAgentBrowserTest::SetUpOnMainThread();
    https_.SetCertHostnames(
        {"site.com", "login.site.com", "other.com", "localhost",
         "accounts.a-very-long-name-that-goes-on-and-on-to-be-wrapped."
         "and-another-long-label-after-it.site.com",
         "xn--e1awd7f.com"});
    https_.RegisterRequestHandler(base::BindRepeating(&SignInPages));
    ASSERT_TRUE(https_.Start());
  }

  std::string Https(const std::string& path, const std::string& host = kSite) {
    return https_.GetURL(host, path).spec();
  }
  url::Origin SiteOrigin(const std::string& host = kSite) {
    return url::Origin::Create(GURL(Https("/", host)));
  }

  // The person's profile is on for agents; without it an agent gets an empty
  // one.
  void UseMyProfile() {
    Allow(browser()->GetProfile()->GetPath(), true);
  }

  void Save(const std::u16string& username,
            const std::u16string& password,
            const std::string& host = kSite) {
    password_manager::StoredCredential credential;
    credential.signon_realm = https_.GetURL(host, "/").spec();
    credential.url = https_.GetURL(host, "/login");
    credential.username_value = username;
    credential.password_value = password_manager::PasswordString(std::u16string(password));
    credential.date_created = base::Time::Now();
    auto store = ProfilePasswordStoreFactory::GetForProfile(
        browser()->GetProfile(), ServiceAccessType::EXPLICIT_ACCESS);
    base::RunLoop loop;
    store->AddLogin(std::move(credential), loop.QuitClosure());
    loop.Run();
  }

  // The card is the test: questions are asked, and answered through the
  // interface the card uses.
  // Every window's own card goes, so that there is no one to ask until
  // AttachCard().
  void NoCard() {
    GlobalBrowserCollection::GetInstance()->ForEach(
        [](BrowserWindowInterface* window) {
          views::AgentNoticeController* notices =
              BrowserView::GetBrowserViewForBrowser(window)
                  ->agent_notices_for_testing();
          if (notices) {
            notices->DetachSecretCardForTesting();
          }
          return true;
        });
  }

  void AttachCard() {
    card_ = service()->sign_in().AttachCard(
        base::BindLambdaForTesting([this] { ++card_changes_; }));
  }

  // As a program that says who it is, the same in every session of it.
  std::unique_ptr<Client> ConnectAs(const std::string& program) {
    auto client = std::make_unique<Client>();
    client->stream = std::make_unique<TestConnection>(service()->socket_path());
    TestConnection* stream = client->stream.get();
    stream->Send(BuildRequest(
        "POST", "/local/v1/session", "",
        base::StrCat({R"({"protocolVersion":3,"clientName":"Tester",)",
                      R"("clientPid":1,"programId":")", program, R"("})"})));
    const std::string line = OffThread([&] {
      return stream->ReadStreamStatus() == 200 ? stream->ReadLine().value_or("")
                                               : std::string();
    });
    const base::DictValue first =
        TestResponse{.status = 200, .body = line}.Dict();
    client->token = Field(first, "token");
    return client;
  }

  void Start(const std::string& path = "/login",
             const std::string& host = kSite) {
    TurnOn();
    client_ = ConnectAs(std::string(32, 'a'));
    ASSERT_TRUE(CreateSpace(*client_));
    Go(Https(path, host));
  }

  void Go(const std::string& url) {
    if (page_.empty()) {
      page_ = Open(*client_, url);
    } else {
      ASSERT_EQ("applied", Field(Run(*client_, "page.goto",
                                     Param("url", url), page_),
                                 "status"));
    }
    ASSERT_TRUE(Committed(url));
    Look();
  }

  content::WebContents* AgentContents() {
    return AgentWindow()->GetTabStripModel()->GetActiveWebContents();
  }
  bool Committed(const std::string& url) {
    return base::test::RunUntil([&] {
      return AgentContents()->GetLastCommittedURL().spec() == url &&
             !AgentContents()->IsLoading();
    });
  }
  content::EvalJsResult Eval(const std::string& script) {
    return content::EvalJs(AgentContents(), script,
                           content::EXECUTE_SCRIPT_NO_USER_GESTURE);
  }
  std::string Value(const std::string& id) {
    return Eval("document.getElementById('" + id + "').value").ExtractString();
  }

  void Look() {
    look_ = Snapshot(*client_, page_);
    ASSERT_EQ("applied", Field(look_, "status")) << Text(look_);
  }

  std::string Ref(const std::string& name) {
    if (const base::ListValue* nodes =
            look_.FindListByDottedPath("result.snapshot.nodes")) {
      for (const base::Value& value : *nodes) {
        const base::DictValue& node = value.GetDict();
        const std::string role = Field(node, "role");
        if (Field(node, "name") == name && node.FindString("ref") &&
            role != "staticText" && role != "labelText") {
          return *node.FindString("ref");
        }
      }
    }
    ADD_FAILURE() << "no element " << name << " in " << Text(look_);
    return std::string();
  }

  base::DictValue Act(const std::string& method, base::DictValue params) {
    base::DictValue command = base::test::ParseJsonDict(
        Envelope(*client_, method, std::move(params), page_));
    command.Set(
        "expectedDocumentGeneration",
        ListedPage(*client_, page_).FindInt("documentGeneration").value_or(0));
    return Post(*client_, "/product/commands",
                base::WriteJson(command).value_or(""))
        .Dict();
  }

  base::DictValue Click(const std::string& name) {
    return Act("page.element_click",
               base::DictValue().Set("target",
                                     base::DictValue().Set("ref", Ref(name))));
  }

  // Exercise the same approval path as the native Allow once button.
  base::DictValue ApproveSaved(const std::string& username = "Username",
                               const std::string& password = "Password",
                               const std::string& account = "") {
    auto first = Login(username, password, account);
    EXPECT_EQ("waiting", Result(first));
    if (Result(first) != "waiting") {
      return first;
    }
    const auto id = Field(first, "result.askId");
    service()->sign_in().BringUp(id);
    EXPECT_EQ(SecretAsk::Kind::kUnlock, Card().kind);
    service()->sign_in().Unlock(id);
    EXPECT_EQ("given", Result(Get(id)));
    return Login(username, password, account);
  }

  base::DictValue Login(const std::string& username = "Username",
                        const std::string& password = "Password",
                        const std::string& account = "") {
    base::DictValue params;
    if (!username.empty()) {
      params.Set("usernameRef", Ref(username));
    }
    if (!password.empty()) {
      params.Set("passwordRef", Ref(password));
    }
    if (!account.empty()) {
      params.Set("accountId", account);
    }
    return Act("login.fill", std::move(params));
  }

  base::ListValue Fields(
      const std::vector<std::pair<std::string, std::string>>& fields) {
    base::ListValue list;
    for (const auto& [name, kind] : fields) {
      list.Append(base::DictValue().Set("ref", Ref(name)).Set("kind", kind));
    }
    return list;
  }
  base::DictValue Ask(
      const std::string& kind,
      const std::vector<std::pair<std::string, std::string>>& fields,
      base::DictValue more = base::DictValue()) {
    more.Set("kind", kind);
    more.Set("fields", Fields(fields));
    return Act("secret.ask", std::move(more));
  }
  base::DictValue Fill(
      const std::string& ref,
      const std::vector<std::pair<std::string, std::string>>& fields) {
    return Act(
        "secret.fill",
        base::DictValue().Set("secretRef", ref).Set("fields", Fields(fields)));
  }
  base::DictValue Get(const std::string& ask_id,
                      int wait_ms = 0,
                      bool withdraw = false) {
    base::DictValue params;
    params.Set("askId", ask_id);
    params.Set("waitMs", wait_ms);
    if (withdraw) {
      params.Set("withdraw", true);
    }
    return Run(*client_, "secret.get", std::move(params));
  }

  // The status of an applied receipt, else the reason it was refused.
  static std::string Result(const base::DictValue& receipt) {
    const std::string status = Field(receipt, "result.status");
    if (!status.empty()) {
      return status;
    }
    const std::string reason = Field(receipt, "failure.reason");
    return reason.empty() ? Text(receipt) : reason;
  }

  // The question the card shows. The test fails without one.
  const SecretAsk& Card() {
    static base::NoDestructor<SecretAsk> none;
    const SecretAsk* ask = service()->sign_in().CurrentAsk();
    EXPECT_TRUE(ask);
    return ask ? *ask : *none;
  }
  void Answer(const std::u16string& username,
              const std::u16string& password,
              bool save = false) {
    service()->sign_in().Answer(Card().id, username, password, save);
  }

  std::vector<SavedLogin> Saved(const std::string& host = kSite) {
    base::test::TestFuture<std::vector<SavedLogin>> logins;
    FindSavedLogins(AgentContents(), SiteOrigin(host), logins.GetCallback());
    return logins.Get();
  }

  bool InHistory(const std::string& url) {
    history::HistoryService* history = HistoryServiceFactory::GetForProfile(
        browser()->GetProfile(), ServiceAccessType::EXPLICIT_ACCESS);
    base::test::TestFuture<history::QueryURLResult> result;
    base::CancelableTaskTracker tracker;
    history->QueryURL(GURL(url), result.GetCallback(), &tracker);
    return result.Get().success;
  }

  base::test::ScopedFeatureList features_;
  net::EmbeddedTestServer https_{net::EmbeddedTestServer::TYPE_HTTPS};
  std::unique_ptr<Client> client_;
  std::string page_;
  base::DictValue look_;
  base::CallbackListSubscription card_;
  int card_changes_ = 0;
};

IN_PROC_BROWSER_TEST_F(AgentSignInTest, FillsTheSavedLoginAndHidesIt) {
  UseMyProfile();
  Save(u"ada", kSaved16);
  Start();
  // Nothing was put there by itself.
  EXPECT_EQ("", Value("Password"));

  const base::DictValue filled = ApproveSaved();
  ASSERT_EQ("filled", Result(filled)) << Text(filled);
  EXPECT_EQ("saved", Field(filled, "result.source"));
  EXPECT_EQ("ada", Field(filled, "result.username"));
  EXPECT_EQ(kSite, Field(filled, "result.savedFor"));
  EXPECT_EQ(std::string::npos, Text(filled).find(kSaved));
  EXPECT_EQ("ada", Value("Username"));
  EXPECT_EQ(kSaved, Value("Password"));
  EXPECT_TRUE(service()->sign_in().OpenAsks().empty());

  // Not in what the agent sees, though the page shows it.
  Look();
  EXPECT_EQ(std::string::npos, Text(look_).find(kSaved)) << Text(look_);
  EXPECT_NE(std::string::npos, Text(look_).find("You typed [hidden]"));

  ASSERT_EQ("applied", Field(Click("Sign in"), "status"));
  ASSERT_TRUE(Committed(Https("/done")));
  // The password manager asks nothing for the agent's window.
  EXPECT_EQ(password_manager::ui::INACTIVE_STATE,
            ManagePasswordsUIController::FromWebContents(AgentContents())
                ->GetState());
  EXPECT_EQ(1u, Saved().size());
}

IN_PROC_BROWSER_TEST_F(AgentSignInTest, SavedApprovalIsBoundToOneForm) {
  UseMyProfile();
  Save(u"ada", kSaved16);
  AttachCard();
  Start();
  const auto ask = Field(Login(), "result.askId");
  ASSERT_EQ("waiting", Result(Get(ask)));
  service()->sign_in().Unlock(ask);
  EXPECT_EQ("waiting", Result(Login("", "Password")));
  EXPECT_EQ("", Value("Password"));
  Go(Https("/login"));
  EXPECT_EQ("waiting", Result(Login()));
  EXPECT_EQ("", Value("Password"));
  service()->sign_in().UseAnother(Card().id);
  EXPECT_EQ(SecretAsk::Kind::kLogin, Card().kind);
  Answer(u"other", kTyped16);
  ASSERT_EQ("filled", Result(Login()));
  EXPECT_EQ(kTyped, Value("Password"));
  EXPECT_EQ("waiting", Result(Login()));
}

IN_PROC_BROWSER_TEST_F(AgentSignInTest, ChoosesBetweenAccounts) {
  UseMyProfile();
  Save(u"ada", kSaved16);
  Save(u"grace", u"made-up-other-3");
  Start();
  const base::DictValue choose = Login();
  ASSERT_EQ("choose_account", Result(choose)) << Text(choose);
  const base::ListValue* accounts =
      choose.FindListByDottedPath("result.accounts");
  ASSERT_TRUE(accounts);
  ASSERT_EQ(2u, accounts->size());
  EXPECT_EQ(std::string::npos, Text(choose).find("made-up"));
  EXPECT_EQ("", Value("Password"));
  std::string grace;
  for (const base::Value& account : *accounts) {
    if (Field(account.GetDict(), "username") == "grace") {
      grace = Field(account.GetDict(), "accountId");
    }
  }
  const base::DictValue filled = ApproveSaved("Username", "Password", grace);
  ASSERT_EQ("filled", Result(filled)) << Text(filled);
  EXPECT_EQ("made-up-other-3", Value("Password"));
  // The one used is used again.
  Go(Https("/login"));
  EXPECT_EQ("waiting", Result(Login()));
  EXPECT_EQ(u"grace", Card().username);
}

IN_PROC_BROWSER_TEST_F(AgentSignInTest, ALoginOfTheSameSiteAndOfNoOther) {
  UseMyProfile();
  Save(u"ada", kSaved16, "login.site.com");
  Start();
  NoCard();
  EXPECT_EQ("no_saved_login", Result(Login()));
  EXPECT_EQ("", Value("Password"));

  // Another registered domain has none of it.
  Go(Https("/login", "other.com"));
  NoCard();
  EXPECT_EQ("no_saved_login", Result(Login()));
  EXPECT_EQ("", Value("Password"));
}

IN_PROC_BROWSER_TEST_F(AgentSignInTest, RefusesPagesThatAreNotSecure) {
  UseMyProfile();
  Save(u"ada", kSaved16);
  AttachCard();
  Start("/downgrade");
  // A form that would send it over http.
  EXPECT_EQ("not_secure", Result(Ask("password", {{"Password", "password"}},
                                     base::DictValue().Set("problem",
                                                           "refused"))));
  // A page over http, not on this machine.
  net::EmbeddedTestServer plain;
  plain.RegisterRequestHandler(
      base::BindRepeating(&SignInPages));
  ASSERT_TRUE(plain.Start());
  Go(plain.GetURL("plain.test", "/login").spec());
  EXPECT_EQ("not_secure", Result(Login()));
  EXPECT_EQ("not_secure",
            Result(Ask("password", {{"Password", "password"}})));
  EXPECT_EQ("", Value("Password"));
  EXPECT_TRUE(service()->sign_in().OpenAsks().empty());
}

IN_PROC_BROWSER_TEST_F(AgentSignInTest, RefusesAPageWithACertificateError) {
  UseMyProfile();
  AttachCard();
  net::EmbeddedTestServer expired(net::EmbeddedTestServer::TYPE_HTTPS);
  expired.SetSSLConfig(net::EmbeddedTestServer::CERT_EXPIRED);
  expired.RegisterRequestHandler(base::BindRepeating(&SignInPages));
  ASSERT_TRUE(expired.Start());
  Start("/done");
  // Clicked through, as a person would.
  const GURL url = expired.GetURL("127.0.0.1", "/login");
  ASSERT_EQ("applied", Field(Run(*client_, "page.goto",
                                 Param("url", url.spec()), page_),
                             "status"));
  ASSERT_TRUE(Committed(url.spec()));
  ASSERT_TRUE(content::ExecJs(AgentContents(),
                              "certificateErrorPageController.proceed()"));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return AgentContents()->GetTitle() == u"Sign in"; }));
  Look();
  EXPECT_EQ("not_secure", Result(Login()));
  EXPECT_EQ("not_secure", Result(Ask("password", {{"Password", "password"}})));
}

IN_PROC_BROWSER_TEST_F(AgentSignInTest, AsksThePersonWhenNothingIsSaved) {
  UseMyProfile();
  Start();
  // With no card there is no one to ask.
  NoCard();
  EXPECT_EQ("no_saved_login", Result(Login()));
  EXPECT_EQ("no_card", Result(Ask("password", {{"Password", "password"}})));

  AttachCard();
  service()->ClearActivity();
  const base::DictValue waiting = Login();
  ASSERT_EQ("waiting", Result(waiting)) << Text(waiting);
  const std::string ask = Field(waiting, "result.askId");
  EXPECT_GT(card_changes_, 0);
  ASSERT_EQ(1u, service()->activity().size());
  EXPECT_EQ(u"asked you for a password", service()->activity().back().what);
  const SecretAsk& card = Card();
  EXPECT_EQ(ask, card.id);
  EXPECT_EQ(SecretAsk::Kind::kLogin, card.kind);
  EXPECT_FALSE(card.later);
  EXPECT_TRUE(card.no_saved_password);
  EXPECT_FALSE(card.empty_profile);
  EXPECT_TRUE(card.can_save);
  EXPECT_NE(std::u16string::npos, card.site.find(u"site.com"));
  // Asked again, it is the same question.
  EXPECT_EQ(ask, Field(Login(), "result.askId"));
  // Not visited before today.
  EXPECT_TRUE(base::test::RunUntil([&] { return Card().new_site; }));
  EXPECT_EQ("waiting", Result(Get(ask)));

  // A wait is answered as soon as the person has.
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, base::BindLambdaForTesting([&] {
        Answer(u"ada", kTyped16);
      }),
      base::Milliseconds(500));
  const base::DictValue given = Get(ask, 20000);
  ASSERT_EQ("given", Result(given)) << Text(given);
  const std::string ref = Field(given, "result.secretRef");
  EXPECT_TRUE(ref.starts_with("secret-")) << ref;
  EXPECT_EQ("ada", Field(given, "result.username"));
  EXPECT_EQ(std::string::npos, Text(given).find(kTyped));
  EXPECT_FALSE(service()->sign_in().CurrentAsk());
  // Nothing is in the page until the agent says so.
  EXPECT_EQ("", Value("Password"));

  const base::DictValue filled = Login();
  ASSERT_EQ("filled", Result(filled)) << Text(filled);
  EXPECT_EQ("typed", Field(filled, "result.source"));
  EXPECT_EQ(kTyped, Value("Password"));
  EXPECT_EQ("ada", Value("Username"));
  Look();
  EXPECT_EQ(std::string::npos, Text(look_).find(kTyped)) << Text(look_);
  // Neither a second fill nor a sibling origin can redeem the grant.
  EXPECT_EQ("secret_gone", Result(Fill(ref, {{"Username", "username"},
                                             {"Password", "password"}})));
  EXPECT_EQ("waiting", Result(Login()));
  Go(Https("/password", "login.site.com"));
  EXPECT_EQ("secret_gone", Result(Fill(ref, {{"Password", "password"}})));
  EXPECT_EQ("", Value("Password"));
  Go(Https("/password", "other.com"));
  EXPECT_EQ("secret_gone", Result(Fill(ref, {{"Password", "password"}})));
  EXPECT_EQ("", Value("Password"));
  EXPECT_EQ("secret_gone",
            Result(Fill("secret-0", {{"Password", "password"}})));
  // Not ticked: nothing was saved.
  EXPECT_TRUE(Saved().empty());
}

IN_PROC_BROWSER_TEST_F(AgentSignInTest, SavesOnlyWhenTickedAndItWorked) {
  UseMyProfile();
  AttachCard();
  Start();
  const std::string ask = Field(Login(), "result.askId");
  Answer(u"ada", kTyped16, /*save=*/true);
  ASSERT_EQ("filled", Result(Login()));
  Look();
  // Not yet: the sign-in page is still there.
  EXPECT_TRUE(Saved().empty());
  ASSERT_EQ("applied", Field(Click("Sign in"), "status"));
  ASSERT_TRUE(Committed(Https("/done")));
  EXPECT_TRUE(Saved().empty());
  Look();
  EXPECT_TRUE(base::test::RunUntil([&] { return Saved().size() == 1; }));
  const std::vector<SavedLogin> saved = Saved();
  ASSERT_EQ(1u, saved.size());
  EXPECT_EQ(u"ada", saved[0].username);
  EXPECT_EQ(kTyped16, saved[0].password.value());
}

IN_PROC_BROWSER_TEST_F(AgentSignInTest, SaysThatTheSavedPasswordFailed) {
  UseMyProfile();
  Save(u"ada", kSaved16);
  AttachCard();
  Start();
  ASSERT_EQ("filled", Result(ApproveSaved()));
  Go(Https("/login"));
  const base::DictValue waiting =
      Ask("password", {{"Password", "password"}},
          base::DictValue().Set("problem", "refused"));
  ASSERT_EQ("waiting", Result(waiting)) << Text(waiting);
  EXPECT_TRUE(Card().saved_failed);
  EXPECT_EQ(u"ada", Card().username);
  ASSERT_EQ(1u, Card().saved_usernames.size());
}

IN_PROC_BROWSER_TEST_F(AgentSignInTest, UsernameFirstAndChangingAPassword) {
  UseMyProfile();
  AttachCard();
  Start("/username");
  const std::string ask = Field(Login("Username", ""), "result.askId");
  // The second page needs a separate approval.
  EXPECT_TRUE(Card().username_only);
  EXPECT_FALSE(Card().can_save);
  EXPECT_EQ(SecretAsk::Kind::kLogin, Card().kind);
  Answer(u"ada", kTyped16);
  const base::DictValue first = Login("Username", "");
  ASSERT_EQ("filled", Result(first)) << Text(first);
  EXPECT_EQ("ada", Value("Username"));
  Go(Https("/password"));
  ASSERT_EQ("waiting", Result(Login("", "Password")));
  Answer(u"ada", kTyped16, false);
  ASSERT_EQ("filled", Result(Login("", "Password")));
  EXPECT_EQ(kTyped, Value("Password"));

  // A new password is typed by the person, into both of its fields.
  Go(Https("/change"));
  ASSERT_EQ("waiting", Result(Login("", "Current")));
  Answer(u"ada", kTyped16, false);
  ASSERT_EQ("filled", Result(Login("", "Current")));
  const base::DictValue fresh =
      Ask("password", {{"New", "password"}, {"Confirm", "password"}},
          base::DictValue().Set("problem", "refused"));
  ASSERT_EQ("waiting", Result(fresh)) << Text(fresh);
  EXPECT_EQ(SecretAsk::Kind::kPassword, Card().kind);
  Answer(u"", u"made-up-new-5");
  const std::string ref =
      Field(Get(Field(fresh, "result.askId")), "result.secretRef");
  ASSERT_EQ("filled", Result(Fill(ref, {{"New", "password"},
                                        {"Confirm", "password"}})));
  EXPECT_EQ(kTyped, Value("Current"));
  EXPECT_EQ("made-up-new-5", Value("New"));
  EXPECT_EQ("made-up-new-5", Value("Confirm"));
}

IN_PROC_BROWSER_TEST_F(AgentSignInTest, ACodeIsUsedOnce) {
  UseMyProfile();
  AttachCard();
  Start("/code");
  const std::vector<std::pair<std::string, std::string>> boxes = {
      {"D1", "code"}, {"D2", "code"}, {"D3", "code"},
      {"D4", "code"}, {"D5", "code"}, {"D6", "code"}};
  EXPECT_EQ("wrong_field",
            Result(Ask("code", {{"D1", "code"}, {"Other", "code"}})));
  const base::DictValue waiting = Ask("code", boxes);
  ASSERT_EQ("waiting", Result(waiting)) << Text(waiting);
  EXPECT_EQ(SecretAsk::Kind::kCode, Card().kind);
  EXPECT_EQ(6, Card().code_boxes);
  EXPECT_FALSE(Card().can_save);
  Answer(u"", u"493 817");
  const std::string ref =
      Field(Get(Field(waiting, "result.askId")), "result.secretRef");
  // Only where the person was asked to send it.
  EXPECT_EQ("secret_gone", Result(Fill(ref, {{"Other", "code"}})));
  ASSERT_EQ("filled", Result(Fill(ref, boxes)));
  EXPECT_EQ("4", Value("D1"));
  EXPECT_EQ("7", Value("D6"));
  EXPECT_EQ("secret_gone", Result(Fill(ref, boxes)));

  // One field, and the same code shown back is hidden.
  Go(Https("/code1"));
  const base::DictValue one = Ask("code", {{"Code", "code"}});
  ASSERT_EQ("waiting", Result(one)) << Text(one);
  Answer(u"", u"615243");
  ASSERT_EQ("filled",
            Result(Fill(Field(Get(Field(one, "result.askId")),
                              "result.secretRef"),
                        {{"Code", "code"}})));
  EXPECT_EQ("615243", Value("Code"));
  Look();
  EXPECT_EQ(std::string::npos, Text(look_).find("615243")) << Text(look_);
}

IN_PROC_BROWSER_TEST_F(AgentSignInTest, NoLaterAndTheSitesLeftBehind) {
  UseMyProfile();
  AttachCard();
  Start();
  AgentSignIn& sign_in = service()->sign_in();
  // Put away: it waits, with no card.
  std::string ask = Field(Login(), "result.askId");
  sign_in.PutAway(ask);
  EXPECT_FALSE(sign_in.CurrentAsk());
  EXPECT_EQ(1u, sign_in.OpenAsks().size());
  EXPECT_EQ("waiting", Result(Get(ask)));
  sign_in.BringUp(ask);
  EXPECT_EQ(ask, Card().id);
  // The agent withdraws it.
  EXPECT_EQ("withdrawn", Result(Get(ask, 0, /*withdraw=*/true)));
  EXPECT_TRUE(sign_in.OpenAsks().empty());

  // The page goes to another site under an open question.
  ask = Field(Login(), "result.askId");
  Go(Https("/login", "other.com"));
  EXPECT_EQ("site_changed", Result(Get(ask)));
  EXPECT_TRUE(sign_in.OpenAsks().empty());

  // "Don't sign in" holds for the task and the site.
  Go(Https("/login"));
  ask = Field(Login(), "result.askId");
  sign_in.Decline(ask);
  EXPECT_EQ("declined", Result(Get(ask)));
  EXPECT_EQ("declined", Result(Login()));
  EXPECT_EQ("declined", Result(Ask("password", {{"Password", "password"}})));
  EXPECT_TRUE(sign_in.OpenAsks().empty());

  // Another task may still ask for the site, but only lights the dot.
  client_ = ConnectAs(std::string(32, 'b'));
  page_.clear();
  ASSERT_TRUE(CreateSpace(*client_, "Another"));
  Go(Https("/login"));
  ask = Field(Login(), "result.askId");
  ASSERT_EQ(1u, sign_in.OpenAsks().size());
  EXPECT_TRUE(sign_in.OpenAsks()[0]->later);
  EXPECT_FALSE(sign_in.CurrentAsk());
}

// Two refusals in ten minutes, whatever the site, and new questions wait; an
// answer ends that.
IN_PROC_BROWSER_TEST_F(AgentSignInTest, RefusedTwiceItOnlyLightsTheDot) {
  UseMyProfile();
  AttachCard();
  Start();
  AgentSignIn& sign_in = service()->sign_in();
  sign_in.Decline(Field(Login(), "result.askId"));
  Go(Https("/login", "other.com"));
  sign_in.Decline(Field(Login(), "result.askId"));
  Go(Https("/login", "login.site.com"));
  // Not one of the refused sites: "localhost" stands for a third.
  Go(Https("/login", "localhost"));
  Login();
  ASSERT_EQ(1u, sign_in.OpenAsks().size());
  EXPECT_TRUE(sign_in.OpenAsks()[0]->later);

  sign_in.BringUp(sign_in.OpenAsks()[0]->id);
  Answer(u"ada", kTyped16);
  Go(Https("/code1", "localhost"));
  Ask("code", {{"Code", "code"}});
  EXPECT_FALSE(Card().later);
}

IN_PROC_BROWSER_TEST_F(AgentSignInTest, TakeOverCancelsTheQuestion) {
  UseMyProfile();
  AttachCard();
  Start();
  const std::string ask = Field(Login(), "result.askId");
  Bar(*client_)->Takeover();
  WaitForPhase(*client_, agent_control::Phase::kPerson);
  // Asked after even while the person has the Space.
  EXPECT_EQ("cancelled", Result(Get(ask)));
  EXPECT_TRUE(service()->sign_in().OpenAsks().empty());
}

IN_PROC_BROWSER_TEST_F(AgentSignInTest, AReferenceEndsWithItsSession) {
  UseMyProfile();
  AttachCard();
  Start();
  Login();
  Answer(u"ada", kTyped16);
  SecretStore& store = service()->sign_in().store_for_testing();
  EXPECT_EQ(1u, store.size());

  // The session ends and the same program starts another.
  Leave(*client_);
  EXPECT_EQ(0u, store.size());
  client_ = ConnectAs(std::string(32, 'a'));
  page_.clear();
  ASSERT_TRUE(CreateSpace(*client_, "Another"));
  Go(Https("/login"));
  ASSERT_EQ("waiting", Result(Login()));
  EXPECT_EQ("", Value("Password"));
  Answer(u"ada", kTyped16);

  // Another program gets nothing of it.
  std::unique_ptr<Client> first = std::move(client_);
  client_ = ConnectAs(std::string(32, 'b'));
  page_.clear();
  ASSERT_TRUE(CreateSpace(*client_, "Stranger"));
  Go(Https("/login"));
  EXPECT_EQ("waiting", Result(Login()));

  // Stop ends this program's references at once, and no other's.
  Bar(*client_)->Stop();
  EXPECT_EQ("stopped_by_user", EndReason(*client_));
  EXPECT_EQ(1u, store.size());
  Bar(*first)->Stop();
  EXPECT_EQ("stopped_by_user", EndReason(*first));
  EXPECT_EQ(0u, store.size());
}

IN_PROC_BROWSER_TEST_F(AgentSignInTest, TheSwitchGoingOffEndsEverything) {
  UseMyProfile();
  AttachCard();
  Start();
  Login();
  Answer(u"ada", kTyped16);
  Go(Https("/login", "other.com"));
  Login();
  EXPECT_EQ(1u, service()->sign_in().OpenAsks().size());
  local_state()->SetBoolean(prefs::kCloudChromeLocalAgentEnabled, false);
  EXPECT_TRUE(base::test::RunUntil([&] {
    return service()->sign_in().store_for_testing().size() == 0 &&
           service()->sign_in().OpenAsks().empty();
  }));
}

IN_PROC_BROWSER_TEST_F(AgentSignInTest, AnEmptyProfileHasNothingSaved) {
  // The person's saved login is not an agent's in an empty profile.
  Save(u"ada", kSaved16);
  Start();
  NoCard();
  EXPECT_EQ("no_saved_login", Result(Login()));
  AttachCard();
  ASSERT_EQ("waiting", Result(Login()));
  EXPECT_TRUE(Card().empty_profile);
  EXPECT_FALSE(Card().no_saved_password);
  EXPECT_FALSE(Card().can_save);
  EXPECT_TRUE(Card().profile_name.empty());
  Answer(u"ada", kTyped16, /*save=*/true);
  ASSERT_EQ("filled", Result(Login()));
  EXPECT_EQ(kTyped, Value("Password"));
}

IN_PROC_BROWSER_TEST_F(AgentSignInTest, WhereTheSystemAsksWhoIsThere) {
  UseMyProfile();
  Save(u"ada", kSaved16);
  AttachCard();
  bool unlock = false;
  int asked = 0;
  service()->sign_in().SetAuthenticatorForTesting(base::BindLambdaForTesting(
      [&](content::WebContents*)
          -> std::unique_ptr<device_reauth::DeviceAuthenticator> {
        auto authenticator = std::make_unique<
            testing::NiceMock<device_reauth::MockDeviceAuthenticator>>();
        ON_CALL(*authenticator, AuthenticateWithMessage)
            .WillByDefault(
                [&](const std::u16string&,
                    base::OnceCallback<void(bool)> done) {
                  ++asked;
                  std::move(done).Run(unlock);
                });
        return authenticator;
      }));
  Start();
  const base::DictValue waiting = Login();
  ASSERT_EQ("waiting", Result(waiting)) << Text(waiting);
  const std::string ask = Field(waiting, "result.askId");
  EXPECT_EQ(SecretAsk::Kind::kUnlock, Card().kind);
  EXPECT_EQ(u"ada", Card().username);
  EXPECT_EQ("", Value("Password"));
  // The system said no: the question stays.
  service()->sign_in().Unlock(ask);
  EXPECT_EQ(1, asked);
  EXPECT_EQ("waiting", Result(Get(ask)));
  unlock = true;
  EXPECT_TRUE(base::test::RunUntil([&] {
    service()->sign_in().Unlock(ask);
    return !service()->sign_in().CurrentAsk();
  }));
  const base::DictValue given = Get(ask);
  EXPECT_EQ("given", Result(given));
  EXPECT_FALSE(given.FindStringByDottedPath("result.secretRef"));
  ASSERT_EQ("filled", Result(Login()));
  EXPECT_EQ(kSaved, Value("Password"));
}

IN_PROC_BROWSER_TEST_F(AgentSignInTest, SaysWhereTheFormSends) {
  UseMyProfile();
  Save(u"ada", u"made-up-shared-1", "other.com");
  AttachCard();
  Start("/abroad");
  ASSERT_EQ("not_secure", Result(Login("", "Password")));
  EXPECT_FALSE(service()->sign_in().CurrentAsk());
  Go(Https("/password"));
  ASSERT_EQ("waiting", Result(Login("", "Password")));
  // A password of another site, typed here.
  EXPECT_TRUE(base::test::RunUntil([&] {
    return !service()
                ->sign_in()
                .SavedElsewhere(Card().id, u"made-up-shared-1")
                .empty();
  }));
  EXPECT_EQ(u"other.com", service()->sign_in().SavedElsewhere(
                              Card().id, u"made-up-shared-1"));
  EXPECT_EQ(u"", service()->sign_in().SavedElsewhere(Card().id, u"nothing"));
}

// The password manager offers to save what a person submits, and nothing of
// what an agent's window does.
IN_PROC_BROWSER_TEST_F(AgentSignInTest, NoSaveBubbleInAnAgentsWindow) {
  UseMyProfile();
  AttachCard();
  Start();
  Login();
  Answer(u"ada", kTyped16);
  ASSERT_EQ("filled", Result(Login()));
  ASSERT_EQ("applied", Field(Click("Sign in"), "status"));
  ASSERT_TRUE(Committed(Https("/done")));
  Look();
  auto state = [](content::WebContents* contents) {
    return ManagePasswordsUIController::FromWebContents(contents)->GetState();
  };
  EXPECT_EQ(password_manager::ui::INACTIVE_STATE, state(AgentContents()));
  EXPECT_TRUE(Saved().empty());

  // The same form in the person's own tab.
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), GURL(Https("/login"))));
  content::WebContents* mine =
      browser()->GetTabStripModel()->GetActiveWebContents();
  ASSERT_TRUE(content::ExecJs(
      mine, "Username.value = 'ada'; Password.value = 'made-up-by-me'; "
            "document.querySelector('button').click()"));
  EXPECT_TRUE(base::test::RunUntil([&] {
    return state(mine) == password_manager::ui::PENDING_PASSWORD_STATE;
  }));
}

IN_PROC_BROWSER_TEST_F(AgentSignInTest, AFieldShownAsTextAndTooManyTries) {
  UseMyProfile();
  Save(u"ada", kSaved16);
  Start();
  ASSERT_TRUE(
      content::ExecJs(AgentContents(),
                      "document.getElementById('Password').type = 'text'"));
  EXPECT_EQ("shown_as_text", Result(Login()));
  EXPECT_EQ("", Value("Password"));
  // And nothing of the rest went in either.
  EXPECT_EQ("", Value("Username"));

  Go(Https("/login"));
  for (size_t i = 0; i < SecretStore::kMaxTries; ++i) {
    ASSERT_EQ("filled", Result(ApproveSaved())) << i;
  }
  EXPECT_EQ("too_many_tries", Result(ApproveSaved()));
}

// Only tries that were not seen to sign in count against the limit.
IN_PROC_BROWSER_TEST_F(AgentSignInTest, SignInsThatWorkedAreNotCounted) {
  UseMyProfile();
  Save(u"ada", kSaved16);
  Start();
  for (size_t i = 0; i < SecretStore::kMaxTries + 2; ++i) {
    SCOPED_TRACE(i);
    if (i) {
      Go(Https("/login"));
    }
    ASSERT_EQ("filled", Result(ApproveSaved()));
    ASSERT_EQ("applied", Field(Click("Sign in"), "status"));
    ASSERT_TRUE(Committed(Https("/done")));
    Look();
  }
}

// A password that brings the form back stays counted.
IN_PROC_BROWSER_TEST_F(AgentSignInTest, SignInsThatFailedAreCounted) {
  UseMyProfile();
  Save(u"ada", kSaved16);
  Start("/retry");
  for (size_t i = 0; i < SecretStore::kMaxTries; ++i) {
    SCOPED_TRACE(i);
    ASSERT_EQ("filled", Result(ApproveSaved()));
    ASSERT_EQ("applied", Field(Click("Sign in"), "status"));
    ASSERT_TRUE(Committed(Https("/retry")));
    Look();
  }
  EXPECT_EQ("too_many_tries", Result(ApproveSaved()));
}

// Closing the tab is not the page saying that the password was right, also
// where the close runs the page's handlers as a page's own close does.
IN_PROC_BROWSER_TEST_F(AgentSignInTest, ClosingTheTabForgetsNoTries) {
  UseMyProfile();
  Save(u"ada", kSaved16);
  Start("/retry-asks");
  auto open = [&] {
    page_ = Open(*client_, Https("/retry-asks"));
    ASSERT_TRUE(Committed(Https("/retry-asks")));
    Look();
  };
  for (size_t i = 0; i < SecretStore::kMaxTries; ++i) {
    SCOPED_TRACE(i);
    if (i) {
      open();
    }
    ASSERT_EQ("filled", Result(ApproveSaved()));
    ASSERT_EQ("applied", Field(Click("Sign in"), "status"));
    ASSERT_TRUE(Committed(Https("/retry-asks")));
    ASSERT_EQ("applied", Field(Run(*client_, "page.close", base::DictValue(),
                                   page_),
                               "status"));
    ASSERT_TRUE(base::test::RunUntil([&] {
      return AgentContents()->GetLastCommittedURL().spec() != Https("/retry-asks");
    }));
  }
  open();
  EXPECT_EQ("too_many_tries", Result(ApproveSaved()));
}

// The provider's page is a tab like any other: its saved login is used there,
// it closes itself, and a sign-in that worked is not counted as a try.
IN_PROC_BROWSER_TEST_F(AgentSignInTest, SignsInAtAProviderInAPopup) {
  UseMyProfile();
  Save(u"ada", kSaved16, "other.com");
  Start("/opener");
  const std::string opener = page_;
  for (size_t i = 0; i < SecretStore::kMaxTries + 1; ++i) {
    SCOPED_TRACE(i);
    const base::DictValue opened = Click("Sign in with Provider");
    const std::string popup = Field(opened, "result.opened.pageId");
    ASSERT_FALSE(popup.empty()) << Text(opened);
    page_ = popup;
    ASSERT_TRUE(Committed(Https("/provider", "other.com")));
    Look();
    const base::DictValue filled = ApproveSaved();
    ASSERT_EQ("filled", Result(filled)) << Text(filled);
    EXPECT_EQ("other.com", Field(filled, "result.savedFor"));
    Look();
    EXPECT_EQ(std::string::npos, Text(look_).find(kSaved)) << Text(look_);
    ASSERT_EQ("applied", Field(Click("Sign in"), "status"));
    // The pop-up closes itself once it is done.
    ASSERT_TRUE(base::test::RunUntil(
        [&] { return AgentWindow()->GetTabStripModel()->count() == 1; }));
    page_ = opener;
    EXPECT_TRUE(base::test::RunUntil([&] {
      return Eval("log.length == " + base::NumberToString(i + 1)).ExtractBool();
    }));
    Look();
  }
  EXPECT_EQ(1u, Saved("other.com").size());
}

// A password the page repeats is hidden in a dialog, in the list of what
// agents did and in a tab it opens, which is the agent's from its first load.
IN_PROC_BROWSER_TEST_F(AgentSignInTest, HidesAPasswordInDialogsTabsAndTheList) {
  UseMyProfile();
  Save(u"ada", kSaved16);
  service()->ClearActivity();
  Start("/repeat");
  ASSERT_EQ("filled", Result(ApproveSaved()));
  Look();
  auto answer = [&](const base::DictValue& receipt) {
    return Field(
        Act("page.dialog",
            base::DictValue()
                .Set("dialogId", Field(receipt, "result.dialog.dialogId"))
                .Set("action", "dismiss")),
        "status");
  };

  const base::DictValue told = Click("Repeat it");
  const std::string message = Field(told, "result.dialog.message");
  EXPECT_EQ(std::string::npos, message.find(kSaved)) << message;
  EXPECT_NE(std::string::npos, message.find("[hidden]")) << message;
  EXPECT_EQ(2000u, base::UTF8ToUTF16(message).size());
  EXPECT_EQ("applied", answer(told));
  Look();
  const base::DictValue asked = Click("Ask again");
  EXPECT_EQ("[hidden]", Field(asked, "result.dialog.defaultValue"))
      << Text(asked);
  EXPECT_EQ("applied", answer(asked));
  Look();
  // A button that is called by the password now.
  ASSERT_EQ("applied", Field(Click("Log in as [hidden]"), "status"));
  std::u16string did;
  for (const AgentActivity& line : service()->activity()) {
    base::StrAppend(&did, {line.what, u"\n"});
  }
  EXPECT_EQ(std::u16string::npos, did.find(kSaved16)) << did;
  EXPECT_NE(std::u16string::npos,
            did.find(u"filled in the password for \"\u2068ada\u2069\" (saved for "
                     u"site.com)"))
      << did;
  EXPECT_NE(std::u16string::npos,
            did.find(u"pressed \"\u2068Log in as [hidden]\u2069\""))
      << did;
  Look();

  const base::DictValue opened = Click("Open sent");
  const std::string tab = Field(opened, "result.opened.pageId");
  ASSERT_FALSE(tab.empty()) << Text(opened);
  const std::string sent = Https(base::StrCat({"/sent?Password=", kSaved}));
  ASSERT_TRUE(Committed(sent));
  page_ = tab;
  Look();
  EXPECT_EQ(std::string::npos, Text(look_).find(kSaved)) << Text(look_);
  EXPECT_EQ(std::string::npos, Text(ListedPage(*client_, tab)).find(kSaved));
  ui_test_utils::WaitForHistoryToLoad(HistoryServiceFactory::GetForProfile(
      browser()->GetProfile(), ServiceAccessType::EXPLICIT_ACCESS));
  EXPECT_TRUE(InHistory(Https("/repeat")));
  EXPECT_FALSE(InHistory(sent));
  EXPECT_FALSE(ShouldTrackURLForRestore(GURL(sent)));
}

// What a form sent with GET put into the address stays out of the records.
IN_PROC_BROWSER_TEST_F(AgentSignInTest, KeptOutOfHistoryAndSavedSessions) {
  UseMyProfile();
  Save(u"ada", kSaved16);
  Start("/get");
  ASSERT_EQ("filled", Result(ApproveSaved()));
  ASSERT_EQ("applied", Field(Click("Sign in"), "status"));
  const std::string sent =
      Https(base::StrCat({"/sent?Username=ada&Password=", kSaved}));
  ASSERT_TRUE(Committed(sent));
  ASSERT_TRUE(base::test::RunUntil([&] {
    return AgentContents()->GetTitle() ==
           base::StrCat({u"For ", kSaved16});
  }));
  Look();
  EXPECT_EQ(std::string::npos, Text(look_).find(kSaved)) << Text(look_);

  EXPECT_TRUE(SecretHideList::Get().KeptOutOfRecords(
      AgentContents(), GURL(sent), u""));
  EXPECT_TRUE(SecretHideList::Get().KeptOutOfRecords(
      AgentContents(), GURL(Https("/done")), AgentContents()->GetTitle()));
  EXPECT_FALSE(ShouldTrackURLForRestore(GURL(sent)));
  EXPECT_TRUE(ShouldTrackURLForRestore(GURL(Https("/done"))));
  ui_test_utils::WaitForHistoryToLoad(HistoryServiceFactory::GetForProfile(
      browser()->GetProfile(), ServiceAccessType::EXPLICIT_ACCESS));
  EXPECT_TRUE(InHistory(Https("/get")));
  EXPECT_FALSE(InHistory(sent));

  // Nobody else's tabs are touched: not by the same password in another
  // address, nor by what a page made up to look like one.
  SecretHideList::Get().Add(
      browser()->GetProfile()->GetPath().BaseName().AsUTF8Unsafe(),
      "site.com", "https://");
  const std::string mine = Https(base::StrCat({"/done?q=", kSaved}));
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), GURL(mine)));
  content::WebContents* tab =
      browser()->GetTabStripModel()->GetActiveWebContents();
  EXPECT_FALSE(
      SecretHideList::Get().KeptOutOfRecords(tab, GURL(mine), u""));
  EXPECT_TRUE(ShouldTrackURLForRestore(GURL(mine)));
  EXPECT_TRUE(ShouldTrackURLForRestore(GURL(Https("/login"))));
  EXPECT_TRUE(InHistory(mine));
  // Nor does the made-up value match the scheme of the agent's own pages.
  EXPECT_FALSE(SecretHideList::Get().KeptOutOfRecords(
      AgentContents(), GURL(Https("/login")), u""));
}

// The password must have gone in, and the tab it went from must show that the
// site took it.
IN_PROC_BROWSER_TEST_F(AgentSignInTest, SavesNothingThatWasNeverTried) {
  UseMyProfile();
  AttachCard();
  Start("/who");
  Login("Username", "");
  Answer(u"ada", kTyped16, /*save=*/true);
  ASSERT_EQ("filled", Result(Login("Username", "")));
  Look();
  ASSERT_EQ("applied", Field(Click("Sign in"), "status"));
  ASSERT_TRUE(Committed(Https("/spinner?Username=ada")));
  Look();
  EXPECT_TRUE(Saved().empty());

  // A wrong password brings the form back.
  Go(Https("/retry"));
  ASSERT_EQ("waiting", Result(Login()));
  Answer(u"ada", kTyped16, true);
  ASSERT_EQ("filled", Result(Login()));
  {
    // The same address again, so the navigation itself is waited for.
    content::TestNavigationObserver again(AgentContents());
    ASSERT_EQ("applied", Field(Click("Sign in"), "status"));
    again.Wait();
  }
  Look();
  EXPECT_TRUE(Saved().empty());
  // Another tab of the site says nothing about it.
  const std::string other = Open(*client_, Https("/done"));
  Snapshot(*client_, other);
  EXPECT_TRUE(Saved().empty());
  AgentWindow()->GetTabStripModel()->ActivateTabAt(0);

  // Sent, and taken.
  Go(Https("/login"));
  ASSERT_EQ("waiting", Result(Login()));
  Answer(u"ada", kTyped16, true);
  ASSERT_EQ("filled", Result(Login()));
  ASSERT_EQ("applied", Field(Click("Sign in"), "status"));
  ASSERT_TRUE(Committed(Https("/done")));
  Look();
  EXPECT_TRUE(base::test::RunUntil([&] { return Saved().size() == 1; }));
}

IN_PROC_BROWSER_TEST_F(AgentSignInTest, ARefusedPasswordIsNotFilledAgain) {
  UseMyProfile();
  Save(u"ada", kSaved16);
  AttachCard();
  Start();
  ASSERT_EQ("filled", Result(ApproveSaved()));
  EXPECT_NE(std::u16string::npos, Bar(*client_)->presentation().detail.find(
                                      u"filled in the password for"));
  Go(Https("/login"));
  const base::DictValue asked =
      Ask("password", {{"Password", "password"}},
          base::DictValue().Set("problem", "refused"));
  const std::string ask = Field(asked, "result.askId");
  // The bar no longer says it.
  EXPECT_EQ(std::u16string::npos, Bar(*client_)->presentation().detail.find(
                                      u"filled in the password for"));
  // While the question is open, put away or declined.
  Look();
  EXPECT_EQ("waiting", Result(Login()));
  service()->sign_in().PutAway(ask);
  EXPECT_EQ("waiting", Result(Login()));
  service()->sign_in().Decline(ask);
  EXPECT_EQ("declined", Result(Login()));
  EXPECT_EQ("", Value("Password"));

  // And in the next task: the card says why.
  Leave(*client_);
  client_ = ConnectAs(std::string(32, 'a'));
  ASSERT_TRUE(CreateSpace(*client_, "The next errand"));
  page_ = Open(*client_, Https("/login"));
  ASSERT_TRUE(base::test::RunUntil([&] {
    look_ = Snapshot(*client_, page_);
    return Text(look_).find("Password") != std::string::npos;
  }));
  ASSERT_EQ("waiting", Result(Login()));
  service()->sign_in().BringUp(service()->sign_in().OpenAsks()[0]->id);
  EXPECT_TRUE(Card().saved_failed);
  Answer(u"ada", kTyped16);
  const base::DictValue filled = Login();
  ASSERT_EQ("filled", Result(filled)) << Text(filled);
  EXPECT_EQ("typed", Field(filled, "result.source"));
}

IN_PROC_BROWSER_TEST_F(AgentSignInTest, ANewPasswordIsNotUsedToSignInUntilTaken) {
  UseMyProfile();
  Save(u"ada", kSaved16);
  AttachCard();
  Start("/renew");
  // The new one first.
  const base::DictValue asked =
      Ask("password", {{"New", "password"}, {"Again", "password"}});
  ASSERT_EQ("waiting", Result(asked)) << Text(asked);
  Answer(u"", u"made-up-new-5");
  const std::string ref =
      Field(Get(Field(asked, "result.askId")), "result.secretRef");
  ASSERT_EQ("filled", Result(ApproveSaved("", "Old")));
  EXPECT_EQ(kSaved, Value("Old"));
  ASSERT_EQ("filled", Result(Fill(ref, {{"New", "password"},
                                        {"Again", "password"}})));
  // The site has not taken it yet, and the form is still there.
  Look();
  Go(Https("/login"));
  ASSERT_EQ("filled", Result(ApproveSaved()));
  EXPECT_EQ(kSaved, Value("Password"));

  Go(Https("/renew"));
  ASSERT_EQ("filled", Result(ApproveSaved("", "Old")));
  ASSERT_EQ("secret_gone", Result(Fill(ref, {{"New", "password"},
                                             {"Again", "password"}})));
  EXPECT_EQ("", Value("New"));
}

IN_PROC_BROWSER_TEST_F(AgentSignInTest, ARefusedNewPasswordSaysNothingOfTheOld) {
  UseMyProfile();
  Save(u"ada", kSaved16);
  AttachCard();
  Start();
  ASSERT_EQ("filled", Result(ApproveSaved()));
  Go(Https("/renew"));
  const base::DictValue asked =
      Ask("password", {{"New", "password"}, {"Again", "password"}},
          base::DictValue().Set("problem", "refused"));
  ASSERT_EQ("waiting", Result(asked)) << Text(asked);
  ASSERT_EQ("withdrawn", Result(Get(Field(asked, "result.askId"), 0,
                                    /*withdraw=*/true)));

  // With the saved one deleted, the card says only that there is none.
  auto store = ProfilePasswordStoreFactory::GetForProfile(
      browser()->GetProfile(), ServiceAccessType::EXPLICIT_ACCESS);
  base::RunLoop loop;
  store->RemoveLoginsCreatedBetween(
      FROM_HERE, base::Time(), base::Time::Max(),
      base::IgnoreArgs<bool>(loop.QuitClosure()));
  loop.Run();
  Go(Https("/login"));
  ASSERT_EQ("waiting", Result(Login()));
  EXPECT_FALSE(Card().refused);
  EXPECT_FALSE(Card().saved_failed);
  EXPECT_TRUE(Card().no_saved_password);
}

IN_PROC_BROWSER_TEST_F(AgentSignInTest, TheAccountTheUserNamed) {
  UseMyProfile();
  Save(u"anna", kSaved16);
  AttachCard();
  Start();
  auto named = [&](const std::string& username) {
    return Act("login.fill", base::DictValue()
                                 .Set("usernameRef", Ref("Username"))
                                 .Set("passwordRef", Ref("Password"))
                                 .Set("username", username));
  };
  ASSERT_EQ("waiting", Result(named("bob")));
  EXPECT_EQ(u"bob", Card().username);
  EXPECT_FALSE(Card().refused);
  EXPECT_FALSE(Card().saved_failed);
  EXPECT_EQ("", Value("Password"));
  Answer(u"bob", kTyped16);
  ASSERT_EQ("filled", Result(named("Bob")));
  EXPECT_EQ(kTyped, Value("Password"));
  ASSERT_EQ("waiting", Result(named("anna")));
  service()->sign_in().Unlock(Card().id);
  ASSERT_EQ("filled", Result(named("anna")));
  EXPECT_EQ(kSaved, Value("Password"));
}

IN_PROC_BROWSER_TEST_F(AgentSignInTest, ACustomerNumberIsAUsername) {
  UseMyProfile();
  Save(u"4711", kSaved16);
  Start("/number");
  const base::DictValue filled = ApproveSaved();
  ASSERT_EQ("filled", Result(filled)) << Text(filled);
  EXPECT_EQ("4711", Value("Username"));
}

IN_PROC_BROWSER_TEST_F(AgentSignInTest, OneQuestionForASiteAndACodeForOnePage) {
  UseMyProfile();
  AttachCard();
  Start("/code1");
  const std::string first =
      Field(Ask("code", {{"Code", "code"}}), "result.askId");
  // Reloaded, as after "Send a new code": that question is over.
  Go(Https("/code1"));
  EXPECT_EQ("withdrawn", Result(Get(first)));
  EXPECT_TRUE(service()->sign_in().OpenAsks().empty());
  const std::string second =
      Field(Ask("code", {{"Code", "code"}}), "result.askId");
  ASSERT_EQ(1u, service()->sign_in().OpenAsks().size());

  // Another question for the site takes its place.
  Go(Https("/login"));
  const std::string password = Field(Login(), "result.askId");
  EXPECT_EQ("withdrawn", Result(Get(second)));
  ASSERT_EQ(1u, service()->sign_in().OpenAsks().size());
  // A new document must ask again.
  Go(Https("/login"));
  const std::string next = Field(Login(), "result.askId");
  EXPECT_NE(password, next);
  // Put away: the next for this site only lights the dot.
  service()->sign_in().PutAway(next);
  Go(Https("/code1"));
  Ask("code", {{"Code", "code"}});
  ASSERT_EQ(1u, service()->sign_in().OpenAsks().size());
  EXPECT_FALSE(service()->sign_in().CurrentAsk());
}

IN_PROC_BROWSER_TEST_F(AgentSignInTest, AGroupedLoginAsksWhoIsThereToo) {
  UseMyProfile();
  AttachCard();
  bool unlock = false;
  int asked = 0;
  service()->sign_in().SetAuthenticatorForTesting(base::BindLambdaForTesting(
      [&](content::WebContents*)
          -> std::unique_ptr<device_reauth::DeviceAuthenticator> {
        auto authenticator = std::make_unique<
            testing::NiceMock<device_reauth::MockDeviceAuthenticator>>();
        ON_CALL(*authenticator, AuthenticateWithMessage)
            .WillByDefault(
                [&](const std::u16string&,
                    base::OnceCallback<void(bool)> done) {
                  ++asked;
                  std::move(done).Run(unlock);
                });
        return authenticator;
      }));
  Start();
  const std::string ask = Field(Login(), "result.askId");
  service()->sign_in().AddOtherLoginForTesting(ask, "other", u"bob",
                                               u"made-up-other-3");
  service()->sign_in().UseOtherLogin(ask, "other");
  EXPECT_EQ(1, asked);
  EXPECT_EQ("waiting", Result(Get(ask)));
  unlock = true;
  service()->sign_in().UseOtherLogin(ask, "other");
  EXPECT_EQ(2, asked);
  EXPECT_EQ("given", Result(Get(ask)));
}

// The page may answer after the agent has finished.
IN_PROC_BROWSER_TEST_F(AgentSignInTest, NoSaveOfferAfterTheAgentFinished) {
  UseMyProfile();
  AttachCard();
  Start();
  // The person has looked at the agent's Space and gone back.
  BrowserWindowInterface* agent = AgentWindow();
  content::WebContents* contents = AgentContents();
  switcher()->SwitchTo(agent);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return switcher()->visible_space() == agent; }));
  switcher()->SwitchTo(browser());
  Login();
  Answer(u"ada", kTyped16);
  ASSERT_EQ("filled", Result(Login()));
  Leave(*client_);
  auto state = [&] {
    return ManagePasswordsUIController::FromWebContents(contents)->GetState();
  };
  auto submit = [&](const std::string& password) {
    content::TestNavigationObserver done(contents);
    ASSERT_TRUE(content::ExecJs(
        contents, "Username.value = 'ada'; " + password +
                      "document.querySelector('button').click()"));
    done.Wait();
    // The password manager judges it after the next page.
    base::RunLoop loop;
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, loop.QuitClosure(), base::Seconds(1));
    loop.Run();
  };
  submit("");
  EXPECT_EQ(password_manager::ui::INACTIVE_STATE, state());

  // Once the person uses the page, it is theirs.
  switcher()->SwitchTo(agent);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return switcher()->visible_space() == agent; }));
  ASSERT_TRUE(content::NavigateToURL(contents, GURL(Https("/login"))));
  EXPECT_TRUE(SecretHideList::IsLeftByAgent(contents));
  content::SimulateEndOfPaintHoldingOnPrimaryMainFrame(contents);
  content::WaitForHitTestData(contents->GetPrimaryMainFrame());
  ASSERT_TRUE(base::test::RunUntil([&] {
    content::SimulateMouseClick(contents, 0,
                                blink::WebMouseEvent::Button::kLeft);
    return !SecretHideList::IsLeftByAgent(contents);
  }));
  submit("Password.value = 'made-up-by-me'; ");
  EXPECT_TRUE(base::test::RunUntil(
      [&] { return state() == password_manager::ui::PENDING_PASSWORD_STATE; }));
}

// A password the person typed inside a shadow tree, before handing back.
IN_PROC_BROWSER_TEST_F(AgentSignInTest, HidesWhatWasTypedInAShadowTree) {
  UseMyProfile();
  Start("/shadow");
  Bar(*client_)->Takeover();
  WaitForPhase(*client_, agent_control::Phase::kPerson);
  ASSERT_TRUE(content::ExecJs(AgentContents(),
                              "field.value = 'made-up-in-shadow'; "
                              "document.body.append(field.value)"));
  Bar(*client_)->HandBack();
  WaitForPhase(*client_, agent_control::Phase::kHandedBack);
  RefreshEpoch(*client_);
  Look();
  EXPECT_EQ(std::string::npos, Text(look_).find("made-up-in-shadow"))
      << Text(look_);
}

// ------------------------------------------------------------ the secure card

constexpr char kLongHost[] =
    "accounts.a-very-long-name-that-goes-on-and-on-to-be-wrapped."
    "and-another-long-label-after-it.site.com";
// Cyrillic letters that read like a Latin name.
constexpr char kLookAlikeHost[] = "xn--e1awd7f.com";

class AgentSecretCardTest : public AgentSignInTest {
 protected:
  // The pictures are read back, so drawing must happen.
  void SetUp() override {
    EnablePixelOutput();
    AgentSignInTest::SetUp();
  }

  BrowserView* ViewOf(BrowserWindowInterface* window) {
    return BrowserView::GetBrowserViewForBrowser(window);
  }
  BrowserView* view() { return ViewOf(browser()); }
  views::AgentNoticeController* Notices(BrowserWindowInterface* window) {
    return ViewOf(window)->agent_notices_for_testing();
  }
  views::AgentNoticeController* notices() { return Notices(browser()); }
  views::AgentSecretCardView* card() {
    return notices()->secret_card_for_testing();
  }
  ::views::View* spaces_button() { return view()->toolbar()->spaces_button(); }
  bool DotShown() {
    ::views::View* dot = notices()->dot_for_testing();
    return dot && dot->GetVisible();
  }
  ::views::View* Focused() {
    return view()->GetFocusManager()->GetFocusedView();
  }
  content::WebContents* Mine() {
    return browser()->GetTabStripModel()->GetActiveWebContents();
  }

  bool CardShown() {
    return base::test::RunUntil([&] { return card() && card()->height() > 0; });
  }
  bool CardGone() {
    return base::test::RunUntil([&] { return card() == nullptr; });
  }

  std::u16string Words() {
    std::u16string all;
    for (const std::u16string& text : card()->TextsForTesting()) {
      all += text + u"\n";
    }
    return all;
  }
  bool Says(std::u16string_view text) {
    return Words().find(text) != std::u16string::npos;
  }

  static void Type(::views::Textfield* field, const std::u16string& text) {
    field->SetText(std::u16string());
    field->InsertText(
        text, ui::TextInputClient::InsertTextCursorBehavior::kMoveCursorAfterText);
  }
  // A press some time after the card appeared.
  void Press(::views::Button* button) {
    card()->protector_for_testing().ResetForTesting();
    Click(button);
  }
  static void Click(::views::Button* button) {
    ::views::test::ButtonTestApi(button).NotifyClick(
        ui::MouseEvent(ui::EventType::kMousePressed, gfx::Point(), gfx::Point(),
                       ui::EventTimeForNow(), ui::EF_LEFT_MOUSE_BUTTON,
                       ui::EF_LEFT_MOUSE_BUTTON));
  }
  using AgentSignInTest::Click;
  // A key as the system sends it, to whatever has the focus.
  void Key(ui::KeyboardCode code) {
    ui::test::EventGenerator generator(
        browser()->GetWindow()->GetNativeWindow()->GetRootWindow());
    generator.PressAndReleaseKey(code);
    // A page with the focus sees the key first, and only then the browser.
    Settle(base::Milliseconds(100));
  }

  // The card is inside the window, joined to the Spaces button over the
  // toolbar, where no page draws.
  void ExpectCardInPlace() {
    const gfx::Rect window = view()->GetBoundsInScreen();
    const gfx::Rect bounds = card()->GetBoundsInScreen();
    const gfx::Rect button = spaces_button()->GetBoundsInScreen();
    EXPECT_TRUE(window.Contains(bounds)) << bounds.ToString();
    EXPECT_LE(bounds.y(), button.bottom());
    EXPECT_LT(bounds.y(), view()->toolbar()->GetBoundsInScreen().bottom());
    EXPECT_LE(bounds.x(), button.CenterPoint().x());
    EXPECT_GE(bounds.right(), button.CenterPoint().x());
  }

  // No word of the card is cut short: the site name above all.
  static void ExpectNothingCut(::views::View* parent) {
    parent->GetWidget()->LayoutRootViewIfNecessary();
    for (::views::View* child : parent->children()) {
      if (auto* label = ::views::AsViewClass<::views::Label>(child);
          label && label->GetMultiLine() && label->IsDrawn()) {
        EXPECT_FALSE(label->IsDisplayTextTruncated()) << label->GetText();
        EXPECT_GE(label->height(), label->GetHeightForWidth(label->width()))
            << label->GetText();
      }
      ExpectNothingCut(child);
    }
  }

  // With CARD_SHOTS naming a folder, the window is kept there as a picture.
  void Picture(const std::string& name) {
    auto directory = base::Environment::Create()->GetVar("CARD_SHOTS");
    if (!directory) {
      return;
    }
    for (bool dark : {false, true}) {
      ThemeServiceFactory::GetForProfile(browser()->GetProfile())
          ->SetBrowserColorScheme(
              dark ? ThemeService::BrowserColorScheme::kDark
                   : ThemeService::BrowserColorScheme::kLight);
      Settle(base::Milliseconds(700));
      base::test::TestFuture<gfx::Image> image;
      ui::GrabWindowSnapshot(browser()->GetWindow()->GetNativeWindow(),
                             gfx::Rect(view()->size()), image.GetCallback());
      const gfx::Image got = image.Take();
      ASSERT_FALSE(got.IsEmpty());
      const auto png = got.As1xPNGBytes();
      base::ScopedAllowBlockingForTesting allow;
      EXPECT_TRUE(base::WriteFile(
          base::FilePath::FromUTF8Unsafe(*directory)
              .AppendASCII(name + (dark ? "-dark.png" : "-light.png")),
          *png));
    }
    ThemeServiceFactory::GetForProfile(browser()->GetProfile())
        ->SetBrowserColorScheme(ThemeService::BrowserColorScheme::kLight);
  }
  static void Settle(base::TimeDelta time) {
    base::RunLoop loop;
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, loop.QuitClosure(), time);
    loop.Run();
  }

  // Waits for the question the command opened to be on the card.
  std::string Asked(const base::DictValue& receipt) {
    EXPECT_EQ("waiting", Result(receipt)) << Text(receipt);
    EXPECT_TRUE(CardShown());
    return Field(receipt, "result.askId");
  }
};

IN_PROC_BROWSER_TEST_F(AgentSecretCardTest, SignsInWithWhatIsTypedOnIt) {
  UseMyProfile();
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), GURL(Https("/done"))));
  Start();
  Mine()->Focus();
  ::views::View* before = Focused();
  const std::string ask =
      Asked(Act("login.fill", base::DictValue()
                                  .Set("usernameRef", Ref("Username"))
                                  .Set("passwordRef", Ref("Password"))
                                  .Set("reason", "Needed to see bookings")));
  // In the person's window, not the agent's, and without the keyboard.
  EXPECT_FALSE(Notices(AgentWindow())->secret_card_for_testing());
  EXPECT_EQ(browser(), switcher()->visible_space());
  EXPECT_FALSE(AgentWindow()->GetWindow()->IsVisible());
  EXPECT_EQ(before, Focused());
  EXPECT_FALSE(card()->secret_field_for_testing()->IsFocusable());
  EXPECT_FALSE(card()->fill_button_for_testing()->IsFocusable());
  ExpectCardInPlace();
  // Lit while the card hangs from it.
  EXPECT_TRUE(view()->toolbar()->spaces_button()->GetBackground());
  ExpectNothingCut(card());
  EXPECT_TRUE(Says(u"Password for site.com:")) << Words();
  EXPECT_TRUE(Says(u"For the agent's task \""));
  EXPECT_TRUE(Says(u"No saved password for this site in "));
  EXPECT_TRUE(Says(u"The agent says: \"Needed to see bookings\""));
  EXPECT_TRUE(Says(u"Email or username"));
  EXPECT_TRUE(Says(u"Save in Password Manager"));
  EXPECT_TRUE(Says(u"One use on this page of site.com:"));
  EXPECT_TRUE(Says(u"Not expecting this? Choose Don't sign in."));
  EXPECT_FALSE(Says(u"waiting"));
  EXPECT_FALSE(card()->save_tick_for_testing()->GetChecked());
  EXPECT_EQ(ui::TEXT_INPUT_TYPE_PASSWORD,
            card()->secret_field_for_testing()->GetTextInputType());
  Press(card()->show_button_for_testing());
  EXPECT_EQ(ui::TEXT_INPUT_TYPE_TEXT,
            card()->secret_field_for_testing()->GetTextInputType());
  Press(card()->show_button_for_testing());
  ASSERT_EQ(1u, notices()->announcements_for_testing().size());
  EXPECT_NE(std::u16string::npos,
            notices()->announcements_for_testing()[0].find(
                u". Press F6 to type it."));
  EXPECT_TRUE(base::test::RunUntil(
      [&] { return Says(u"You have not visited this site before today"); }));
  Picture("card-login");

  // Nothing to fill in yet, and a press right as it appeared does nothing.
  EXPECT_FALSE(card()->fill_button_for_testing()->GetEnabled());
  Type(card()->username_field_for_testing(), u"ada");
  Type(card()->secret_field_for_testing(), kTyped16);
  card()->protector_for_testing().VisibilityChanged(true);
  Click(card()->fill_button_for_testing());
  Click(card()->decline_button_for_testing());
  EXPECT_EQ("waiting", Result(Get(ask)));

  Press(card()->fill_button_for_testing());
  ASSERT_TRUE(CardGone());
  EXPECT_FALSE(view()->toolbar()->spaces_button()->GetBackground());
  const base::DictValue given = Get(ask);
  ASSERT_EQ("given", Result(given)) << Text(given);
  EXPECT_EQ("ada", Field(given, "result.username"));
  EXPECT_EQ(std::string::npos, Text(given).find(kTyped));
  EXPECT_FALSE(DotShown());
  ASSERT_EQ("filled", Result(Login()));
  EXPECT_EQ(kTyped, Value("Password"));
  Look();
  EXPECT_EQ(std::string::npos, Text(look_).find(kTyped)) << Text(look_);
  EXPECT_TRUE(Saved().empty());
  EXPECT_NE(std::u16string::npos,
            Bar(*client_)->presentation().detail.find(u"filled in the password for \u2068"))
      << Bar(*client_)->presentation().detail;
  EXPECT_NE(std::u16string::npos,
            Bar(*client_)->presentation().detail.find(u" as ada"));
}

IN_PROC_BROWSER_TEST_F(AgentSecretCardTest, TakesTheKeyboardOnlyWhenAsked) {
  UseMyProfile();
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), GURL(Https("/login"))));
  Start();
  Mine()->Focus();
  const std::string ask = Asked(Login());
  // Tab from the page and the toolbar goes round without coming to it.
  for (int i = 0; i < 40; ++i) {
    Key(ui::VKEY_TAB);
    ASSERT_FALSE(Focused() && card()->Contains(Focused())) << i;
  }
  // The first F6 does, as the announcement says: the next one along would be
  // the address bar, which sends what is typed to a search engine.
  Mine()->Focus();
  Key(ui::VKEY_F6);
  ASSERT_EQ(card()->username_field_for_testing(), Focused());
  Key(ui::VKEY_F6);
  EXPECT_FALSE(Focused() && card()->Contains(Focused()));
  Mine()->Focus();
  Key(ui::VKEY_F6);
  ASSERT_EQ(card()->username_field_for_testing(), Focused())
      << (Focused() ? Focused()->GetClassName() : "none") << " "
      << (Focused() ? Focused()->GetViewAccessibility().GetCachedName()
                    : u"");
  card()->protector_for_testing().ResetForTesting();
  Key(ui::VKEY_A);
  EXPECT_EQ(u"a", card()->username_field_for_testing()->GetText());
  // Enter goes on to the password; Tab stays inside the card.
  Key(ui::VKEY_RETURN);
  EXPECT_EQ(card()->secret_field_for_testing(), Focused());
  Key(ui::VKEY_B);
  EXPECT_EQ(u"b", card()->secret_field_for_testing()->GetText());
  Key(ui::VKEY_TAB);
  EXPECT_TRUE(Focused() && card()->Contains(Focused()));

  // Escape: later. A dot, and no card.
  Key(ui::VKEY_ESCAPE);
  ASSERT_TRUE(CardGone());
  EXPECT_TRUE(DotShown());
  EXPECT_EQ(u"Spaces, 1 agent needs you",
            spaces_button()->GetViewAccessibility().GetCachedName());
  EXPECT_EQ("waiting", Result(Get(ask)));
  Picture("dot");

  // The overview says it and brings the card back.
  view()->ToggleSpacesOverview();
  views::SpaceOverviewView* overview = view()->spaces_overview_for_testing();
  ASSERT_TRUE(overview);
  ASSERT_TRUE(base::test::RunUntil([&] { return !overview->is_animating_for_testing(); }));
  size_t tile = 0;
  while (tile < 4 && !overview->tile_type_it_for_testing(tile)) {
    ++tile;
  }
  ASSERT_TRUE(overview->tile_type_it_for_testing(tile));
  EXPECT_NE(std::u16string::npos,
            overview->tile_question_for_testing(tile).find(
                u"Needs a password for \u2068site.com"));
  Picture("overview");
  Click(overview->tile_type_it_for_testing(tile));
  ASSERT_TRUE(CardShown());
  // Dropped when it was put away.
  EXPECT_EQ(u"", card()->secret_field_for_testing()->GetText());
  EXPECT_FALSE(DotShown());

  // The x.
  Press(card()->close_button_for_testing());
  ASSERT_TRUE(CardGone());
  EXPECT_TRUE(DotShown());
  EXPECT_EQ(1u, service()->sign_in().OpenAsks().size());
}

// The agent or a page chooses when a card goes; the rest of a half typed
// password must reach no page.
IN_PROC_BROWSER_TEST_F(AgentSecretCardTest, KeysReachNoPageWhenTheCardGoes) {
  UseMyProfile();
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), GURL(Https("/done"))));
  ASSERT_TRUE(content::ExecJs(
      Mine(), "window.keys = ''; addEventListener('keydown', "
              "e => keys += e.key + ' ')"));
  auto keys = [&] { return content::EvalJs(Mine(), "keys").ExtractString(); };
  Start();
  auto typing = [&] {
    Mine()->Focus();
    const std::string ask = Asked(Login());
    EXPECT_TRUE(card()->SetPaneFocusAndFocusDefault());
    card()->protector_for_testing().ResetForTesting();
    Key(ui::VKEY_A);
    EXPECT_EQ(u"a", card()->username_field_for_testing()->GetText());
    return ask;
  };
  auto ended = [&]() -> ::views::View* {
    return notices()->secret_ended_for_testing();
  };
  auto swallowed = [&] {
    ASSERT_TRUE(base::test::RunUntil([&] { return ended() != nullptr; }));
    EXPECT_FALSE(card());
    EXPECT_EQ(ended(), Focused());
    for (ui::KeyboardCode code : {ui::VKEY_B, ui::VKEY_TAB, ui::VKEY_SPACE,
                                  ui::VKEY_RETURN}) {
      Key(code);
    }
    EXPECT_EQ("", keys());
    EXPECT_EQ(ended(), Focused());
    Key(ui::VKEY_ESCAPE);
    ASSERT_TRUE(base::test::RunUntil([&] { return ended() == nullptr; }));
    EXPECT_EQ("", keys());
  };

  // The person's page cannot take the screen, and with it the card, while
  // they type: a page without the focus gets no full screen.
  ASSERT_TRUE(content::ExecJs(
      Mine(), "setTimeout(() => document.body.requestFullscreen().catch("
              "e => window.why = e.message), 1000)"));
  std::string ask = typing();
  EXPECT_TRUE(base::test::RunUntil([&] {
    return content::EvalJs(Mine(), "window.why || ''") == "not granted";
  }));
  ASSERT_TRUE(card());
  EXPECT_TRUE(card()->Contains(Focused()));
  Get(ask, 0, /*withdraw=*/true);
  swallowed();
  typing();
  Get(Field(Login(), "result.askId"), 0, /*withdraw=*/true);
  ASSERT_TRUE(base::test::RunUntil([&] { return ended() != nullptr; }));
  Picture("no-longer-needed");
  swallowed();

  // Its page goes to another site.
  typing();
  Go(Https("/login", "other.com"));
  swallowed();

  // The person fills it in: the keyboard goes back to their page.
  typing();
  EXPECT_FALSE(card()->fill_button_for_testing()->GetEnabled());
  Type(card()->username_field_for_testing(), u"");
  Type(card()->secret_field_for_testing(), kTyped16);
  // A login is both.
  EXPECT_FALSE(card()->fill_button_for_testing()->GetEnabled());
  Type(card()->username_field_for_testing(), u"ada");
  ASSERT_EQ("", keys());
  Press(card()->fill_button_for_testing());
  ASSERT_TRUE(CardGone());
  EXPECT_FALSE(ended());
  Key(ui::VKEY_C);
  EXPECT_EQ("c ", keys());
  ASSERT_TRUE(content::ExecJs(Mine(), "keys = ''"));

  // The agent's session ends.
  Go(Https("/login", "xn--e1awd7f.com"));
  typing();
  Leave(*client_);
  swallowed();
}

IN_PROC_BROWSER_TEST_F(AgentSecretCardTest, SeveralAtOnce) {
  UseMyProfile();
  AttachCard();
  Start();
  const std::string first = Asked(Login());
  Type(card()->secret_field_for_testing(), u"made-up-half");
  auto other = ConnectAs(std::string(32, 'b'));
  ASSERT_TRUE(CreateSpace(*other, "Another errand"));
  std::unique_ptr<Client> mine = std::exchange(client_, std::move(other));
  const std::string page = std::exchange(page_, std::string());
  // Not Go(): it watches the first agent's window.
  page_ = Open(*client_, Https("/login", "other.com"));
  ASSERT_TRUE(base::test::RunUntil([&] {
    look_ = Snapshot(*client_, page_);
    return Text(look_).find("Password") != std::string::npos;
  }));
  const std::string second = Field(Login(), "result.askId");
  ASSERT_FALSE(second.empty());
  ASSERT_TRUE(base::test::RunUntil([&] { return Says(u"1 more waiting"); }));
  // The oldest stays, with what was typed.
  EXPECT_EQ(first, card()->ask_id());
  EXPECT_EQ(u"made-up-half", card()->secret_field_for_testing()->GetText());
  Picture("two-requests");
  Press(card()->more_button_for_testing());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return card() && card()->ask_id() == second; }));
  EXPECT_EQ(u"", card()->secret_field_for_testing()->GetText());
  EXPECT_TRUE(Says(u"Password for other.com:")) << Words();
  Press(card()->more_button_for_testing());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return card() && card()->ask_id() == first; }));

  // "Don't sign in" for the first: the second takes its place.
  Press(card()->decline_button_for_testing());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return card() && card()->ask_id() == second; }));
  EXPECT_FALSE(Says(u"more waiting"));
  std::swap(client_, mine);
  EXPECT_EQ("declined", Result(Run(*client_, "secret.get",
                                   base::DictValue().Set("askId", first))));
}

IN_PROC_BROWSER_TEST_F(AgentSecretCardTest, GoesWithTheWindowAndFullScreen) {
  UseMyProfile();
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), GURL(Https("/done"))));
  Start();
  const std::string ask = Asked(Login());

  // A page that fills the screen could draw a card of its own: nothing then.
  ASSERT_TRUE(content::ExecJs(Mine(), "document.body.requestFullscreen()"));
  ui_test_utils::FullscreenWaiter(browser(), {.tab_fullscreen = true}).Wait();
  ASSERT_TRUE(CardGone());
  EXPECT_FALSE(notices()->secret_notice_for_testing());
  ASSERT_TRUE(content::ExecJs(Mine(), "document.exitFullscreen()"));
  ui_test_utils::FullscreenWaiter(browser(), {.tab_fullscreen = false}).Wait();
  ASSERT_TRUE(CardShown());

  // The person's own full screen: words, and no field.
  Type(card()->secret_field_for_testing(), u"made-up-half");
  ui_test_utils::ToggleFullscreenModeAndWait(browser());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return !card() && notices()->secret_notice_for_testing(); }));
  Picture("full-screen");
  ui_test_utils::ToggleFullscreenModeAndWait(browser());
  ASSERT_TRUE(CardShown());
  EXPECT_FALSE(notices()->secret_notice_for_testing());
  EXPECT_EQ(u"", card()->secret_field_for_testing()->GetText());

  // The overview hides it and keeps what was typed.
  Type(card()->secret_field_for_testing(), u"made-up-half");
  view()->ToggleSpacesOverview();
  ASSERT_TRUE(CardGone());
  view()->ToggleSpacesOverview();
  ASSERT_TRUE(CardShown());
  EXPECT_EQ(u"made-up-half", card()->secret_field_for_testing()->GetText());

  // Also in the agent's own Space; going there drops the text.
  BrowserWindowInterface* agent = AgentWindow();
  switcher()->SwitchTo(agent);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return Notices(agent)->secret_card_for_testing() && !card();
  }));
  EXPECT_EQ(ask, Notices(agent)->secret_card_for_testing()->ask_id());
  EXPECT_EQ(u"", Notices(agent)
                     ->secret_card_for_testing()
                     ->secret_field_for_testing()
                     ->GetText());
  switcher()->SwitchTo(browser());
  ASSERT_TRUE(CardShown());
  EXPECT_FALSE(Notices(agent)->secret_card_for_testing());

  // The page leaves the site while something is typed: the card goes.
  Type(card()->secret_field_for_testing(), u"made-up-half");
  Go(Https("/login", "other.com"));
  ASSERT_TRUE(CardGone());
  EXPECT_EQ("site_changed", Result(Get(ask)));
}

IN_PROC_BROWSER_TEST_F(AgentSecretCardTest, NarrowLongAndLookAlikeNames) {
  UseMyProfile();
  AttachCard();
  Start("/login", kLongHost);
  std::string ask = Asked(Login());
  EXPECT_TRUE(Says(base::ASCIIToUTF16(std::string(kLongHost) + ":")))
      << Words();
  EXPECT_TRUE(Says(u"One use on this page of "));
  ExpectCardInPlace();
  ExpectNothingCut(card());
  Picture("long-name");

  gfx::Rect bounds = browser()->GetWindow()->GetBounds();
  // As small as the window goes.
  bounds.set_width(500);
  bounds.set_height(420);
  browser()->GetWindow()->SetBounds(bounds);
  EXPECT_TRUE(base::test::RunUntil([&] { return view()->width() <= 700; }))
      << view()->width();
  Settle(base::Milliseconds(300));
  ASSERT_TRUE(CardShown());
  ExpectCardInPlace();
  ExpectNothingCut(card());
  Picture("narrow");

  // Both buttons are always in sight.
  EXPECT_TRUE(card()->GetBoundsInScreen().Contains(
      card()->fill_button_for_testing()->GetBoundsInScreen()));
  EXPECT_TRUE(card()->GetBoundsInScreen().Contains(
      card()->decline_button_for_testing()->GetBoundsInScreen()));

  Press(card()->decline_button_for_testing());
  ASSERT_TRUE(CardGone());
  Go(Https("/login", kLookAlikeHost));
  Login();
  service()->sign_in().BringUp(service()->sign_in().OpenAsks()[0]->id);
  ASSERT_TRUE(CardShown());
  // Its safe form, which cannot be taken for the Latin name.
  EXPECT_TRUE(Says(u"Password for xn--e1awd7f.com:")) << Words();
}

IN_PROC_BROWSER_TEST_F(AgentSecretCardTest, FactsAndTheSaveTick) {
  UseMyProfile();
  Save(u"bob", u"made-up-shared-1", "other.com");
  Start("/password");
  std::string ask = Asked(Login("", "Password"));
  EXPECT_FALSE(Says(u"This is your saved password"));
  ASSERT_TRUE(base::test::RunUntil([&] {
    Type(card()->secret_field_for_testing(), u"made-up-shared-1");
    return Says(u"This is your saved password for ");
  }));
  Picture("reused-password");
  Press(card()->save_tick_for_testing());
  EXPECT_TRUE(card()->save_tick_for_testing()->GetChecked());
  EXPECT_TRUE(Says(u"The agent must ask again next time."));
  EXPECT_FALSE(Says(u"until this agent is finished"));
  Type(card()->secret_field_for_testing(), kTyped16);
  EXPECT_FALSE(Says(u"This is your saved password"));
  Press(card()->decline_button_for_testing());
  ASSERT_TRUE(CardGone());

  // With a saved login that was refused.
  Save(u"ada", kSaved16);
  Go(Https("/login"));
  client_ = ConnectAs(std::string(32, 'b'));
  page_.clear();
  ASSERT_TRUE(CreateSpace(*client_, "Another"));
  Go(Https("/login"));
  ASSERT_EQ("filled", Result(ApproveSaved()));
  base::DictValue more;
  more.Set("problem", "refused");
  ask = Field(Ask("login",
                  {{"Username", "username"}, {"Password", "password"}},
                  std::move(more)),
              "result.askId");
  service()->sign_in().BringUp(ask);
  ASSERT_TRUE(CardShown());
  EXPECT_TRUE(Says(u"The saved password did not work")) << Words();
  EXPECT_EQ(u"ada", card()->username_field_for_testing()->GetText());
  EXPECT_TRUE(Says(u"Replace in Password Manager"));
  Type(card()->username_field_for_testing(), u"carol");
  EXPECT_TRUE(Says(u"Save in Password Manager"));
  Type(card()->username_field_for_testing(), u"ada");
  Picture("refused-password");
  // Ticked: saved once it has worked.
  Press(card()->save_tick_for_testing());
  Type(card()->secret_field_for_testing(), kTyped16);
  Press(card()->fill_button_for_testing());
  ASSERT_TRUE(CardGone());
  ASSERT_EQ("filled", Result(Fill(Field(Get(ask), "result.secretRef"),
                                   {{"Username", "username"},
                                    {"Password", "password"}})));
  Click("Sign in");
  ASSERT_TRUE(Committed(Https("/done")));
  Look();
  EXPECT_TRUE(base::test::RunUntil([&] {
    const std::vector<SavedLogin> logins = Saved();
    return logins.size() == 1 && logins[0].password.value() == kTyped16;
  }));
}

IN_PROC_BROWSER_TEST_F(AgentSecretCardTest, ACode) {
  UseMyProfile();
  Start("/code");
  const std::vector<std::pair<std::string, std::string>> boxes = {
      {"D1", "code"}, {"D2", "code"}, {"D3", "code"},
      {"D4", "code"}, {"D5", "code"}, {"D6", "code"}};
  const std::string ask = Asked(Ask("code", boxes));
  EXPECT_TRUE(Says(u"Code for site.com:")) << Words();
  EXPECT_TRUE(Says(u"Enter the code the site sent you or that your app shows. "
                   u"It is used once."));
  EXPECT_FALSE(card()->username_field_for_testing());
  EXPECT_FALSE(card()->save_tick_for_testing());
  EXPECT_FALSE(card()->show_button_for_testing());
  Picture("code");
  Type(card()->secret_field_for_testing(), u"493");
  EXPECT_FALSE(card()->fill_button_for_testing()->GetEnabled());
  Type(card()->secret_field_for_testing(), u"493 817");
  EXPECT_TRUE(card()->fill_button_for_testing()->GetEnabled());
  Press(card()->fill_button_for_testing());
  ASSERT_TRUE(CardGone());
  ASSERT_EQ("filled",
            Result(Fill(Field(Get(ask), "result.secretRef"), boxes)));
  EXPECT_EQ("7", Value("D6"));
}

IN_PROC_BROWSER_TEST_F(AgentSecretCardTest, TheOldAndTheNewPassword) {
  UseMyProfile();
  Save(u"ada", kSaved16);
  Start("/renew");
  // One value would go into both.
  EXPECT_EQ("wrong_field", Result(Ask("password", {{"Old", "password"},
                                                   {"New", "password"}})));
  EXPECT_EQ("use_sign_in", Result(Ask("password", {{"Old", "password"}})));
  ASSERT_EQ("filled", Result(ApproveSaved("", "Old")));
  // A new one is the person's to choose, whatever is saved.
  const std::vector<std::pair<std::string, std::string>> fresh = {
      {"New", "password"}, {"Again", "password"}};
  const std::string ask = Asked(Ask("password", fresh));
  EXPECT_EQ(ask, Field(Ask("password", fresh), "result.askId"));
  EXPECT_EQ(1u, service()->sign_in().OpenAsks().size());
  EXPECT_TRUE(Says(u"New password")) << Words();
  Picture("new-password");
  Type(card()->secret_field_for_testing(), u"made-up-new-5");
  Press(card()->fill_button_for_testing());
  ASSERT_TRUE(CardGone());
  ASSERT_EQ("filled",
            Result(Fill(Field(Get(ask), "result.secretRef"), fresh)));
  EXPECT_EQ(kSaved, Value("Old"));
  EXPECT_EQ("made-up-new-5", Value("Again"));

  // And the old one, where there is nothing saved for it.
  Go(Https("/renew", "other.com"));
  service()->sign_in().BringUp(
      Field(Ask("password", {{"Old", "password"}}), "result.askId"));
  ASSERT_TRUE(CardShown());
  EXPECT_TRUE(Says(u"Current password")) << Words();
}

IN_PROC_BROWSER_TEST_F(AgentSecretCardTest, UnlockAndAnEmptyProfile) {
  UseMyProfile();
  Save(u"ada", kSaved16);
  service()->sign_in().SetAuthenticatorForTesting(base::BindLambdaForTesting(
      [&](content::WebContents*)
          -> std::unique_ptr<device_reauth::DeviceAuthenticator> {
        auto authenticator = std::make_unique<
            testing::NiceMock<device_reauth::MockDeviceAuthenticator>>();
        ON_CALL(*authenticator, AuthenticateWithMessage)
            .WillByDefault([](const std::u16string&,
                              base::OnceCallback<void(bool)> done) {
              std::move(done).Run(true);
            });
        return authenticator;
      }));
  Start();
  const std::string ask = Asked(Login());
  EXPECT_TRUE(Says(u"Use the saved login for ")) << Words();
  EXPECT_TRUE(Says(u"Allow once"));
  EXPECT_FALSE(card()->secret_field_for_testing());
  Picture("unlock");
  Press(card()->fill_button_for_testing());
  ASSERT_TRUE(CardGone());
  EXPECT_EQ("given", Result(Get(ask)));


  // An empty profile says that the saved ones are not used.
  Allow(browser()->GetProfile()->GetPath(), false);
  client_ = ConnectAs(std::string(32, 'b'));
  page_.clear();
  ASSERT_TRUE(CreateSpace(*client_, "Nothing of mine"));
  Go(Https("/login", "other.com"));
  Asked(Login());
  EXPECT_TRUE(Says(u"Empty profile")) << Words();
  EXPECT_TRUE(Says(u"This task runs in an empty profile, so your saved "
                   u"passwords are not used."));
  EXPECT_FALSE(card()->save_tick_for_testing());
  Picture("empty-profile");
}

// What an agent's forms send is not the person's data to remember.
IN_PROC_BROWSER_TEST_F(AgentSecretCardTest, KeepsNothingTheAgentSends) {
  UseMyProfile();
  auto webdata = WebDataServiceFactory::GetAutofillWebDataForProfile(
      browser()->GetProfile(), ServiceAccessType::EXPLICIT_ACCESS);
  ASSERT_TRUE(webdata);
  Start("/town");
  // Typed as keys and sent by a click, as a person would.
  ASSERT_EQ("applied",
            Field(Act("page.element_fill",
                      base::DictValue()
                          .Set("target",
                               base::DictValue().Set("ref", Ref("town")))
                          .Set("value", "Agentville")),
                  "status"));
  Click("Sign in");
  ASSERT_TRUE(Committed(Https("/done")));
  // The same by the person, in their own tab, is kept.
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), GURL(Https("/town"))));
  Mine()->Focus();
  ASSERT_TRUE(content::ExecJs(
      Mine(), "town.focus(); document.execCommand('insertText', false, 'oslo')"));
  Settle(base::Milliseconds(500));
  ASSERT_TRUE(content::ExecJs(Mine(), "document.querySelector('button').click()"));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return Mine()->GetLastCommittedURL() == GURL(Https("/done")); }));
  auto kept = [&](const std::u16string& prefix) {
    base::test::TestFuture<WebDataServiceBase::Handle,
                           std::unique_ptr<WDTypedResult>>
        result;
    webdata->GetFormValuesForElementName(u"town", prefix, 5,
                                         result.GetCallback());
    return static_cast<WDResult<std::vector<autofill::AutocompleteEntry>>*>(
               result.Get<1>().get())
        ->GetValue()
        .size();
  };
  EXPECT_TRUE(base::test::RunUntil([&] { return kept(u"oslo") > 0; }));
  EXPECT_EQ(0u, kept(u"Agent"));
}

}  // namespace
}  // namespace cloud_chrome::local_agent
