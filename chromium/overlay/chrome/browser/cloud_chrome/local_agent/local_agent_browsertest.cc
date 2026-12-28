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
#include "base/scoped_environment_variable_override.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/test/bind.h"
#include "base/test/run_until.h"
#include "base/test/test_future.h"
#include "base/threading/thread_restrictions.h"
#include "build/build_config.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_helper.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_service.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_service_factory.h"
#if BUILDFLAG(IS_LINUX)
#include "chrome/browser/cloud_chrome/machines/machine_host.h"
#endif
#include "chrome/browser/cloud_chrome/machines/machine_pairing.h"
#include "chrome/browser/cloud_chrome/machines/machine_program_for_testing.h"
#include "chrome/browser/cloud_chrome/machines/machine_registry.h"
#include "chrome/browser/cloud_chrome/machines/scoped_loopback_machines_for_testing.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_browsertest_base.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_control_service.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_control_session.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_service.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_test_client.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "chrome/browser/cloud_chrome/spaces/space_window_switcher.h"
#include "chrome/browser/content_settings/host_content_settings_map_factory.h"
#include "chrome/browser/external_protocol/external_protocol_handler.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "components/keep_alive_registry/keep_alive_types.h"
#include "components/keep_alive_registry/scoped_keep_alive.h"
#include "chrome/browser/ui/tabs/tab_model.h"
#include "third_party/blink/public/common/input/web_mouse_event.h"
#include "ui/events/keycodes/dom/dom_key.h"
#include "chrome/browser/global_features.h"
#include "chrome/browser/prefs/session_startup_pref.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/keep_alive/profile_keep_alive_types.h"
#include "chrome/browser/profiles/keep_alive/scoped_profile_keep_alive.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/profiles/nuke_profile_directory_utils.h"
#include "chrome/browser/profiles/profile_manager_observer.h"
#include "chrome/browser/profiles/profile_test_util.h"
#include "chrome/browser/profiles/profile_window.h"
#include "chrome/browser/profiles/profiles_state.h"
#include "chrome/browser/ui/browser_init_state.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/startup/startup_browser_creator.h"
#include "chrome/browser/ui/startup/startup_types.h"
#include "chrome/browser/ui/sync/browser_synced_window_delegate.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/cloud_chrome/onboarding_window.h"
#include "chrome/common/chrome_switches.h"
#include "chrome/common/pref_names.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "chrome/test/base/ui_test_utils.h"
#include "components/content_settings/core/browser/host_content_settings_map.h"
#include "components/content_settings/core/common/content_settings.h"
#include "components/content_settings/core/common/content_settings_types.h"
#include "components/download/public/common/download_item.h"
#include "components/prefs/pref_service.h"
#include "components/prefs/scoped_user_pref_update.h"
#include "components/performance_manager/public/decorators/page_live_state_decorator.h"
#include "chrome/browser/ui/tabs/public/tab_dialog_manager.h"
#include "components/tabs/public/tab_interface.h"
#include "third_party/blink/public/common/input/web_mouse_event.h"
#include "ui/gfx/geometry/point_conversions.h"
#include "content/public/browser/download_manager.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "content/public/test/hit_test_region_observer.h"
#include "content/public/test/download_test_observer.h"
#include "net/dns/mock_host_resolver.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "net/test/embedded_test_server/http_request.h"
#include "net/test/embedded_test_server/http_response.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/base/base_window.h"
#include "ui/base/window_open_disposition.h"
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

// Stands in for the programs other than the browser: counts what pages ask it
// to open, and opens nothing.
class AlwaysBlockingHandler : public ExternalProtocolHandler::Delegate {
 public:
  AlwaysBlockingHandler() {
    ExternalProtocolHandler::SetDelegateForTesting(this);
  }
  ~AlwaysBlockingHandler() override {
    ExternalProtocolHandler::SetDelegateForTesting(nullptr);
  }
  int asked() const { return asked_; }

  scoped_refptr<shell_integration::DefaultSchemeClientWorker> CreateShellWorker(
      const GURL& url) override {
    NOTREACHED();
  }
  ExternalProtocolHandler::BlockState GetBlockState(const std::string& scheme,
                                                    Profile* profile) override {
    ++asked_;
    return ExternalProtocolHandler::BLOCK;
  }
  void BlockRequest() override {}
  void RunExternalProtocolDialog(
      const GURL& url,
      content::WebContents* web_contents,
      ::ui::PageTransition page_transition,
      bool has_user_gesture,
      const std::optional<url::Origin>& initiating_origin,
      const std::u16string& program_name) override {
    NOTREACHED();
  }
  void LaunchUrlWithoutSecurityCheck(
      const GURL& url,
      content::WebContents* web_contents) override {
    NOTREACHED();
  }
  void FinishedProcessingCheck() override {}

 private:
  int asked_ = 0;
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

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, MobileRejectsAgentToken) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(client);
  EXPECT_EQ(403, Post(*client, "/local/v1/mobile", R"({"op":"status"})").status);
  EXPECT_EQ(403, Post(*client, "/local/v1/mobile",
                      R"({"op":"allow","id":"ask-1"})").status);
  EXPECT_EQ(1u, service()->connected_agents());
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, MobileCompanionScope) {
  base::ScopedEnvironmentVariableOverride digest(
      "CLOUDCHROMIUM_MOBILE_SHA256",
      "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb");
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(client);
  Client phone;
  phone.token = std::string(64, 'a');
  const std::string route = "/local/v1/mobile";
  auto response = Post(phone, route, R"({"op":"status"})");
  ASSERT_EQ(200, response.status);
  EXPECT_EQ(std::string::npos, response.body.find(client->token));
  EXPECT_EQ(400, Post(phone, route, R"({"op":"allow","id":"old"})").status);
  EXPECT_EQ(400, Post(phone, route, R"({"op":"commands"})").status);
  EXPECT_EQ(401, Post(phone, "/product/commands", "{}").status);
}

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

// The agent's Space is made, used and left without ever being on screen.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, NeverShowsTheSpace) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client, "Read the news"));
  BrowserWindowInterface* window = AgentWindow();
  EXPECT_EQ(u"Read the news", switcher()->GetName(window));
  EXPECT_TRUE(switcher()->WasOpenedHidden(window));
  EXPECT_TRUE(space_service()->IsAgentOnly(window));
  EXPECT_FALSE(window->GetWindow()->IsVisible());
  // Its tabs are not part of what the person's other devices see.
  EXPECT_FALSE(BrowserSyncedWindowDelegate::From(window)->ShouldSync());
  EXPECT_TRUE(BrowserSyncedWindowDelegate::From(browser())->ShouldSync());

  const std::string page = Open(*client, Url("/size"));
  ASSERT_TRUE(Committed(Url("/size")));
  // Its pages run and have the size the person would see.
  content::WebContents* contents = AgentContents();
  EXPECT_EQ("visible",
            content::EvalJs(contents, "document.visibilityState"));
  EXPECT_TRUE(content::EvalJs(contents,
                              "new Promise(done => requestAnimationFrame("
                              "() => requestAnimationFrame(() => done(true))))")
                  .ExtractBool());
  EXPECT_EQ(content::EvalJs(browser()->GetTabStripModel()
                                ->GetActiveWebContents(),
                            "window.innerWidth")
                .ExtractInt(),
            content::EvalJs(contents, "window.innerWidth").ExtractInt());
  EXPECT_GT(content::EvalJs(contents, "window.innerHeight").ExtractInt(), 200);
  // A lazy image far down the page is not waited for, one on screen loads.
  EXPECT_EQ("applied", Field(Run(*client, "page.wait_for",
                                 Param("condition", "text:image loaded"), page),
                             "status"));
  for (int i = 0; i < 4; ++i) {
    Snapshot(*client, page);
  }
  Open(*client, Url("/title2.html"));
  EXPECT_FALSE(window->GetWindow()->IsVisible());
  EXPECT_EQ(browser(), switcher()->visible_space());
  // The overview has a picture of it.
  switcher()->SetThumbnailRefreshIntervalForTesting(base::Milliseconds(100));
  EXPECT_TRUE(base::test::RunUntil(
      [&] { return !switcher()->GetThumbnail(window).isNull(); }));
  EXPECT_FALSE(window->GetWindow()->IsVisible());
  const gfx::Rect frame = browser()->GetWindow()->GetBounds();

  // Once the person has seen it, it is one of their windows too.
  Bar(*client)->Takeover();
  WaitForPhase(*client, agent_control::Phase::kPerson);
  switcher()->SwitchTo(window);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return switcher()->visible_space() == window; }));
  EXPECT_FALSE(space_service()->IsAgentOnly(window));
  EXPECT_EQ(frame, window->GetWindow()->GetBounds());
}

