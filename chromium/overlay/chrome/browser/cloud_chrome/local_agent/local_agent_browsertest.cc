// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// The local agent connection of a real browser, used over its real socket.

#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/command_line.h"
#include "base/environment.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/test/bind.h"
#include "base/test/run_until.h"
#include "base/threading/thread_restrictions.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_control_service.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_control_session.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_service.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_test_client.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "chrome/browser/cloud_chrome/spaces/space_window_switcher.h"
#include "chrome/browser/global_features.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/profiles/nuke_profile_directory_utils.h"
#include "chrome/browser/profiles/profile_manager_observer.h"
#include "chrome/browser/profiles/profile_test_util.h"
#include "chrome/browser/profiles/profiles_state.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/cloud_chrome/onboarding_window.h"
#include "chrome/common/chrome_switches.h"
#include "chrome/common/pref_names.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "chrome/test/base/ui_test_utils.h"
#include "components/prefs/pref_service.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "net/dns/mock_host_resolver.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "net/test/embedded_test_server/http_request.h"
#include "net/test/embedded_test_server/http_response.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/base/base_window.h"
#include "ui/events/event.h"
#include "ui/events/keycodes/dom/dom_code.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "url/gurl.h"

#if !BUILDFLAG(IS_MAC)
#include "ui/aura/window.h"
#include "ui/aura/window_tree_host.h"
#include "ui/events/event_sink.h"
#endif

namespace cloud_chrome::local_agent {
namespace {

// A program's session: the held stream and its token.
struct Client {
  std::unique_ptr<TestConnection> stream;
  std::string token;
  std::string space_id;
  int epoch = 1;
  int next_request = 0;
};

std::unique_ptr<net::test_server::HttpResponse> ServePages(
    const net::test_server::HttpRequest& request) {
  auto response = std::make_unique<net::test_server::BasicHttpResponse>();
  response->set_content_type("text/html");
  if (request.relative_url == "/late") {
    response->set_content(
        "<title>Late</title><h1>Heading</h1><a href='/one'>First link</a>"
        "<script>setTimeout(() => document.body.append('arrived later'), "
        "500)</script>");
  } else if (request.relative_url == "/hang") {
    return std::make_unique<net::test_server::HungResponse>();
  } else if (request.relative_url.starts_with("/busy")) {
    // Never finishes loading and keeps changing its address.
    response->set_content(
        "<title>Busy</title><h1>Busy heading</h1><img src='/hang'><script>"
        "let n = 0; setInterval(() => history.pushState(0, '', "
        "'/busy?' + ++n), 100)</script>");
  } else if (request.relative_url == "/alert") {
    response->set_content(
        "<title>Quiet</title><p>text</p><script>setTimeout(() => { "
        "document.title = 'stuck'; setTimeout(() => alert('hi'), 100) }, 300)"
        "</script>");
  } else if (request.relative_url == "/loop") {
    response->set_content(
        "<title>Quiet</title><p>text</p><script>setTimeout(() => { "
        "document.title = 'stuck'; setTimeout(() => { for (;;) {} }, 100) }, "
        "300)</script>");
  } else if (request.relative_url == "/large") {
    std::string body = "<title>Large</title>";
    for (int i = 0; i < 3000; ++i) {
      base::StrAppend(
          &body, {"<p><a href='#'>link ", base::NumberToString(i), "</a></p>"});
    }
    response->set_content(body);
  } else {
    return nullptr;
  }
  return response;
}

class LocalAgentBrowserTest : public InProcessBrowserTest {
 public:
  void SetUp() override {
    // The socket goes into a runtime directory of the test's own.
    ASSERT_TRUE(
        runtime_dir_.CreateUniqueTempDirUnderPath(base::FilePath("/tmp")));
    ASSERT_EQ(0, chmod(runtime_dir_.GetPath().value().c_str(), 0700));
    base::Environment::Create()->SetVar("XDG_RUNTIME_DIR",
                                        runtime_dir_.GetPath().value());
    InProcessBrowserTest::SetUp();
  }

  void SetUpCommandLine(base::CommandLine* command_line) override {
    InProcessBrowserTest::SetUpCommandLine(command_line);
    command_line->AppendSwitch(switches::kEnableCloudBrowsing);
  }

  void SetUpOnMainThread() override {
    InProcessBrowserTest::SetUpOnMainThread();
    host_resolver()->AddRule("*", "127.0.0.1");
    embedded_test_server()->RegisterRequestHandler(
        base::BindRepeating(&ServePages));
    ASSERT_TRUE(embedded_test_server()->Start());
  }

 protected:
  LocalAgentService* service() { return LocalAgentService::Get(); }
  spaces::SpaceBrowserService* space_service() {
    return g_browser_process->GetFeatures()->space_browser_service();
  }
  spaces::SpaceWindowSwitcher* switcher() {
    return space_service()->window_switcher();
  }
  PrefService* local_state() { return g_browser_process->local_state(); }
  std::string Url(const std::string& path) {
    return embedded_test_server()->GetURL(path).spec();
  }

  void TurnOn() {
    local_state()->SetBoolean(prefs::kCloudChromeLocalAgentEnabled, true);
    ASSERT_TRUE(base::test::RunUntil(
        [&] { return service()->status() == LocalAgentService::Status::kOn; }));
  }