// A Space of the person's that is made hidden, as the welcome guide does, is
// not taken for an agent's: session restore keeps it.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, HiddenSpaceOfThePersonStaysTheirs) {
  base::test::TestFuture<BrowserWindowInterface*> made;
  switcher()->CreateSpace(browser()->GetProfile(), made.GetCallback(),
                          {.show = false});
  BrowserWindowInterface* window = made.Get();
  ASSERT_TRUE(window);
  EXPECT_FALSE(window->GetWindow()->IsVisible());
  EXPECT_FALSE(switcher()->WasOpenedHidden(window));
  EXPECT_FALSE(space_service()->IsAgentOnly(window));
  EXPECT_FALSE(BrowserInitState::From(window)->omit_from_session_restore());
}

// What a page can do by itself does not put the Space on screen.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, PagesCannotShowTheSpace) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  BrowserWindowInterface* window = AgentWindow();
  Open(*client, Url("/title1.html"));
  ASSERT_TRUE(Committed(Url("/title1.html")));
  const size_t windows = GlobalBrowserCollection::GetInstance()->GetSize();
  for (const char* script :
       {"window.focus()", "window.open('/title2.html', '_blank', 'popup')",
        "setTimeout(() => print(), 0)",
        "Notification.requestPermission()",
        "navigator.geolocation.getCurrentPosition(() => {})",
        "document.body.innerHTML = '<input type=file>';"
        "document.querySelector('input').click()",
        "onbeforeunload = () => 'stay'", "setTimeout(() => alert('a'), 0)"}) {
    SCOPED_TRACE(script);
    ASSERT_TRUE(content::ExecJs(AgentContents(), script,
                                content::EXECUTE_SCRIPT_NO_USER_GESTURE |
                                    content::EXECUTE_SCRIPT_NO_RESOLVE_PROMISES));
    base::RunLoop run_loop;
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, run_loop.QuitClosure(), base::Milliseconds(500));
    run_loop.Run();
    EXPECT_FALSE(window->GetWindow()->IsVisible());
    EXPECT_EQ(browser(), switcher()->visible_space());
    EXPECT_EQ(windows, GlobalBrowserCollection::GetInstance()->GetSize());
  }
  // A site that asks for a sign-in.
  Open(*client, Url("/signin"));
  content::RunAllTasksUntilIdle();
  EXPECT_FALSE(window->GetWindow()->IsVisible());
  EXPECT_EQ(browser(), switcher()->visible_space());
}

// Where the person allows a site its popups, as they may in their own profile,
// a page of an agent's Space that is not on screen still opens nothing.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, AllowedPopupsStayOffScreen) {
  TurnOn();
  Allow(browser()->GetProfile()->GetPath(), true);
  HostContentSettingsMapFactory::GetForProfile(browser()->GetProfile())
      ->SetDefaultContentSetting(ContentSettingsType::POPUPS,
                                 CONTENT_SETTING_ALLOW);
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  BrowserWindowInterface* window = AgentWindow();
  Open(*client, Url("/title1.html"));
  ASSERT_TRUE(Committed(Url("/title1.html")));
  content::WebContents* contents = AgentContents();
  for (const char* script :
       {"window.open('/title2.html')",
        "window.open('/title2.html', '_blank', 'popup,width=300,height=300')"}) {
    SCOPED_TRACE(script);
    ASSERT_TRUE(content::ExecJs(contents, script,
                                content::EXECUTE_SCRIPT_NO_USER_GESTURE));
    base::RunLoop run_loop;
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, run_loop.QuitClosure(), base::Seconds(1));
    run_loop.Run();
    EXPECT_FALSE(window->GetWindow()->IsVisible());
    EXPECT_EQ(browser(), switcher()->visible_space());
    EXPECT_EQ(2u, GlobalBrowserCollection::GetInstance()->GetSize());
    EXPECT_EQ(1, window->GetTabStripModel()->count());
  }
}

// The same name, however it is written, goes on in the same Space.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, SameNameContinues) {
  TurnOn();
  auto client = Connect();
  base::DictValue made = OpenSpace(*client, "Plan the Trip");
  EXPECT_EQ(false, made.FindBool("continued"));
  EXPECT_EQ(false, made.FindBool("waitingForPerson"));
  EXPECT_EQ("empty", Field(made, "profile.kind"));
  EXPECT_EQ("browser", Field(made, "profileChosenBy"));
  const std::string space = client->space_id;
  BrowserWindowInterface* window = AgentWindow();
  const std::string page = Open(*client, Url("/title1.html"));
  ASSERT_TRUE(Committed(Url("/title1.html")));
  const std::string task = CreateTask(*client);

  auto other = Connect();
  const TestResponse in_use = RequestSpace(*other, "plan the trip");
  EXPECT_EQ(409, in_use.status);
  EXPECT_EQ("NAME_IN_USE", ErrorCode(in_use));
  Leave(*client);
  // The person renames the Space; the agent's name stays.
  switcher()->SetName(window, u"Mine now");

  base::DictValue again = OpenSpace(*other, "PLAN THE TRIP");
  EXPECT_EQ(true, again.FindBool("continued"));
  EXPECT_EQ(false, again.FindBool("waitingForPerson"));
  EXPECT_EQ("space", Field(again, "profileChosenBy"));
  EXPECT_EQ("Plan the Trip", Field(again, "name"));
  EXPECT_EQ(space, other->space_id);
  EXPECT_EQ(window, WindowOf(space));
  EXPECT_EQ(u"Mine now", switcher()->GetName(window));
  EXPECT_EQ(std::vector<std::string>{page}, ListedPages(*other));
  // It looks before it acts, with a task of its own.
  EXPECT_EQ("snapshot_required",
            Field(Run(*other, "page.goto", Param("url", Url("/title2.html")),
                      page),
                  "refusal.reason"));
  EXPECT_EQ("applied", Field(Snapshot(*other, page), "status"));
  EXPECT_NE(task, CreateTask(*other));
}

// A Space the person has used, or stopped, waits for Hand back.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, UsedSpaceWaitsForHandBack) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client, "Errand"));
  Open(*client, Url("/title1.html"));
  ASSERT_TRUE(Committed(Url("/title1.html")));
  BrowserWindowInterface* window = AgentWindow();
  Leave(*client);
  content::WebContents* contents =
      window->GetTabStripModel()->GetActiveWebContents();
  ASSERT_TRUE(content::NavigateToURL(
      contents, embedded_test_server()->GetURL("/title2.html")));

  client = Connect();
  base::DictValue space = OpenSpace(*client, "Errand");
  EXPECT_EQ(true, space.FindBool("continued"));
  EXPECT_EQ(true, space.FindBool("waitingForPerson"));
  EXPECT_EQ("human", Field(space, "lease.holder"));
  EXPECT_EQ(agent_control::Phase::kPerson, Bar(*client)->phase());
  EXPECT_EQ("person_in_control",
            Field(Run(*client, "pages.list"), "refusal.reason"));
  // The task may be made while it waits.
  EXPECT_FALSE(CreateTask(*client).empty());
  EXPECT_EQ(NeedsPerson::kContinue,
            service()->GetAgentSpace(client->space_id)->needs);
  Bar(*client)->HandBack();
  WaitForPhase(*client, agent_control::Phase::kHandedBack);
  EXPECT_EQ(NeedsPerson::kNone,
            service()->GetAgentSpace(client->space_id)->needs);

  // Stop: the next one waits too.
  Bar(*client)->Stop();
  EXPECT_EQ("stopped_by_user", EndReason(*client));
  client = Connect();
  space = OpenSpace(*client, "Errand");
  EXPECT_EQ(true, space.FindBool("waitingForPerson"));
}