  std::unique_ptr<Client> Connect() {
    auto client = std::make_unique<Client>();
    client->stream = std::make_unique<TestConnection>(service()->socket_path());
    const std::string request = BuildRequest(
        "POST", "/local/v1/session", "",
        R"({"protocolVersion":1,"clientName":"Tester","clientPid":1})");
    TestConnection* stream = client->stream.get();
    stream->Send(request);
    const std::string line = OffThread([&] {
      return stream->ReadStreamStatus() == 200 ? stream->ReadLine().value_or("")
                                               : std::string();
    });
    const base::DictValue first =
        TestResponse{.status = 200, .body = line}.Dict();
    const std::string* token = first.FindString("token");
    EXPECT_TRUE(token) << line;
    client->token = token ? *token : "";
    return client;
  }

  // The reason of the stream's last line.
  std::string EndReason(Client& client) {
    TestConnection* stream = client.stream.get();
    const std::string line =
        OffThread([&] { return stream->ReadLine().value_or(""); });
    const base::DictValue dict =
        TestResponse{.status = 200, .body = line}.Dict();
    const std::string* reason = dict.FindString("reason");
    return reason ? *reason : line;
  }

  TestResponse Post(const Client& client,
                    const std::string& path,
                    const std::string& body) {
    const std::string request = BuildRequest("POST", path, client.token, body);
    const base::FilePath socket = service()->socket_path();
    return OffThread([&] { return Exchange(socket, request); });
  }

  bool CreateSpace(Client& client) {
    const TestResponse response = Post(client, "/product/spaces/create", "{}");
    const base::DictValue space = response.Dict();
    const std::string* id = space.FindString("spaceId");
    EXPECT_EQ(200, response.status) << response.body;
    client.space_id = id ? *id : "";
    return id;
  }

  BrowserWindowInterface* AgentWindow() {
    const auto windows = service()->GetAgentWindowsForTesting();
    return windows.empty() ? nullptr : windows.front();
  }

  std::string Envelope(Client& client,
                       const std::string& method,
                       base::DictValue params = base::DictValue(),
                       const std::string& page_id = "",
                       const std::string& task_id = "") {
    base::DictValue command;
    command.Set("protocolVersion", "v1");
    command.Set("requestId", "r" + base::NumberToString(++client.next_request));
    command.Set("spaceId", client.space_id);
    command.Set("method", method);
    command.Set("expectedEpoch", client.epoch);
    command.Set("expectedRuntimeGeneration", 1);
    command.Set(
        "deadlineMs",
        static_cast<double>(static_cast<int64_t>(
            base::Time::Now().InMillisecondsFSinceUnixEpoch() +
            command_timeout_ms_)));
    command.Set("params", std::move(params));
    if (!page_id.empty()) {
      command.Set("pageId", page_id);
    }
    if (!task_id.empty()) {
      command.Set("taskId", task_id);
    }
    return base::WriteJson(command).value_or("");
  }

  base::DictValue Run(Client& client,
                      const std::string& method,
                      base::DictValue params = base::DictValue(),
                      const std::string& page_id = "",
                      const std::string& task_id = "") {
    return Post(client, "/product/commands",
                Envelope(client, method, std::move(params), page_id, task_id))
        .Dict();
  }

  static std::string Field(const base::DictValue& dict,
                           const std::string& path) {
    const std::string* value = dict.FindStringByDottedPath(path);
    return value ? *value : std::string();
  }

  static base::DictValue Param(const std::string& key,
                               const std::string& value) {
    return base::DictValue().Set(key, value);
  }

  // Opens `url` in the agent's Space and returns its page id.
  std::string Open(Client& client, const std::string& url) {
    const base::DictValue receipt =
        Run(client, "pages.create", Param("url", url));
    EXPECT_EQ("applied", Field(receipt, "status"));
    return Field(receipt, "result.page.pageId");
  }

  base::DictValue Snapshot(Client& client, const std::string& page_id) {
    return Run(client, "page.snapshot", base::DictValue(), page_id);
  }

  static std::string Text(const base::DictValue& receipt) {
    return base::WriteJson(receipt).value_or("");
  }

  std::vector<std::string> ListedPages(Client& client) {
    const base::DictValue receipt = Run(client, "pages.list");
    std::vector<std::string> ids;
    if (const base::ListValue* pages =
            receipt.FindListByDottedPath("result.pages")) {
      for (const base::Value& page : *pages) {
        ids.push_back(*page.GetDict().FindString("pageId"));
      }
    }
    return ids;
  }

  agent_control::AgentControlSession* Bar(const Client& client) {
    return space_service()->agent_control()->GetSession(client.space_id);
  }

  void WaitForPhase(const Client& client, agent_control::Phase phase) {
    EXPECT_TRUE(base::test::RunUntil(
        [&] { return Bar(client) && Bar(client)->phase() == phase; }));
  }

  // The listed page, or an empty dict.
  base::DictValue ListedPage(Client& client, const std::string& page_id) {
    const base::DictValue receipt = Run(client, "pages.list");
    if (const base::ListValue* pages =
            receipt.FindListByDottedPath("result.pages")) {
      for (const base::Value& page : *pages) {
        if (*page.GetDict().FindString("pageId") == page_id) {
          return page.GetDict().Clone();
        }
      }
    }
    return base::DictValue();
  }

  // The tab of the agent's window that is in front.
  content::WebContents* AgentContents() {
    return AgentWindow()->GetTabStripModel()->GetActiveWebContents();
  }

  bool Committed(const std::string& url) {
    return base::test::RunUntil([&] {
      return AgentContents()->GetLastCommittedURL().spec() == url &&
             !AgentContents()->IsLoading();
    });
  }

  // Waits for a page that stops answering 100 ms after it sets its title.
  void WaitUntilStuck() {
    ASSERT_TRUE(base::test::RunUntil(
        [&] { return AgentContents()->GetTitle() == u"stuck"; }));
    base::RunLoop run_loop;
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, run_loop.QuitClosure(), base::Milliseconds(500));
    run_loop.Run();
  }

  void StuckPageDoesNotBlockTheSession(const std::string& path) {
    TurnOn();
    auto client = Connect();
    ASSERT_TRUE(CreateSpace(*client));
    const std::string stuck = Open(*client, Url(path));
    ASSERT_TRUE(Committed(Url(path)));
    WaitUntilStuck();
    command_timeout_ms_ = 2000;
    // Two looks: the second is queued behind the first.
    TestConnection first(service()->socket_path());
    first.Send(BuildRequest(
        "POST", "/product/commands", client->token,
        Envelope(*client, "page.snapshot", base::DictValue(), stuck)));
    command_timeout_ms_ = 30000;
    TestConnection second(service()->socket_path());
    second.Send(BuildRequest("POST", "/product/commands", client->token,
                             Envelope(*client, "pages.list")));
    EXPECT_EQ("DEADLINE_EXCEEDED",
              Field(OffThread([&] { return first.ReadResponse(); }).Dict(),
                    "errorCode"));
    EXPECT_EQ("applied",
              Field(OffThread([&] { return second.ReadResponse(); }).Dict(),
                    "status"));
    const std::string other =
        Open(*client, embedded_test_server()
                          ->GetURL("other.test", "/title1.html")
                          .spec());
    const base::DictValue look = Snapshot(*client, other);
    EXPECT_EQ("applied", Field(look, "status")) << Text(look);
  }

  int command_timeout_ms_ = 30000;
  base::ScopedTempDir runtime_dir_;
  base::ScopedAllowBlockingForTesting allow_blocking_;
};

// Runs `action` when the profile at `path` starts to load.
class OnProfileLoadStarted : public ProfileManagerObserver {
 public:
  OnProfileLoadStarted(base::FilePath path, base::OnceClosure action)
      : path_(std::move(path)), action_(std::move(action)) {
    g_browser_process->profile_manager()->AddObserver(this);
  }
  ~OnProfileLoadStarted() override {
    g_browser_process->profile_manager()->RemoveObserver(this);
  }
  bool started() const { return !action_; }

  void OnProfileCreationStarted(Profile* profile) override {
    if (profile->GetPath() == path_ && action_) {
      base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE, std::move(action_));
    }
  }