// Tabs the person opens stay theirs until they hand back.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, PersonsTabsAreLearnedAtHandBack) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client, "Tabs"));
  const std::string page = Open(*client, Url("/title1.html"));
  ASSERT_TRUE(Committed(Url("/title1.html")));
  BrowserWindowInterface* window = AgentWindow();
  Leave(*client);
  ASSERT_TRUE(ui_test_utils::NavigateToURLWithDisposition(
      window, embedded_test_server()->GetURL("/late"),
      ::ui::mojom::WindowOpenDisposition::kNewForegroundTab,
      ui_test_utils::BROWSER_TEST_WAIT_FOR_LOAD_STOP));
  client = Connect();
  OpenSpace(*client, "Tabs");
  Bar(*client)->HandBack();
  WaitForPhase(*client, agent_control::Phase::kHandedBack);
  RefreshEpoch(*client);
  EXPECT_EQ(2u, ListedPages(*client).size());
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, PeekKeepsSource) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      browser(), embedded_test_server()->GetURL("/late")));
  auto* model = browser()->GetTabStripModel();
  auto* source = model->GetActiveWebContents();
  const int count = model->count();
  ASSERT_TRUE(content::ExecJs(source, "document.querySelector('a').id='link'"));
  content::SimulateEndOfPaintHoldingOnPrimaryMainFrame(source);
  content::SimulateMouseClickAt(
      source, blink::WebInputEvent::kShiftKey, blink::WebMouseEvent::Button::kLeft,
      gfx::ToRoundedPoint(content::GetCenterCoordinatesOfElementWithId(
          source, "link")));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return !model->GetActiveTab()->CanShowModalUI(); }));
  EXPECT_EQ(count, model->count());
  tabs::TabDialogManager::From(model->GetActiveTab())->CloseDialog();
  EXPECT_TRUE(model->GetActiveTab()->CanShowModalUI());
  EXPECT_EQ(source, model->GetActiveWebContents());
  EXPECT_EQ("/late", source->GetLastCommittedURL().path());
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, AltShiftOpensBeside) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      browser(), embedded_test_server()->GetURL("/late")));
  auto* model = browser()->GetTabStripModel();
  auto* source = model->GetActiveWebContents();
  const int count = model->count();
  ASSERT_TRUE(content::ExecJs(source, "document.querySelector('a').id='link'"));
  content::SimulateEndOfPaintHoldingOnPrimaryMainFrame(source);
  content::SimulateMouseClickAt(
      source, blink::WebInputEvent::kShiftKey | blink::WebInputEvent::kAltKey,
      blink::WebMouseEvent::Button::kLeft,
      gfx::ToRoundedPoint(content::GetCenterCoordinatesOfElementWithId(
          source, "link")));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return model->GetActiveTab()->IsSplit(); }));
  EXPECT_EQ(count + 1, model->count());
  EXPECT_EQ("/late", source->GetLastCommittedURL().path());
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, ProtectsOnlyDuringTask) {
  using State = performance_manager::PageLiveStateDecorator;
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client, "Memory"));
  auto first = AgentContents()->GetWeakPtr();
  ASSERT_TRUE(State::HasAgentTask(first.get()));
  State::SetIsAutoDiscardable(first.get(), false);
  ASSERT_TRUE(ui_test_utils::NavigateToURLWithDisposition(
      AgentWindow(), embedded_test_server()->GetURL("/late"),
      ::ui::mojom::WindowOpenDisposition::kNewForegroundTab,
      ui_test_utils::BROWSER_TEST_WAIT_FOR_LOAD_STOP));
  auto second = AgentContents()->GetWeakPtr();
  ASSERT_NE(first.get(), second.get());
  EXPECT_TRUE(State::HasAgentTask(second.get()));
  Bar(*client)->Takeover();
  EXPECT_TRUE(State::HasAgentTask(first.get()));
  Bar(*client)->Stop();
  EXPECT_EQ("stopped_by_user", EndReason(*client));
  ASSERT_TRUE(first);
  ASSERT_TRUE(second);
  EXPECT_FALSE(State::HasAgentTask(first.get()));
  EXPECT_FALSE(State::HasAgentTask(second.get()));
  EXPECT_FALSE(State::IsAutoDiscardable(first.get()));
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, NamesAreRequired) {
  TurnOn();
  auto client = Connect();
  for (const std::string& body :
       {std::string("{}"), std::string(R"({"name":"  "})"),
        base::StrCat({R"({"name":")", std::string(81, 'a'), R"("})"})}) {
    const TestResponse response =
        Post(*client, "/product/spaces/create", body);
    EXPECT_EQ(400, response.status) << body;
    EXPECT_EQ("INVALID_NAME", ErrorCode(response)) << body;
  }
  ASSERT_TRUE(CreateSpace(*client, "Right name"));
  EXPECT_EQ("INVALID_ARGUMENT",
            Field(Run(*client, "task.create", Param("name", "Other name")),
                  "errorCode"));
  EXPECT_EQ("INVALID_ARGUMENT",
            Field(Run(*client, "task.create"), "errorCode"));
  EXPECT_FALSE(CreateTask(*client).empty());
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, InterruptSaysWhy) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  const std::string task = CreateTask(*client);
  service()->ClearActivity();
  const base::DictValue paused =
      Run(*client, "task.interrupt",
          Param("reason", "Please sign in\nto the shop"), "", task);
  EXPECT_EQ("applied", Field(paused, "status")) << Text(paused);
  ASSERT_EQ(1u, service()->activity().size());
  EXPECT_EQ(u"asked for your help", service()->activity().back().what);
  WaitForPhase(*client, agent_control::Phase::kPerson);
  const auto state = service()->GetAgentSpace(client->space_id);
  EXPECT_EQ(NeedsPerson::kAsked, state->needs);
  EXPECT_FALSE(state->reason.empty());
  const base::DictValue view =
      Post(*client, "/product/control/view",
           base::StrCat({R"({"spaceId":")", client->space_id, R"("})"}))
          .Dict();
  EXPECT_EQ("asked", Field(view, "controlView.waitingForPerson"))
      << Text(view);
  Leave(*client);
  EXPECT_EQ(NeedsPerson::kNone,
            service()->GetAgentSpace(state->space_id)->needs);
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, TooManySpaces) {
  TurnOn();
  for (size_t i = 0; i < LocalAgentService::kMaxAgentSpaces; ++i) {
    auto client = Connect();
    ASSERT_TRUE(CreateSpace(*client));
    Leave(*client);
  }
  auto client = Connect();
  const TestResponse refused = RequestSpace(*client, "One more");
  EXPECT_EQ("TOO_MANY_SPACES", ErrorCode(refused)) << refused.body;
  // An open one can still be gone on with.
  EXPECT_EQ(true, OpenSpace(*client, "Task 1").FindBool("continued"));
}