 private:
  const base::FilePath path_;
  base::OnceClosure action_;
};

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, OffByDefaultAndOffAgain) {
  EXPECT_EQ(LocalAgentService::Status::kOff, service()->status());
  EXPECT_TRUE(base::IsDirectoryEmpty(runtime_dir_.GetPath()));

  TurnOn();
  const base::FilePath socket = service()->socket_path();
  EXPECT_TRUE(runtime_dir_.GetPath().IsParent(socket));
  struct stat info = {};
  ASSERT_EQ(0, lstat(socket.value().c_str(), &info));
  EXPECT_EQ(0600u, info.st_mode & 07777);
  ASSERT_EQ(0, lstat(socket.DirName().value().c_str(), &info));
  EXPECT_EQ(0700u, info.st_mode & 07777);

  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  EXPECT_TRUE(space_service()->control_leases()->GetLease(client->space_id));
  EXPECT_EQ(1u, service()->connected_agents());

  local_state()->SetBoolean(prefs::kCloudChromeLocalAgentEnabled, false);
  EXPECT_EQ("disabled", EndReason(*client));
  EXPECT_FALSE(space_service()->control_leases()->GetLease(client->space_id));
  EXPECT_TRUE(base::test::RunUntil([&] { return !base::PathExists(socket); }));
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, LoadsReadsAndWaits) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  EXPECT_TRUE(ListedPages(*client).empty());

  const std::string page = Open(*client, Url("/late"));
  base::DictValue snapshot = Snapshot(*client, page);
  EXPECT_EQ("applied", Field(snapshot, "status")) << Text(snapshot);
  EXPECT_NE(std::string::npos, Text(snapshot).find("First link"));
  EXPECT_EQ(false, snapshot.FindBoolByDottedPath("result.snapshot.truncated"));
  const base::DictValue waited = Run(
      *client, "page.wait_for", Param("condition", "text:arrived later"), page);
  EXPECT_EQ("applied", Field(waited, "status")) << Text(waited);
  EXPECT_EQ(std::vector<std::string>{page}, ListedPages(*client));

  const base::DictValue moved =
      Run(*client, "page.goto", Param("url", Url("/large")), page);
  EXPECT_EQ("applied", Field(moved, "status")) << Text(moved);
  snapshot = Snapshot(*client, page);
  EXPECT_EQ(true, snapshot.FindBoolByDottedPath("result.snapshot.truncated"));
  const base::ListValue* nodes =
      snapshot.FindListByDottedPath("result.snapshot.nodes");
  ASSERT_TRUE(nodes);
  EXPECT_LE(nodes->size(), kMaxSnapshotNodes);
  EXPECT_GT(nodes->size(), 1000u);

  // No clicking or typing.
  EXPECT_EQ(
      "INVALID_ARGUMENT",
      Field(Run(*client, "page.click", base::DictValue(), page), "errorCode"));

  // Closing the only page leaves the Space open.
  EXPECT_EQ(
      "applied",
      Field(Run(*client, "page.close", base::DictValue(), page), "status"));
  EXPECT_TRUE(ListedPages(*client).empty());
  EXPECT_TRUE(AgentWindow());
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, ShowsTheSpaceOnce) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  EXPECT_TRUE(base::test::RunUntil(
      [&] { return switcher()->visible_space() == AgentWindow(); }));
  EXPECT_EQ(u"Agent: Tester", switcher()->GetName(AgentWindow()));

  switcher()->SwitchTo(browser());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return switcher()->visible_space() == browser(); }));
  const std::string page = Open(*client, Url("/title1.html"));
  Open(*client, Url("/title2.html"));
  for (int i = 0; i < 8; ++i) {
    Snapshot(*client, page);
  }
  EXPECT_EQ(browser(), switcher()->visible_space());
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, OwnProfileIsEmptyAndThrownAway) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      browser(), embedded_test_server()->GetURL("/set-cookie?mine=1")));
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  Profile* profile = AgentWindow()->GetProfile();
  EXPECT_NE(browser()->GetProfile(), profile);
  const base::FilePath path = profile->GetPath();
  ProfileAttributesStorage& storage =
      g_browser_process->profile_manager()->GetProfileAttributesStorage();
  ProfileAttributesEntry* entry = storage.GetProfileAttributesWithPath(path);
  ASSERT_TRUE(entry);
  EXPECT_TRUE(entry->IsOmitted());
  EXPECT_TRUE(entry->IsEphemeral());
  EXPECT_FALSE(onboarding_window::IsOpen());

  const std::string page = Open(*client, Url("/echoheader?Cookie"));
  const base::DictValue snapshot = Snapshot(*client, page);
  EXPECT_NE(std::string::npos, Text(snapshot).find("None")) << Text(snapshot);
  EXPECT_EQ(std::string::npos, Text(snapshot).find("mine=1"));

  AgentWindow()->GetWindow()->Close();
  EXPECT_EQ("space_closed", EndReason(*client));
  EXPECT_TRUE(base::test::RunUntil(
      [&] { return !storage.GetProfileAttributesWithPath(path); }));
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, SharedProfileIsTheUsersChoice) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      browser(), embedded_test_server()->GetURL("/set-cookie?mine=1")));
  TurnOn();

  local_state()->SetString(prefs::kCloudChromeLocalAgentSharedProfile,
                           "Nothing Here");
  auto client = Connect();
  // A request cannot name a profile.
  EXPECT_EQ(400,
            Post(*client, "/product/spaces/create", R"({"profile":"Default"})")
                .status);
  const TestResponse missing = Post(*client, "/product/spaces/create", "{}");
  EXPECT_EQ(409, missing.status);
  EXPECT_EQ("SHARED_PROFILE_MISSING", Field(missing.Dict(), "error.code"));
  EXPECT_FALSE(AgentWindow());

  local_state()->SetString(
      prefs::kCloudChromeLocalAgentSharedProfile,
      browser()->GetProfile()->GetPath().BaseName().AsUTF8Unsafe());
  client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  EXPECT_EQ(browser()->GetProfile(), AgentWindow()->GetProfile());
  const std::string page = Open(*client, Url("/echoheader?Cookie"));
  EXPECT_NE(std::string::npos, Text(Snapshot(*client, page)).find("mine=1"));
  // The user's own tabs are not the agent's to see.
  EXPECT_EQ(std::vector<std::string>{page}, ListedPages(*client));

  local_state()->SetString(prefs::kCloudChromeLocalAgentSharedProfile, "");
  EXPECT_EQ("sharing_changed", EndReason(*client));
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, TakeOverAndHandBack) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  const std::string page = Open(*client, Url("/title1.html"));
  EXPECT_EQ("applied", Field(Snapshot(*client, page), "status"));
  ASSERT_TRUE(Bar(*client));
  EXPECT_EQ(agent_control::Phase::kAgent, Bar(*client)->phase());

  // A wait that would never end on its own.
  TestConnection waiting(service()->socket_path());
  waiting.Send(BuildRequest("POST", "/product/commands", client->token,
                            Envelope(*client, "page.wait_for",
                                     Param("condition", "text:never"), page)));
  // A command behind it shows that the wait is running.
  TestConnection queued(service()->socket_path());
  queued.Send(BuildRequest("POST", "/product/commands", client->token,
                           Envelope(*client, "pages.list")));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return service()->queued_commands_for_testing() == 1u; }));
  Bar(*client)->Takeover();
  WaitForPhase(*client, agent_control::Phase::kPerson);
  for (TestConnection* connection : {&waiting, &queued}) {
    const base::DictValue refused =
        OffThread([&] { return connection->ReadResponse(); }).Dict();
    EXPECT_EQ("person_in_control", Field(refused, "refusal.reason"))
        << Text(refused);
  }
  EXPECT_EQ("person_in_control",
            Field(Snapshot(*client, page), "refusal.reason"));

  Bar(*client)->HandBack();
  WaitForPhase(*client, agent_control::Phase::kHandedBack);
  const base::DictValue view =
      Post(*client, "/product/control/view",
           base::StrCat({R"({"spaceId":")", client->space_id, R"("})"}))
          .Dict();
  EXPECT_EQ("handed_back", Field(view, "controlView.phase"));
  client->epoch =
      view.FindIntByDottedPath("controlView.leaseEpoch").value_or(0);
  EXPECT_EQ(
      "snapshot_required",
      Field(Run(*client, "page.goto", Param("url", Url("/title2.html")), page),
            "refusal.reason"));
  EXPECT_EQ("applied", Field(Snapshot(*client, page), "status"));
  WaitForPhase(*client, agent_control::Phase::kAgent);
  EXPECT_EQ("applied", Field(Run(*client, "page.goto",
                                 Param("url", Url("/title2.html")), page),
                             "status"));
}

#if !BUILDFLAG(IS_MAC)
// The person's keys do not reach the page while the agent holds the Space.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, PagesTakeNoInputUntilTakenOver) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  const std::string page = Open(*client, Url("/title1.html"));
  Snapshot(*client, page);
  BrowserWindowInterface* window = AgentWindow();
  content::WebContents* contents =
      window->GetTabStripModel()->GetActiveWebContents();
  ASSERT_TRUE(content::ExecJs(
      contents, "window.keys = 0; onkeydown = () => ++window.keys;"));
  auto press = [&] {
    contents->Focus();
    auto* host =
        static_cast<aura::Window*>(window->GetWindow()->GetNativeWindow())
            ->GetHost();
    for (ui::EventType type :
         {ui::EventType::kKeyPressed, ui::EventType::kKeyReleased}) {
      ui::KeyEvent event(type, ui::VKEY_A, ui::DomCode::US_A, ui::EF_NONE);
      std::ignore = host->GetEventSink()->OnEventFromSource(&event);
    }
  };
  auto keys = [&] {
    return content::EvalJs(contents, "window.keys").ExtractInt();
  };
  press();
  content::RunAllPendingInMessageLoop();
  EXPECT_EQ(0, keys());

  Bar(*client)->Takeover();
  WaitForPhase(*client, agent_control::Phase::kPerson);
  press();
  EXPECT_TRUE(base::test::RunUntil([&] { return keys() > 0; }));
}
#endif

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, BlockedAddressesStayUnread) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  const std::string page = Open(*client, Url("/title1.html"));
  for (const char* url : {"chrome://version", "file:///etc/passwd",
                          "data:text/html,a", "javascript:alert(1)"}) {
    EXPECT_EQ(
        "INVALID_ARGUMENT",
        Field(Run(*client, "page.goto", Param("url", url), page), "errorCode"))
        << url;
    EXPECT_EQ(
        "INVALID_ARGUMENT",
        Field(Run(*client, "pages.create", Param("url", url)), "errorCode"))
        << url;
  }
  // The server's redirect cannot reach what the agent could not ask for.
  const base::DictValue redirected =
      Run(*client, "page.goto",
          Param("url", Url("/server-redirect?chrome://version")), page);
  // The navigation commits the network stack's error page at the address that
  // redirected, so the command counts as applied.
  EXPECT_EQ("applied", Field(redirected, "status")) << Text(redirected);
  EXPECT_EQ(Url("/server-redirect?chrome://version"),
            Field(redirected, "result.url"));
  content::NavigationEntry* entry =
      AgentContents()->GetController().GetLastCommittedEntry();
  EXPECT_EQ(content::PAGE_TYPE_ERROR, entry->GetPageType());
  EXPECT_EQ(Url("/server-redirect?chrome://version"), entry->GetURL().spec());
  const base::DictValue after = Snapshot(*client, page);
  EXPECT_EQ(std::string::npos, Text(after).find("chrome://version/"))
      << Text(after);

  // The person opens a browser page and hands back.
  Bar(*client)->Takeover();
  WaitForPhase(*client, agent_control::Phase::kPerson);
  content::WebContents* contents =
      AgentWindow()->GetTabStripModel()->GetActiveWebContents();
  ASSERT_TRUE(content::NavigateToURL(contents, GURL("chrome://version/")));
  Bar(*client)->HandBack();
  // Nothing the agent may look at is left, so no look is asked for.
  WaitForPhase(*client, agent_control::Phase::kAgent);
  client->epoch += 2;
  EXPECT_TRUE(ListedPages(*client).empty());
  EXPECT_EQ("INVALID_ARGUMENT", Field(Snapshot(*client, page), "errorCode"));
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, HowSessionsEnd) {
  TurnOn();
  // Stop: the Space stays.
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  BrowserWindowInterface* window = AgentWindow();
  Bar(*client)->Stop();
  EXPECT_EQ("stopped_by_user", EndReason(*client));
  EXPECT_EQ(401, Post(*client, "/product/spaces/create", "{}").status);
  EXPECT_EQ(2u, switcher()->GetSpaces().size());
  EXPECT_FALSE(space_service()->IsLocalAgentSpace(client->space_id));

  // Another session's Space is out of reach.
  auto first = Connect();
  auto second = Connect();
  ASSERT_TRUE(CreateSpace(*first));
  ASSERT_TRUE(CreateSpace(*second));
  EXPECT_EQ(403,
            Post(*second, "/product/control/view",
                 base::StrCat({R"({"spaceId":")", first->space_id, R"("})"}))
                .status);

  // The last task ends the session and leaves the Space.
  const base::DictValue task =
      Run(*first, "task.create", Param("name", "Read news"));
  const std::string task_id = Field(task, "result.task.id");
  EXPECT_EQ("applied",
            Field(Run(*first, "task.finish", base::DictValue(), "", task_id),
                  "status"));
  EXPECT_EQ("task_finished", EndReason(*first));

  // A client that leaves takes its session with it.
  second->stream->Close();
  EXPECT_TRUE(base::test::RunUntil(
      [&] { return service()->connected_agents() == 0u; }));
  EXPECT_EQ(4u, switcher()->GetSpaces().size());
  EXPECT_TRUE(window);
}