// In the person's own profile, with what they once allowed the site: nothing
// is downloaded, used or started from a Space no one has looked at, whether the
// agent still holds it, has finished, has left or waits for the person. Once
// they have it, all of it works.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest,
                       NothingIsSavedOrGrantedUnseen) {
  Profile* profile = browser()->GetProfile();
  const GURL origin = embedded_test_server()->GetURL("/title1.html");
  HostContentSettingsMapFactory::GetForProfile(profile)
      ->SetContentSettingDefaultScope(origin, origin,
                                      ContentSettingsType::GEOLOCATION,
                                      CONTENT_SETTING_ALLOW);
  TurnOn();
  Allow(profile->GetPath(), true);
  auto grant = [](content::WebContents* contents) {
    return content::EvalJs(
               contents,
               "navigator.permissions.query({name: 'geolocation'})"
               ".then(status => status.state)")
        .ExtractString();
  };
  auto download = [](content::WebContents* contents) {
    return content::ExecJs(
        contents,
        "const a = document.createElement('a'); a.href = '/title2.html';"
        "a.download = 'got.html'; document.body.append(a); a.click();");
  };
  auto downloads = [&] {
    content::DownloadManager::DownloadVector items;
    profile->GetDownloadManager()->GetAllDownloads(&items);
    return items.size();
  };
  AlwaysBlockingHandler handler;
  auto launch = [](content::WebContents* contents) {
    return content::ExecJs(contents, "location.href = 'myapp://join'");
  };

  std::vector<BrowserWindowInterface*> windows;
  std::vector<std::unique_ptr<Client>> clients;
  for (const char* how : {"holds", "finished", "left", "asks"}) {
    SCOPED_TRACE(how);
    auto client = Connect();
    ASSERT_TRUE(CreateSpace(*client, how));
    const std::string task = CreateTask(*client);
    BrowserWindowInterface* window = WindowOf(client->space_id);
    ASSERT_EQ(profile, window->GetProfile());
    Open(*client, origin.spec());
    content::WebContents* contents =
        window->GetTabStripModel()->GetActiveWebContents();
    ASSERT_TRUE(base::test::RunUntil([&] {
      return contents->GetLastCommittedURL() == origin &&
             !contents->IsLoading();
    }));
    if (how == std::string("finished")) {
      Run(*client, "task.finish", base::DictValue(), "", task);
      EXPECT_EQ("task_finished", EndReason(*client));
    } else if (how == std::string("left")) {
      Leave(*client);
    } else if (how == std::string("asks")) {
      Run(*client, "task.interrupt", base::DictValue(), "", task);
      WaitForPhase(*client, agent_control::Phase::kPerson);
    }
    EXPECT_TRUE(spaces::SpaceBrowserService::IsAgentHeldContents(contents));
    EXPECT_EQ("denied", grant(contents));
    ASSERT_TRUE(download(contents));
    ASSERT_TRUE(launch(contents));
    base::RunLoop run_loop;
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, run_loop.QuitClosure(), base::Seconds(1));
    run_loop.Run();
    EXPECT_EQ(0u, downloads());
    EXPECT_EQ(0, handler.asked());
    windows.push_back(window);
    clients.push_back(std::move(client));
  }

  // The person opens one and takes it over: the same page may do all of it.
  switcher()->SwitchTo(windows.front());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return switcher()->visible_space() == windows.front(); }));
  Bar(*clients.front())->Takeover();
  WaitForPhase(*clients.front(), agent_control::Phase::kPerson);
  content::WebContents* contents =
      windows.front()->GetTabStripModel()->GetActiveWebContents();
  EXPECT_FALSE(spaces::SpaceBrowserService::IsAgentHeldContents(contents));
  ASSERT_TRUE(content::NavigateToURLFromRenderer(contents, origin));
  EXPECT_EQ("granted", grant(contents));
  content::DownloadTestObserverTerminal finished(
      profile->GetDownloadManager(), 1,
      content::DownloadTestObserver::ON_DANGEROUS_DOWNLOAD_FAIL);
  ASSERT_TRUE(download(contents));
  finished.WaitForFinished();
  EXPECT_EQ(1u, downloads());
  ASSERT_TRUE(launch(contents));
  EXPECT_TRUE(base::test::RunUntil([&] { return handler.asked() == 1; }));
}

// The agent's own empty profile saves nothing either, also once taken over.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, EmptyProfileSavesNothing) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  Open(*client, Url("/title1.html"));
  ASSERT_TRUE(Committed(Url("/title1.html")));
  EXPECT_EQ("denied", content::EvalJs(AgentContents(),
                                      "Notification.requestPermission()"));
}

// A policy of the profile's that arrives while an agent works there ends it.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, ProfilePolicyEndsItsSessions) {
  TurnOn();
  Allow(browser()->GetProfile()->GetPath(), true);
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client, "Managed"));
  browser()->GetProfile()->GetPrefs()->SetInteger(prefs::kDevToolsAvailability,
                                                  2);
  EXPECT_EQ("sharing_changed", EndReason(*client));
  EXPECT_TRUE(Profiles().empty());
}

// Turning the switch off stops a command that is running, and also reaches a
// session whose Space the person has taken.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, SwitchOffStopsWhatRuns) {
  const base::FilePath path = browser()->GetProfile()->GetPath();
  TurnOn();
  Allow(path, true);
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client, "Busy"));
  const std::string page = Open(*client, Url("/title1.html"));
  ASSERT_TRUE(Committed(Url("/title1.html")));
  content::WebContents* contents = AgentContents();
  TestConnection going(service()->socket_path());
  going.Send(BuildRequest(
      "POST", "/product/commands", client->token,
      Envelope(*client, "page.goto", Param("url", Url("/hang")), page)));
  ASSERT_TRUE(base::test::RunUntil([&] { return contents->IsLoading(); }));
  Allow(path, false);
  EXPECT_EQ(401, OffThread([&] { return going.ReadResponse(); }).status);
  EXPECT_EQ("sharing_changed", EndReason(*client));
  EXPECT_TRUE(base::test::RunUntil([&] { return !contents->IsLoading(); }));

  Allow(path, true);
  auto taken = Connect();
  ASSERT_TRUE(CreateSpace(*taken, "Taken"));
  Bar(*taken)->Takeover();
  WaitForPhase(*taken, agent_control::Phase::kPerson);
  Allow(path, false);
  EXPECT_EQ("sharing_changed", EndReason(*taken));
}

// A press, a key or a touch in a page is use; scrolling is not.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, InputInAnIdleSpaceIsUse) {
  TurnOn();
  int number = 0;
  auto waits = [&](auto&& input) {
    const std::string name = "Input " + base::NumberToString(++number);
    auto client = Connect();
    EXPECT_TRUE(CreateSpace(*client, name));
    BrowserWindowInterface* window = WindowOf(client->space_id);
    Open(*client, Url("/title1.html"));
    content::WebContents* contents =
        window->GetTabStripModel()->GetActiveWebContents();
    EXPECT_TRUE(base::test::RunUntil([&] {
      return contents->GetLastCommittedURL().spec() == Url("/title1.html") &&
             !contents->IsLoading();
    }));
    Leave(*client);
    switcher()->SwitchTo(window);
    EXPECT_TRUE(base::test::RunUntil(
        [&] { return switcher()->visible_space() == window; }));
    content::WaitForHitTestData(contents->GetPrimaryMainFrame());
    input(contents);
    content::RunAllTasksUntilIdle();
    auto next = Connect();
    const bool waiting =
        OpenSpace(*next, name).FindBool("waitingForPerson").value_or(false);
    Leave(*next);
    switcher()->SwitchTo(browser());
    return waiting;
  };
  EXPECT_FALSE(waits([](content::WebContents* contents) {
    content::SimulateGestureScrollSequence(contents, gfx::Point(20, 20),
                                           gfx::Vector2dF(0, -20));
  }));
  EXPECT_TRUE(waits([](content::WebContents* contents) {
    content::SimulateMouseClickAt(contents, 0,
                                  blink::WebMouseEvent::Button::kLeft,
                                  gfx::Point(20, 20));
  }));
  EXPECT_TRUE(waits([](content::WebContents* contents) {
    content::SimulateKeyPress(contents, ::ui::DomKey::FromCharacter('a'),
                              ::ui::DomCode::US_A, ::ui::VKEY_A, false, false,
                              false, false);
  }));
  EXPECT_TRUE(waits([](content::WebContents* contents) {
    content::SimulateTouchEventAt(contents, ::ui::EventType::kTouchPressed,
                                  gfx::Point(20, 20));
  }));
}

// A tab that leaves the agent's Space is not the agent's again by coming back.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, ATabMovedOutStaysOut) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client, "Tabs"));
  const std::string page = Open(*client, Url("/title1.html"));
  ASSERT_TRUE(Committed(Url("/title1.html")));
  const std::string other = Open(*client, Url("/title2.html"));
  ASSERT_TRUE(Committed(Url("/title2.html")));
  ASSERT_EQ(2u, ListedPages(*client).size());
  TabStripModel* agents = AgentWindow()->GetTabStripModel();
  TabStripModel* mine = browser()->GetTabStripModel();
  ASSERT_EQ(2, agents->count());
  // To a window of the person's and back.
  std::unique_ptr<tabs::TabModel> tab = agents->DetachTabAtForInsertion(0);
  mine->InsertDetachedTabAt(mine->count(), std::move(tab), AddTabTypes::ADD_NONE);
  tab = mine->DetachTabAtForInsertion(mine->count() - 1);
  agents->InsertDetachedTabAt(0, std::move(tab), AddTabTypes::ADD_NONE);
  EXPECT_EQ(std::vector<std::string>{other}, ListedPages(*client));
  EXPECT_EQ("failed", Field(Snapshot(*client, page), "status"));

  // Hand back gives it again.
  Bar(*client)->Takeover();
  WaitForPhase(*client, agent_control::Phase::kPerson);
  Bar(*client)->HandBack();
  WaitForPhase(*client, agent_control::Phase::kHandedBack);
  RefreshEpoch(*client);
  EXPECT_EQ(2u, ListedPages(*client).size());
}

// The person's page in the tab the Space opened with is not loaded over.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, TheFirstTabThePersonUsedStays) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client, "Sign in"));
  Bar(*client)->Takeover();
  WaitForPhase(*client, agent_control::Phase::kPerson);
  ASSERT_TRUE(content::NavigateToURL(AgentContents(),
                                     GURL(Url("/title1.html"))));
  Bar(*client)->HandBack();
  WaitForPhase(*client, agent_control::Phase::kHandedBack);
  RefreshEpoch(*client);
  const std::vector<std::string> theirs = ListedPages(*client);
  ASSERT_EQ(1u, theirs.size());
  ASSERT_EQ("applied", Field(Snapshot(*client, theirs[0]), "status"));
  Open(*client, Url("/title2.html"));
  ASSERT_TRUE(Committed(Url("/title2.html")));
  EXPECT_EQ(2u, ListedPages(*client).size());
}

#if !BUILDFLAG(IS_MAC)
// The person closes their last window while the profile asked for loads: no
// Space of an agent's opens with nothing of theirs beside it.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, NoWindowLeftWhileLoading) {
  TurnOn();
  auto client = Connect();
  ScopedKeepAlive keep_alive(KeepAliveOrigin::BROWSER,
                             KeepAliveRestartOption::DISABLED);
  // The agent's own profile is made on demand.
  class Closer : public ProfileManagerObserver {
   public:
    explicit Closer(BrowserWindowInterface* window) : window_(window) {
      g_browser_process->profile_manager()->AddObserver(this);
    }
    ~Closer() override {
      g_browser_process->profile_manager()->RemoveObserver(this);
    }
    void OnProfileCreationStarted(Profile* profile) override {
      if (window_) {
        std::exchange(window_, nullptr)->GetWindow()->Close();
      }
    }

   private:
    raw_ptr<BrowserWindowInterface> window_;
  };
  Profile* profile = browser()->GetProfile();
  ScopedProfileKeepAlive keep_profile(profile,
                                      ProfileKeepAliveOrigin::kBrowserWindow);
  Closer closer(browser());
  const TestResponse response = RequestSpace(*client, "Nobody there");
  EXPECT_EQ("NO_WINDOW", ErrorCode(response)) << response.body;
  EXPECT_TRUE(base::test::RunUntil(
      [&] { return GlobalBrowserCollection::GetInstance()->GetSize() == 0u; }));
  // Releasing the last keep-alive outside a run loop is a crash of the test's
  // own, so a window takes over from it.
  CreateBrowser(profile);
}
#endif

// A password the person typed is not part of what the agent reads.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, PasswordsAreNotRead) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  const std::string page = Open(*client, Url("/title1.html"));
  ASSERT_TRUE(Committed(Url("/title1.html")));
  ASSERT_TRUE(content::ExecJs(
      AgentContents(),
      "document.body.innerHTML = '<input type=password aria-label=Secret>';"
      "document.querySelector('input').value = 'hunter2hunter2';"));
  const base::DictValue look = Snapshot(*client, page);
  EXPECT_NE(std::string::npos, Text(look).find("Secret")) << Text(look);
  EXPECT_EQ(std::string::npos, Text(look).find("hunter2")) << Text(look);
  // Nor the dots, which would say how long it is.
  EXPECT_EQ(std::string::npos, Text(look).find("\u2022")) << Text(look);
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

  const base::FilePath mine = browser()->GetProfile()->GetPath();
  EXPECT_TRUE(Profiles().empty());
  auto client = Connect();
  const std::string my_name = base::UTF16ToUTF8(Entry(mine)->GetName());
  TestResponse refused = RequestSpace(*client, "Mail",
                                      Param("profile", my_name));
  EXPECT_EQ(409, refused.status);
  EXPECT_EQ("PROFILE_NOT_AVAILABLE", ErrorCode(refused)) << refused.body;
  EXPECT_EQ("PROFILE_NOT_AVAILABLE",
            ErrorCode(RequestSpace(*client, "Mail",
                                   Param("profile", "Nothing Here"))));
  EXPECT_FALSE(AgentWindow());

  // The only profile that is on is the one used.
  Allow(mine, true);
  const base::ListValue profiles = Profiles();
  ASSERT_EQ(1u, profiles.size());
  const std::string id = Field(profiles[0].GetDict(), "id");
  EXPECT_TRUE(id.starts_with("p-")) << id;
  EXPECT_EQ(true, profiles[0].GetDict().FindBool("isDefault"));
  base::DictValue space = OpenSpace(*client, "Mail");
  EXPECT_EQ("shared", Field(space, "profile.kind"));
  EXPECT_EQ(id, Field(space, "profile.id"));
  EXPECT_EQ(browser()->GetProfile(), AgentWindow()->GetProfile());
  const std::string page = Open(*client, Url("/echoheader?Cookie"));
  EXPECT_NE(std::string::npos, Text(Snapshot(*client, page)).find("mine=1"));
  // The user's own tabs are not the agent's to see.
  EXPECT_EQ(std::vector<std::string>{page}, ListedPages(*client));

  // An empty profile when asked for, and not for a name open elsewhere.
  auto other = Connect();
  base::DictValue empty = OpenSpace(
      *other, "Alone", base::DictValue().Set("emptyProfile", true));
  EXPECT_EQ("empty", Field(empty, "profile.kind"));
  EXPECT_EQ("agent", Field(empty, "profileChosenBy"));
  Leave(*other);
  other = Connect();
  EXPECT_EQ("NAME_IN_OTHER_PROFILE",
            ErrorCode(RequestSpace(*other, "Alone", Param("profile", id))));

  Allow(mine, false);
  EXPECT_EQ("sharing_changed", EndReason(*client));
  client = Connect();
  EXPECT_EQ("NAME_NOT_AVAILABLE",
            ErrorCode(RequestSpace(*client, "Mail")));
  // On again: the Space waits for the person.
  Allow(mine, true);
  EXPECT_EQ(true,
            OpenSpace(*client, "Mail").FindBool("waitingForPerson"));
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
  switcher()->SwitchTo(window);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return switcher()->visible_space() == window; }));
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
  EXPECT_EQ(401, RequestSpace(*client, "Again").status);
  EXPECT_EQ(2u, switcher()->GetSpaces().size());
  EXPECT_FALSE(space_service()->IsLocalAgentSpace(client->space_id));

  // Another session's Space is out of reach.
  auto first = Connect();
  auto second = Connect();
  ASSERT_TRUE(CreateSpace(*first, "Read news"));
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

// Also one whose agent has left, which no one has looked at.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, LastUserWindowTakesIdleSpaces) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  Leave(*client);
  CloseBrowserAsynchronously(browser());
  EXPECT_TRUE(base::test::RunUntil(
      [&] { return GlobalBrowserCollection::GetInstance()->GetSize() == 0u; }));
}
#endif