#if !BUILDFLAG(IS_MAC)
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, LastUserWindowTakesAgentsAlong) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  CloseBrowserAsynchronously(browser());
  EXPECT_EQ("browser_quit", EndReason(*client));
  EXPECT_TRUE(base::test::RunUntil(
      [&] { return GlobalBrowserCollection::GetInstance()->GetSize() == 0u; }));
}
#endif

// Settings > Labs > Local agents: the switch, the status and the confirmation
// before a profile is shared.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, SettingsPage) {
  ASSERT_TRUE(
      ui_test_utils::NavigateToURL(browser(), GURL("chrome://settings/labs")));
  content::WebContents* page =
      browser()->GetTabStripModel()->GetActiveWebContents();
  // The element with `id`, wherever it is among the shadow roots; its text, or
  // "-" while it is not there.
  auto run = [&](const std::string& id, const std::string& action) {
    return content::EvalJs(page, base::StrCat({R"JS(
        (() => {
          const find = root => root.getElementById?.(')JS",
                                               id, R"JS(') ??
              [...root.querySelectorAll('*')].reduce(
                  (found, e) =>
                      found ?? (e.shadowRoot ? find(e.shadowRoot) : null),
                  null);
          const element = find(document);
          if (!element) return '-';
          )JS",
                                               action, R"JS(
          return element.textContent.trim();
        })())JS"}))
        .ExtractString();
  };
  auto shown = [&](const std::string& id) {
    return base::test::RunUntil([&] { return run(id, "") != "-"; });
  };
  auto says = [&](const std::string& id, const std::string& text) {
    return base::test::RunUntil([&] { return run(id, "") == text; });
  };

  ASSERT_TRUE(shown("localAgentsToggle"));
  run("localAgentsToggle", "element.click();");
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return service()->status() == LocalAgentService::Status::kOn; }));
  EXPECT_TRUE(says("localAgentsStatus", "On. No agent is connected."));
  auto client = Connect();
  EXPECT_TRUE(says("localAgentsStatus", "On. 1 agent is connected."));

  const std::string mine =
      browser()->GetProfile()->GetPath().BaseName().AsUTF8Unsafe();
  auto choose = [&] {
    ASSERT_TRUE(base::test::RunUntil([&] {
      return run("localAgentsProfile",
                 base::StrCat({"if (element.options.length < 2) return '-';"
                               "element.value = '",
                               mine,
                               "';element.dispatchEvent(new "
                               "Event('change'));"})) != "-";
    }));
    ASSERT_TRUE(shown("localAgentsShareConfirm"));
  };
  choose();
  run("localAgentsShareCancel", "element.click();");
  ASSERT_TRUE(says("localAgentsShareConfirm", "-"));
  EXPECT_EQ(
      "", local_state()->GetString(prefs::kCloudChromeLocalAgentSharedProfile));
  choose();
  run("localAgentsShareConfirm", "element.click();");
  EXPECT_TRUE(base::test::RunUntil([&] {
    return local_state()->GetString(
               prefs::kCloudChromeLocalAgentSharedProfile) == mine;
  }));
  // The menu shows the shared profile, and choosing the empty one ends it.
  auto menu_shows = [&](const std::string& value) {
    return base::test::RunUntil([&] {
      return run("localAgentsProfile", "return 'is ' + element.value;") ==
             "is " + value;
    });
  };
  EXPECT_TRUE(menu_shows(mine));
  run("localAgentsProfile",
      "element.value = ''; element.dispatchEvent(new Event('change'));");
  EXPECT_TRUE(base::test::RunUntil([&] {
    return local_state()
        ->GetString(prefs::kCloudChromeLocalAgentSharedProfile)
        .empty();
  }));
  EXPECT_TRUE(menu_shows(""));

  run("localAgentsToggle", "element.click();");
  EXPECT_EQ("disabled", EndReason(*client));
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest,
                       PRE_SharedProfileOutlivesItsSession) {
  ProfileManager* manager = g_browser_process->profile_manager();
  profiles::testing::CreateProfileSync(
      manager, manager->user_data_dir().AppendASCII("Work"));
}