// Settings > Labs > Local agents: the switch, the status, a switch for each
// profile and the confirmation before agents may use one.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, SettingsPage) {
  ASSERT_TRUE(
      ui_test_utils::NavigateToURL(browser(), GURL("chrome://settings/labs")));
  content::WebContents* page =
      browser()->GetTabStripModel()->GetActiveWebContents();
  // Runs `action` on the element with `id`, wherever it is among the shadow
  // roots, and gives its text, or "-" while it is not there.
  auto script = [](const std::string& id, const std::string& action) {
    return base::StrCat({R"JS(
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
        })())JS"});
  };
  auto run = [&](const std::string& id, const std::string& action) {
    return content::EvalJs(page, script(id, action)).ExtractString();
  };
  auto shown = [&](const std::string& id) {
    return base::test::RunUntil([&] { return run(id, "") != "-"; });
  };
  auto says = [&](const std::string& id, const std::string& text) {
    return base::test::RunUntil([&] { return run(id, "") == text; });
  };
  const base::FilePath path = browser()->GetProfile()->GetPath();
  const std::string mine = path.BaseName().AsUTF8Unsafe();
  const std::string toggle = "agentSwitch-" + mine;
  auto allowed = [&] { return Entry(path)->AreLocalAgentsAllowed(); };
  auto checked = [&](const std::string& value) {
    return base::test::RunUntil([&] {
      return run(toggle, "return 'is ' + element.checked;") == "is " + value;
    });
  };

  ASSERT_TRUE(shown("localAgentsToggle"));
  run("localAgentsToggle", "element.click();");
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return service()->status() == LocalAgentService::Status::kOn; }));
  EXPECT_TRUE(says("localAgentsStatus", "On. No agent is connected."));
  auto client = Connect();
  EXPECT_TRUE(says("localAgentsStatus", "On. 1 agent is connected."));

  // Every switch is off at first.
  ASSERT_TRUE(shown(toggle));
  EXPECT_TRUE(checked("false"));
  EXPECT_FALSE(allowed());

  // Cancel and Escape leave it off.
  run(toggle, "element.click();");
  ASSERT_TRUE(shown("localAgentsAllowConfirm"));
  EXPECT_TRUE(checked("false"));
  run("localAgentsAllowCancel", "element.click();");
  ASSERT_TRUE(says("localAgentsAllowConfirm", "-"));
  EXPECT_FALSE(allowed());
  run(toggle, "element.click();");
  ASSERT_TRUE(shown("localAgentsAllowDialog"));
  run("localAgentsAllowDialog", "element.cancel();");
  ASSERT_TRUE(says("localAgentsAllowConfirm", "-"));
  EXPECT_FALSE(allowed());

  run(toggle, "element.click();");
  ASSERT_TRUE(shown("localAgentsAllowConfirm"));
  run("localAgentsAllowConfirm", "element.click();");
  EXPECT_TRUE(base::test::RunUntil([&] { return allowed(); }));
  EXPECT_TRUE(checked("true"));

  // Off works at once.
  run(toggle, "element.click();");
  EXPECT_TRUE(base::test::RunUntil([&] { return !allowed(); }));
  EXPECT_TRUE(checked("false"));
  // A change made elsewhere shows.
  Allow(path, true);
  EXPECT_TRUE(checked("true"));
  Allow(path, false);
  EXPECT_TRUE(checked("false"));

  // The extension API cannot write a switch: it is not a preference.
  EXPECT_EQ(false, content::EvalJs(page, R"JS(
      new Promise(resolve => chrome.settingsPrivate.getAllPrefs(prefs =>
          resolve(prefs.some(p => p.key.includes('local_agents_allowed')))))
  )JS"));

  // A profile that is not listed cannot be switched.
  ASSERT_TRUE(content::ExecJs(
      page,
      "chrome.send('cloudLocalAgentSetProfileAllowed', ['Nowhere', true]);"));
  content::RunAllTasksUntilIdle();
  EXPECT_FALSE(allowed());

  // What agents did is listed, without the page's full address.
  service()->ClearActivity();
  EXPECT_TRUE(says("localAgentsActivity", "-"));
  // Empty, it says so and has no button.
  ASSERT_TRUE(shown("localAgentsActivityEmpty"));
  EXPECT_EQ("-", run("localAgentsActivityClear", ""));
  ASSERT_TRUE(CreateSpace(*client));
  ASSERT_FALSE(Open(*client, Url("/title1.html")).empty());
  ASSERT_TRUE(shown("localAgentsActivity"));
  const std::string listed = run("localAgentsActivity", "");
  EXPECT_NE(std::string::npos, listed.find("opened")) << listed;
  EXPECT_NE(std::string::npos, listed.find("127.0.0.1")) << listed;
  EXPECT_EQ(std::string::npos, listed.find("title1")) << listed;

  // Nor does a page an agent has control of turn one.
  ASSERT_TRUE(ui_test_utils::NavigateToURL(AgentWindow(),
                                           GURL("chrome://settings/labs")));
  content::WebContents* held =
      AgentWindow()->GetTabStripModel()->GetActiveWebContents();
  ASSERT_TRUE(spaces::SpaceBrowserService::IsAgentHeldContents(held));
  ASSERT_TRUE(content::ExecJs(
      held, base::StrCat({"chrome.send('cloudLocalAgentSetProfileAllowed', ['",
                          mine, "', true]);"})));
  content::RunAllTasksUntilIdle();
  EXPECT_TRUE(content::ExecJs(held, "0"));
  EXPECT_FALSE(allowed());
  // Or empty the list.
  ASSERT_TRUE(
      content::ExecJs(held, "chrome.send('cloudLocalAgentClearActivity');"));
  content::RunAllTasksUntilIdle();
  EXPECT_TRUE(content::ExecJs(held, "0"));
  EXPECT_FALSE(service()->activity().empty());
  run("localAgentsActivityClear", "element.click();");
  EXPECT_TRUE(says("localAgentsActivity", "-"));
  EXPECT_TRUE(shown("localAgentsActivityEmpty"));
  EXPECT_TRUE(service()->activity().empty());
  // The button went with the list: the focus is on what took its place, which
  // says so.
  EXPECT_TRUE(base::test::RunUntil([&] {
    return run("localAgentsActivityEmpty",
               "return element.getRootNode().activeElement === element "
               "? element.getAttribute('role') : 'elsewhere';") == "status";
  }));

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
  Allow(path, true);
  auto client = Connect();
  OnProfileLoadStarted loading(
      path, base::BindLambdaForTesting([&] { Allow(path, false); }));
  TestConnection creating(service()->socket_path());
  creating.Send(BuildRequest("POST", "/product/spaces/create", client->token,
                             R"({"name":"Work errand"})"));
  EXPECT_EQ("PROFILE_NOT_AVAILABLE",
            ErrorCode(OffThread([&] { return creating.ReadResponse(); })));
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
  const base::FilePath profile = local->GetProfile()->GetPath();
  local->GetWindow()->Close();
  ASSERT_TRUE(base::test::RunUntil([&] {
    return GlobalBrowserCollection::GetInstance()->GetSize() == 1u;
  }));
  TurnOn();
  Allow(profile, true);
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

// An alert waits for the agent: nothing comes up, and the session goes on.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, AlertWaitsForTheAgent) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  const std::string page = Open(*client, Url("/alert"));
  ASSERT_TRUE(Committed(Url("/alert")));
  WaitUntilStuck();
  const base::DictValue look = Snapshot(*client, page);
  EXPECT_EQ("dialog_open", Field(look, "failure.reason")) << Text(look);
  EXPECT_EQ("hi", Field(look, "failure.dialog.message"));
  const std::string other = Open(*client, Url("/title1.html"));
  EXPECT_FALSE(other.empty());
  EXPECT_FALSE(AgentWindow()->GetWindow()->IsVisible());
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
    const std::string id = CreateTask(*client);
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
  const std::string task = CreateTask(*client);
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

// An agent's window in a profile the person has closed does not stand in the
// way of getting their tabs back.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, PersonsTabsComeBackBesideAnAgent) {
  ProfileManager* manager = g_browser_process->profile_manager();
  Profile& work = profiles::testing::CreateProfileSync(
      manager, manager->user_data_dir().AppendASCII("Work"));
  SessionStartupPref::SetStartupPref(
      &work, SessionStartupPref(SessionStartupPref::LAST));
  // Closing its last window may unload the profile.
  const base::FilePath path = work.GetPath();
  BrowserWindowInterface* theirs = CreateBrowser(&work);
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      theirs, embedded_test_server()->GetURL("/title1.html")));
  ASSERT_TRUE(ui_test_utils::NavigateToURLWithDisposition(
      theirs, embedded_test_server()->GetURL("/title2.html"),
      ::ui::mojom::WindowOpenDisposition::kNewForegroundTab,
      ui_test_utils::BROWSER_TEST_WAIT_FOR_LOAD_STOP));
  const int tabs = theirs->GetTabStripModel()->count();
  CloseBrowserSynchronously(theirs);

  TurnOn();
  Allow(path, true);
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  BrowserWindowInterface* agent = AgentWindow();
  Profile* profile = agent->GetProfile();
  ASSERT_EQ(path, profile->GetPath());
  Open(*client, Url("/late"));

  base::test::TestFuture<BrowserWindowInterface*> opened;
  profiles::OpenBrowserWindowForProfile(
      opened.GetCallback(), /*always_create=*/false,
      /*is_new_profile=*/false, /*open_command_line_urls=*/false, profile);
  ASSERT_TRUE(base::test::RunUntil([&] {
    bool back = false;
    GlobalBrowserCollection::GetInstance()->ForEach(
        [&](BrowserWindowInterface* window) {
          back |= window != agent && window->GetProfile() == profile &&
                  window->GetTabStripModel()->count() == tabs;
          return true;
        });
    return back;
  }));
}

// A profile no window has ever opened in gets the agent's page and nothing
// else.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, PRE_ProfileNeverOpened) {
  ProfileManager* manager = g_browser_process->profile_manager();
  profiles::testing::CreateProfileSync(
      manager, manager->user_data_dir().AppendASCII("Work"));
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, ProfileNeverOpened) {
  ProfileManager* manager = g_browser_process->profile_manager();
  const base::FilePath path = manager->user_data_dir().AppendASCII("Work");
  ASSERT_FALSE(manager->GetProfileByPath(path));
  TurnOn();
  Allow(path, true);
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  const size_t windows = GlobalBrowserCollection::GetInstance()->GetSize();
  content::RunAllTasksUntilIdle();
  EXPECT_EQ(2u, windows);
  EXPECT_EQ(windows, GlobalBrowserCollection::GetInstance()->GetSize());
  EXPECT_EQ(1, AgentWindow()->GetTabStripModel()->count());
  EXPECT_FALSE(onboarding_window::IsOpen());
}

// Several profiles: only those switched on are named or used, and the one the
// person had on screen last is the default.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, ChoosingAProfile) {
  ProfileManager* manager = g_browser_process->profile_manager();
  Profile& work = profiles::testing::CreateProfileSync(
      manager, manager->user_data_dir().AppendASCII("Work"));
  Profile& hidden = profiles::testing::CreateProfileSync(
      manager, manager->user_data_dir().AppendASCII("Off"));
  const base::FilePath mine = browser()->GetProfile()->GetPath();
  Entry(work.GetPath())->SetLocalProfileName(u"Work", false);
  Entry(hidden.GetPath())->SetLocalProfileName(u"Private", false);
  TurnOn();
  Allow(mine, true);
  Allow(work.GetPath(), true);
  EXPECT_EQ(2u, Profiles().size());
  auto client = Connect();
  // A profile that is off and one that does not exist get one answer.
  const TestResponse off =
      RequestSpace(*client, "A", Param("profile", "Private"));
  const TestResponse none =
      RequestSpace(*client, "A", Param("profile", "Nowhere"));
  EXPECT_EQ(off.status, none.status);
  EXPECT_EQ("PROFILE_NOT_AVAILABLE", ErrorCode(off));
  EXPECT_EQ("PROFILE_NOT_AVAILABLE", ErrorCode(none));

  // By name, however it is written.
  base::DictValue space =
      OpenSpace(*client, "A", base::DictValue().Set("profile", "  wORK "));
  EXPECT_EQ("Work", Field(space, "profile.name"));
  EXPECT_EQ("agent", Field(space, "profileChosenBy"));
  EXPECT_EQ(2u, space.FindList("availableProfiles")->size());
  EXPECT_EQ(std::string::npos, Text(space).find("Private"));
  Leave(*client);

  // With none named, the one the person used last, not the agent's.
  client = Connect();
  space = OpenSpace(*client, "B");
  EXPECT_EQ(mine, AgentWindow()->GetProfile()->GetPath());
  EXPECT_EQ("browser", Field(space, "profileChosenBy"));
  Leave(*client);

  // Two of one name are told apart by id only.
  Entry(mine)->SetLocalProfileName(u"Work", false);
  client = Connect();
  EXPECT_EQ("PROFILE_AMBIGUOUS",
            ErrorCode(RequestSpace(*client, "C", Param("profile", "Work"))));

  // The policy that forbids remote debugging forbids them all.
  local_state()->SetBoolean(prefs::kDevToolsRemoteDebuggingAllowed, false);
  EXPECT_TRUE(Profiles().empty());
  EXPECT_EQ("empty", Field(OpenSpace(*client, "D"), "profile.kind"));
}

// With the connection off and on again the same Space waits for the person.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, TurnedOffAndOnWaits) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client, "Chore"));
  const std::string space = client->space_id;
  local_state()->SetBoolean(prefs::kCloudChromeLocalAgentEnabled, false);
  EXPECT_EQ("disabled", EndReason(*client));
  TurnOn();
  client = Connect();
  EXPECT_EQ(true, OpenSpace(*client, "Chore").FindBool("waitingForPerson"));
  EXPECT_EQ(space, client->space_id);
}

// A locked profile ends the sessions in it.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, LockedProfileEndsItsSessions) {
  ProfileManager* manager = g_browser_process->profile_manager();
  Profile& work = profiles::testing::CreateProfileSync(
      manager, manager->user_data_dir().AppendASCII("Work"));
  TurnOn();
  Allow(work.GetPath(), true);
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  Entry(work.GetPath())->LockForceSigninProfile(true);
  EXPECT_EQ("sharing_changed", EndReason(*client));
  EXPECT_TRUE(Profiles().empty());
}

// Another program's link goes to a window of the person's, never into an
// agent's in a profile they have no window of.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, LinksDoNotGoToTheAgent) {
  ProfileManager* manager = g_browser_process->profile_manager();
  Profile& work = profiles::testing::CreateProfileSync(
      manager, manager->user_data_dir().AppendASCII("Work"));
  TurnOn();
  Allow(work.GetPath(), true);
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  Leave(*client);
  BrowserWindowInterface* agent = nullptr;
  GlobalBrowserCollection::GetInstance()->ForEach(
      [&](BrowserWindowInterface* window) {
        if (window->GetProfile() == &work) {
          agent = window;
        }
        return true;
      });
  ASSERT_TRUE(agent);
  base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
  command_line.AppendArg(Url("/title2.html"));
  StartupBrowserCreator::ProcessCommandLineAlreadyRunning(
      command_line, {},
      {work.GetPath(), StartupProfileMode::kBrowserWindow});
  BrowserWindowInterface* theirs = nullptr;
  ASSERT_TRUE(base::test::RunUntil([&] {
    GlobalBrowserCollection::GetInstance()->ForEach(
        [&](BrowserWindowInterface* window) {
          if (window != agent && window->GetProfile() == &work) {
            theirs = window;
          }
          return true;
        });
    return theirs != nullptr;
  }));
  EXPECT_EQ(1, agent->GetTabStripModel()->count());
  EXPECT_FALSE(agent->GetWindow()->IsVisible());
}

// A closed profile's saved tabs outlive an agent's work in it and a restart,
// and the agent's work does not make the profile open at the next start.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, PRE_PRE_SavedTabsSurviveAnAgent) {
  ProfileManager* manager = g_browser_process->profile_manager();
  Profile& work = profiles::testing::CreateProfileSync(
      manager, manager->user_data_dir().AppendASCII("Work"));
  SessionStartupPref::SetStartupPref(
      &work, SessionStartupPref(SessionStartupPref::LAST));
  BrowserWindowInterface* theirs = CreateBrowser(&work);
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      theirs, embedded_test_server()->GetURL("/title1.html")));
  ASSERT_TRUE(ui_test_utils::NavigateToURLWithDisposition(
      theirs, embedded_test_server()->GetURL("/title2.html"),
      ::ui::mojom::WindowOpenDisposition::kNewForegroundTab,
      ui_test_utils::BROWSER_TEST_WAIT_FOR_LOAD_STOP));
  CloseBrowserSynchronously(theirs);
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, PRE_SavedTabsSurviveAnAgent) {
  const base::FilePath path =
      g_browser_process->profile_manager()->user_data_dir().AppendASCII("Work");
  TurnOn();
  Allow(path, true);
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  Open(*client, Url("/late"));
  ASSERT_TRUE(Committed(Url("/late")));
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, SavedTabsSurviveAnAgent) {
  ProfileManager* manager = g_browser_process->profile_manager();
  const base::FilePath path = manager->user_data_dir().AppendASCII("Work");
  EXPECT_FALSE(manager->GetProfileByPath(path));
  Profile& work = profiles::testing::CreateProfileSync(manager, path);
  base::test::TestFuture<BrowserWindowInterface*> opened;
  profiles::OpenBrowserWindowForProfile(
      opened.GetCallback(), /*always_create=*/false,
      /*is_new_profile=*/false, /*open_command_line_urls=*/false, &work);
  EXPECT_TRUE(base::test::RunUntil([&] {
    bool back = false;
    GlobalBrowserCollection::GetInstance()->ForEach(
        [&](BrowserWindowInterface* window) {
          back |= window->GetProfile() == &work &&
                  window->GetTabStripModel()->count() == 2;
          return true;
        });
    return back;
  }));
}

// The one profile the old menu shared has its switch on after the update.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, PRE_OldSharedProfileMoves) {
  local_state()->SetString(
      prefs::kCloudChromeLocalAgentSharedProfile,
      browser()->GetProfile()->GetPath().BaseName().AsUTF8Unsafe());
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, OldSharedProfileMoves) {
  // What was chosen there was reading. It does not let an agent act.
  EXPECT_FALSE(
      Entry(browser()->GetProfile()->GetPath())->AreLocalAgentsAllowed());
  EXPECT_EQ(
      "", local_state()->GetString(prefs::kCloudChromeLocalAgentSharedProfile));
}