// The session ends while the shared profile is still loading: the profile is
// the user's and must not be thrown away.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, SharedProfileOutlivesItsSession) {
  ProfileManager* manager = g_browser_process->profile_manager();
  const base::FilePath path = manager->user_data_dir().AppendASCII("Work");
  ProfileAttributesStorage& storage = manager->GetProfileAttributesStorage();
  ASSERT_TRUE(storage.GetProfileAttributesWithPath(path));
  ASSERT_FALSE(manager->GetProfileByPath(path));
  TurnOn();
  local_state()->SetString(prefs::kCloudChromeLocalAgentSharedProfile, "Work");
  auto client = Connect();
  OnProfileLoadStarted loading(path, base::BindLambdaForTesting([&] {
                                 local_state()->SetString(
                                     prefs::kCloudChromeLocalAgentSharedProfile,
                                     "");
                               }));
  TestConnection creating(service()->socket_path());
  creating.Send(BuildRequest("POST", "/product/spaces/create", client->token,
                             "{}"));
  EXPECT_EQ("sharing_changed", EndReason(*client));
  EXPECT_TRUE(loading.started());
  ASSERT_TRUE(
      base::test::RunUntil([&] { return manager->GetProfileByPath(path); }));
  content::RunAllTasksUntilIdle();
  EXPECT_FALSE(IsProfileDirectoryMarkedForDeletion(path));
  EXPECT_TRUE(storage.GetProfileAttributesWithPath(path));
  EXPECT_TRUE(base::DirectoryExists(path));
}

// The agent's Space never is the user's waiting local Space, and a second
// session on the same profile gets its lease like the first.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, SharedLocalSpaceProfile) {
  space_service()->CreateLocalSpace();
  BrowserWindowInterface* local = nullptr;
  std::string local_id;
  ASSERT_TRUE(base::test::RunUntil([&] {
    GlobalBrowserCollection::GetInstance()->ForEach(
        [&](BrowserWindowInterface* window) {
          const auto id = space_service()->GetSpaceForWindow(window);
          if (id && id->starts_with("local-")) {
            local = window;
            local_id = *id;
          }
          return true;
        });
    return local != nullptr;
  }));
  const std::string profile =
      local->GetProfile()->GetPath().BaseName().AsUTF8Unsafe();
  local->GetWindow()->Close();
  ASSERT_TRUE(base::test::RunUntil([&] {
    return GlobalBrowserCollection::GetInstance()->GetSize() == 1u;
  }));
  TurnOn();
  local_state()->SetString(prefs::kCloudChromeLocalAgentSharedProfile, profile);
  for (int round = 0; round < 2; ++round) {
    SCOPED_TRACE(round);
    auto client = Connect();
    ASSERT_TRUE(CreateSpace(*client));
    EXPECT_TRUE(client->space_id.starts_with("window-")) << client->space_id;
    EXPECT_NE(local_id, client->space_id);
    ASSERT_TRUE(
        space_service()->control_leases()->GetLease(client->space_id));
    const std::string page = Open(*client, Url("/title1.html"));
    const base::DictValue look = Snapshot(*client, page);
    EXPECT_EQ("applied", Field(look, "status")) << Text(look);
    AgentWindow()->GetWindow()->Close();
    EXPECT_EQ("space_closed", EndReason(*client));
    ASSERT_TRUE(base::test::RunUntil([&] {
      return GlobalBrowserCollection::GetInstance()->GetSize() == 1u;
    }));
  }
}

// An opened page is listed from the start, however slow the site is.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, SlowPagesStayListed) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  const std::string page = Open(*client, Url("/slow?2"));
  base::DictValue listed = ListedPage(*client, page);
  EXPECT_EQ("about:blank", Field(listed, "url"));
  EXPECT_EQ(true, listed.FindBool("loading"));
  ASSERT_TRUE(Committed(Url("/slow?2")));
  listed = ListedPage(*client, page);
  EXPECT_EQ(Url("/slow?2"), Field(listed, "url"));
  EXPECT_FALSE(listed.FindBool("loading"));

  // A look at a tab with nothing in it yet says that it is not ready.
  Run(*client, "page.close", base::DictValue(), page);
  const std::string hung = Open(*client, Url("/hang"));
  const base::DictValue early = Snapshot(*client, hung);
  EXPECT_NE("INVALID_ARGUMENT", Field(early, "errorCode")) << Text(early);
}