// A profile switched on for reading, before agents could act, stays off.
IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, TheReadingSwitchDoesNotLetAct) {
  const base::FilePath mine = browser()->GetProfile()->GetPath();
  {
    ScopedDictPrefUpdate update(local_state(), prefs::kProfileAttributes);
    base::DictValue* entry =
        update->FindDict(mine.BaseName().AsUTF8Unsafe());
    ASSERT_TRUE(entry);
    entry->Set("cloud_chrome_local_agents_allowed", true);
  }
  EXPECT_FALSE(Entry(mine)->AreLocalAgentsAllowed());
  TurnOn();
  EXPECT_TRUE(Profiles().empty());
  auto client = Connect();
  const TestResponse refused = RequestSpace(
      *client, "Errand",
      base::DictValue().Set("profile",
                            base::UTF16ToUTF8(Entry(mine)->GetName())));
  EXPECT_NE(200, refused.status) << refused.body;
  // The new switch is the only one that counts.
  Allow(mine, true);
  EXPECT_EQ(1u, Profiles().size());
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, PRE_SwitchSurvivesRestart) {
  const base::FilePath mine = browser()->GetProfile()->GetPath();
  EXPECT_FALSE(Entry(mine)->AreLocalAgentsAllowed());
  Allow(mine, true);
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, SwitchSurvivesRestart) {
  EXPECT_TRUE(
      Entry(browser()->GetProfile()->GetPath())->AreLocalAgentsAllowed());
}

IN_PROC_BROWSER_TEST_F(LocalAgentBrowserTest, PRE_NothingOfASessionIsSaved) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client, "Secret errand"));
  CreateTask(*client);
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

// A tab the person moved to their own computer. Needs the real machine program,
// as in machines/machine_browsertest.cc.
class LocalAgentOwnMachineBrowserTest : public LocalAgentBrowserTest {
 public:
  void SetUp() override {
    path_ = base::Environment::Create()
                ->GetVar("CLOUD_CHROME_TEST_MACHINE")
                .value_or("");
    if (path_.empty()) {
      GTEST_SKIP() << "No machine program.";
    }
    LocalAgentBrowserTest::SetUp();
  }

  void SetUpCommandLine(base::CommandLine* command_line) override {
    LocalAgentBrowserTest::SetUpCommandLine(command_line);
    // Lets the test page, which is on this computer, be moved. Our service is
    // nowhere.
    command_line->AppendSwitchASCII(
        "cloudchromium-launcher-origin-for-testing", "http://127.0.0.1:1");
  }

 protected:
  // Pairs with the program; its id.
  std::string PairWithProgram() {
    EXPECT_TRUE(machine_.Init(base::FilePath(path_)));
    machine_.Start();
    machines::MachinePairing pairing(machines::MachineRegistry::Get());
    base::test::TestFuture<machines::MachinePairing::OfferResult> offer;
    pairing.Start(machine_.Link(), offer.GetCallback());
    EXPECT_TRUE(offer.Get().has_value());
    base::test::TestFuture<machines::MachinePairing::Result> result;
    pairing.Confirm("Test browser", result.GetCallback());
    EXPECT_TRUE(result.Get().has_value());
    const auto list = machines::MachineRegistry::Get()->List();
    return list.empty() ? std::string() : list.front().id;
  }

  machines::ScopedLoopbackMachinesForTesting loopback_;
  machines::MachineProgram machine_;
  std::string path_;
};

IN_PROC_BROWSER_TEST_F(LocalAgentOwnMachineBrowserTest,
                       AgentsCannotUseATabOnAnotherComputer) {
  const std::string id = PairWithProgram();
  ASSERT_FALSE(id.empty());
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  const std::string page = Open(*client, Url("/act"));
  ASSERT_TRUE(Committed(Url("/act")));
  content::WebContents* tab = AgentContents();
  cloud_tabs::CloudTabHelper::CreateForWebContents(tab);
  auto* helper = cloud_tabs::CloudTabHelper::FromWebContents(tab);
  helper->set_machine_id(id);
  base::test::TestFuture<const std::string&> moved;
  cloud_tabs::CloudTabServiceFactory::GetForProfile(
      AgentWindow()->GetProfile())
      ->MoveTab(tab, moved.GetCallback());
  ASSERT_EQ("", moved.Get());
  ASSERT_TRUE(helper->showing_cloud());

  const std::pair<const char*, const char*> commands[] = {
      {"page.snapshot", nullptr},
      {"page.goto", "/title1.html"},
      {"page.close", nullptr}};
  for (const auto& [method, path] : commands) {
    base::DictValue params;
    if (path) {
      params.Set("url", Url(path));
    }
    const base::DictValue receipt =
        Run(*client, method, std::move(params), page);
    EXPECT_EQ("on_another_computer", Field(receipt, "failure.reason"))
        << method << Text(receipt);
  }
  // It stays in the list, where it is and on that computer.
  EXPECT_THAT(ListedPages(*client), testing::Contains(page));
  EXPECT_TRUE(helper->showing_cloud());
  EXPECT_FALSE(helper->lost());
}

#if BUILDFLAG(IS_LINUX)

IN_PROC_BROWSER_TEST_F(LocalAgentOwnMachineBrowserTest,
                       SettingsMachinesDoesNotAnswerAHeldPage) {
  const std::string id = PairWithProgram();
  ASSERT_FALSE(id.empty());
  // Says that it was run, whatever it is asked.
  base::ScopedTempDir directory;
  base::FilePath program;
  base::FilePath ran;
  {
    base::ScopedAllowBlockingForTesting allow;
    ASSERT_TRUE(directory.CreateUniqueTempDir());
    program = directory.GetPath().AppendASCII("program");
    ran = directory.GetPath().AppendASCII("ran");
    ASSERT_TRUE(base::WriteFile(
        program, base::StrCat({"#!/bin/sh\necho \"$*\" >> '", ran.value(),
                               "'\n"})));
    ASSERT_TRUE(base::SetPosixFilePermissions(program, 0700));
  }
  machines::MachineHost::SetProgramForTesting(program,
                                              {{"PATH", "/usr/bin:/bin"}});
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client));
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      AgentWindow(), GURL("chrome://settings/machines")));
  content::WebContents* held =
      AgentWindow()->GetTabStripModel()->GetActiveWebContents();
  ASSERT_TRUE(spaces::SpaceBrowserService::IsAgentHeldContents(held));

  // What the page asks when it opens, and what a click would send.
  const std::string name =
      machines::MachineRegistry::Get()->List().front().name;
  ASSERT_TRUE(content::ExecJs(
      held, base::StrCat({
                "window.answered = 'no';"
                "import('chrome://resources/js/cr.js').then(cr => "
                "cr.sendWithPromise('cloudMachinesGetState')"
                ".then(() => window.answered = 'yes'));"
                "chrome.send('cloudMachinesRename', ['", id, "', 'Taken']);"
                "chrome.send('cloudMachinesRemove', ['x', '", id, "']);"
                "chrome.send('cloudMachinesPair', ['y', 'z']);"
                "chrome.send('cloudMachinesHostTurnOn');"
                "chrome.send('cloudMachinesHostTurnOff');"
                "chrome.send('cloudMachinesHostAddBrowser');"
                "chrome.send('cloudMachinesHostRefresh');"
                "chrome.send('cloudMachinesHostRemoveBrowser', ['dev-1']);"})));
  content::RunAllTasksUntilIdle();
  EXPECT_EQ("no", content::EvalJs(held, "window.answered"));
  ASSERT_EQ(1u, machines::MachineRegistry::Get()->List().size());
  EXPECT_EQ(name, machines::MachineRegistry::Get()->List().front().name);
  // Nothing of the computers is on the page.
  EXPECT_EQ(0, content::EvalJs(held, R"(new Promise(resolve => {
        const check = () => {
          const root = document.querySelector('settings-ui')?.shadowRoot
              .querySelector('settings-main')?.shadowRoot
              .querySelector('settings-machines-page')?.shadowRoot;
          root ? resolve(root.querySelectorAll('.computer').length)
               : setTimeout(check, 50);
        };
        check();
      }))"));
  base::ScopedAllowBlockingForTesting allow;
  EXPECT_FALSE(base::PathExists(ran));
}

#endif  // BUILDFLAG(IS_LINUX)

}  // namespace
}  // namespace cloud_chrome::local_agent