// An address that answers without a page leaves a blank one.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, NoPageAnswerLeavesABlankTab) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  const std::string page = Open(*client, Url("/nocontent"));
  ASSERT_TRUE(Committed("about:blank"));
  const base::DictValue listed = ListedPage(*client, page);
  EXPECT_EQ("about:blank", Field(listed, "url")) << Text(listed);
  EXPECT_FALSE(listed.FindBool("loading"));
  const base::DictValue look = Snapshot(*client, page);
  EXPECT_EQ("applied", Field(look, "status")) << Text(look);
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, TakeOverStopsTheAgentsLoads) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  const std::string page = Open(*client, Url("/title1.html"));
  ASSERT_TRUE(Committed(Url("/title1.html")));
  TestConnection going(service()->socket_path());
  going.Send(BuildRequest(
      "POST", "/product/commands", client->token,
      Envelope(*client, "page.goto", Param("url", Url("/hang")), page)));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return AgentContents()->GetController().GetPendingEntry(); }));
  Bar(*client)->Takeover();
  WaitForPhase(*client, agent_control::Phase::kPerson);
  EXPECT_EQ("person_in_control",
            Field(OffThread([&] { return going.ReadResponse(); }).Dict(),
                  "refusal.reason"));
  EXPECT_TRUE(base::test::RunUntil([&] {
    return !AgentContents()->IsLoading() &&
           !AgentContents()->GetController().GetPendingEntry();
  }));
  EXPECT_EQ(Url("/title1.html"), AgentContents()->GetLastCommittedURL().spec());

  // The same for a page still being opened, when the user presses Stop.
  auto second = Connect();
  ASSERT_TRUE(CreateSpace(*second));
  Open(*second, Url("/hang"));
  content::WebContents* contents = nullptr;
  for (BrowserWindowInterface* window :
       service()->GetAgentWindowsForTesting()) {
    if (space_service()->GetSpaceForWindow(window) == second->space_id) {
      contents = window->GetTabStripModel()->GetActiveWebContents();
    }
  }
  ASSERT_TRUE(contents);
  ASSERT_TRUE(contents->IsLoading());
  Bar(*second)->Stop();
  EXPECT_EQ("stopped_by_user", EndReason(*second));
  EXPECT_TRUE(base::test::RunUntil([&] { return !contents->IsLoading(); }));
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, AlertDoesNotBlockTheSession) {
  StuckPageDoesNotBlockTheSession("/alert");
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, BusyScriptDoesNotBlockTheSession) {
  StuckPageDoesNotBlockTheSession("/loop");
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, ChangingAddressIsStillRead) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  const std::string page = Open(*client, Url("/busy"));
  ASSERT_TRUE(base::test::RunUntil([&] {
    return AgentContents()->GetLastCommittedURL().query().starts_with("1");
  }));
  const int generation =
      ListedPage(*client, page).FindInt("documentGeneration").value_or(0);
  base::DictValue envelope = *base::JSONReader::ReadDict(
      Envelope(*client, "page.snapshot", base::DictValue(), page),
      base::JSON_PARSE_RFC);
  envelope.Set("expectedDocumentGeneration", generation);
  const base::DictValue look =
      Post(*client, "/product/commands", *base::WriteJson(envelope)).Dict();
  EXPECT_EQ("applied", Field(look, "status")) << Text(look);
  EXPECT_NE(std::string::npos, Text(look).find("Busy heading"));
}

// Answers of looks are not kept: a repeated one is run again.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, LooksAreNotKept) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  const std::string list = Envelope(*client, "pages.list");
  const base::DictValue before =
      Post(*client, "/product/commands", list).Dict();
  EXPECT_TRUE(before.FindListByDottedPath("result.pages")->empty());
  Open(*client, Url("/title1.html"));
  const base::DictValue after = Post(*client, "/product/commands", list).Dict();
  EXPECT_EQ(1u, after.FindListByDottedPath("result.pages")->size());
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, HandBackWithNothingToRead) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  Bar(*client)->Takeover();
  WaitForPhase(*client, agent_control::Phase::kPerson);
  Bar(*client)->HandBack();
  WaitForPhase(*client, agent_control::Phase::kAgent);
  client->epoch += 2;
  const std::string page = Open(*client, Url("/title1.html"));
  ASSERT_TRUE(Committed(Url("/title1.html")));

  // The person closes the only readable page after handing back.
  Bar(*client)->Takeover();
  WaitForPhase(*client, agent_control::Phase::kPerson);
  Bar(*client)->HandBack();
  WaitForPhase(*client, agent_control::Phase::kHandedBack);
  client->epoch += 2;
  ASSERT_TRUE(content::NavigateToURL(AgentContents(), GURL("chrome://version/")));
  EXPECT_TRUE(ListedPages(*client).empty());
  WaitForPhase(*client, agent_control::Phase::kAgent);
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, TaskIdsAreNotReused) {
  TurnOn();
  std::string first;
  for (int round = 0; round < 2; ++round) {
    auto client = Connect();
    ASSERT_TRUE(CreateSpace(*client));
    const std::string id =
        Field(Run(*client, "task.create"), "result.task.id");
    EXPECT_FALSE(id.empty());
    EXPECT_NE(first, id);
    first = id;
    Bar(*client)->Stop();
    EXPECT_EQ("stopped_by_user", EndReason(*client));
  }
}

// The agent may ask for the person again before it has looked.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, InterruptAfterHandBack) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  const std::string task =
      Field(Run(*client, "task.create"), "result.task.id");
  Open(*client, Url("/title1.html"));
  // Taking over would stop a load still going on.
  ASSERT_TRUE(Committed(Url("/title1.html")));
  Bar(*client)->Takeover();
  WaitForPhase(*client, agent_control::Phase::kPerson);
  Bar(*client)->HandBack();
  WaitForPhase(*client, agent_control::Phase::kHandedBack);
  client->epoch += 2;
  const base::DictValue paused =
      Run(*client, "task.interrupt", base::DictValue(), "", task);
  EXPECT_EQ("applied", Field(paused, "status")) << Text(paused);
  WaitForPhase(*client, agent_control::Phase::kPerson);
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, PRE_NothingOfASessionIsSaved) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  Run(*client, "task.create", Param("name", "Secret errand"));
  Open(*client, Url("/title1.html"));
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, NothingOfASessionIsSaved) {
  const std::string saved = base::WriteJson(local_state()->GetPreferenceValues(
                                                PrefService::INCLUDE_DEFAULTS))
                                .value_or("");
  ASSERT_FALSE(saved.empty());
  EXPECT_EQ(std::string::npos, saved.find("Secret errand"));
  EXPECT_EQ(std::string::npos, saved.find("Agent: "));
  EXPECT_EQ(std::string::npos, saved.find("local-agent:"));
}

}  // namespace
}  // namespace cloud_chrome::local_agent
