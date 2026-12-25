// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// A browser with the local agent connection, used over its real socket. The
// base of the browser tests of the connection and of its notices.

#ifndef CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_BROWSERTEST_BASE_H_
#define CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_BROWSERTEST_BASE_H_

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
#include "base/test/test_future.h"
#include "base/threading/thread_restrictions.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_control_service.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_control_session.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_service.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_test_client.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "chrome/browser/cloud_chrome/spaces/space_window_switcher.h"
#include "chrome/browser/content_settings/host_content_settings_map_factory.h"
#include "chrome/browser/global_features.h"
#include "chrome/browser/prefs/session_startup_pref.h"
#include "chrome/browser/profiles/nuke_profile_directory_utils.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_manager.h"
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
#include "content/public/browser/download_manager.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "content/public/test/download_test_observer.h"
#include "net/dns/mock_host_resolver.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "net/test/embedded_test_server/http_request.h"
#include "net/test/embedded_test_server/http_response.h"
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

// A program's session: the held stream and its token.
struct Client {
  std::unique_ptr<TestConnection> stream;
  std::string token;
  std::string space_id;
  std::string name;
  int epoch = 1;
  int next_request = 0;
};

inline std::unique_ptr<net::test_server::HttpResponse> ServePages(
    const net::test_server::HttpRequest& request) {
  auto response = std::make_unique<net::test_server::BasicHttpResponse>();
  response->set_content_type("text/html");
  if (request.relative_url == "/late") {
    response->set_content(
        "<title>Late</title><h1>Heading</h1><a href='/one'>First link</a>"
        "<script>setTimeout(() => document.body.append('arrived later'), "
        "500)</script>");
  } else if (request.relative_url == "/size") {
    response->set_content(
        "<title>Size</title><img loading=lazy src='/pixel' "
        "onload=\"document.body.append('image loaded')\">");
  } else if (request.relative_url == "/pixel") {
    response->set_content_type("image/svg+xml");
    response->set_content(
        "<svg xmlns='http://www.w3.org/2000/svg' width='9' height='9'/>");
  } else if (request.relative_url == "/signin") {
    response->set_code(net::HTTP_UNAUTHORIZED);
    response->AddCustomHeader("WWW-Authenticate", "Basic realm=\"test\"");
    response->set_content("<title>Sign in</title>");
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
  } else if (request.relative_url == "/act") {
    response->set_content(R"HTML(<!doctype html><meta charset=utf-8>
<title>Act</title>
<button onclick="log.push('click ' + event.isTrusted)">Press me</button>
<input aria-label="Name" id=name>
<textarea aria-label="Notes" id=notes></textarea>
<div contenteditable role=textbox aria-label="Editor" id=ed
    style="min-height:20px;border:1px solid"></div>
<select aria-label="Fruit" id=fruit><option value=a>Apple
<option value=b>Banana<option value=c disabled>Cherry</select>
<input type=date aria-label="Day" id=day>
<form onsubmit="log.push('submit'); return false">
<input aria-label="Query" id=query></form>
<button disabled>Off</button>
<div style="position:relative;width:200px"><button>Covered</button>
<div style="position:absolute;inset:0"></div></div>
<a href="/title1.html" target=_blank>New tab</a>
<button onclick="window.open('/title1.html', '_blank')">Pop up</button>
<a href="https://passwords.google.com/">Vault</a>
<input type=file aria-label="Upload">
<button onclick="log.push('answer ' + confirm('Delete?'))">Delete</button>
<input type=password aria-label="Password" id=pw
    oninput="echo.textContent = 'You typed ' + this.value">
<input type=password aria-label="Repeat" id=pw2>
<button onclick="pw.type = pw.type == 'password' ? 'text' : 'password'">Show
</button>
<p id=echo></p>
<div aria-label="Box" role=region id=box style="height:60px;overflow:auto">
<p>top of box</p><div style="height:600px"></div></div>
<iframe src="/frame" title="Inner" style="height:60px"></iframe>
<div style="height:3000px"></div>
<script>
window.log = [];
window.keys = 0;
addEventListener('keydown', e => { if (e.isTrusted) ++keys; });
addEventListener('input', e => log.push('input ' + e.target.id));
addEventListener('change', e => log.push('change ' + e.target.id));
window.frames_drawn = 0;
(function draw() { ++frames_drawn; requestAnimationFrame(draw); })();
</script>)HTML");
  } else if (request.relative_url == "/states") {
    std::string body = R"HTML(<!doctype html><meta charset=utf-8>
<title>States</title>
<input type=checkbox aria-label="Terms">
<input type=checkbox aria-label="Offers" checked>
<button disabled>Grey</button>
<a href="/title1.html" target=_blank>Booking</a>
<select aria-label="Size"><option>S<option disabled>M</select>
<div tabindex=-1 id=wrap onkeydown="++shortcuts">
<input aria-label="Wrapped" id=wrapped onfocus="wrap.focus()"></div>
<input aria-label="Digit one" id=one oninput="two.focus()">
<input aria-label="Digit two" id=two>
<a href="#tip" title="A tip for the link">Tipped</a>
<button onclick="setTimeout(() => window.open('/title1.html'), 400)">Later
</button>
<button onclick="location.href = '/act'">Onward</button>
<form method=post action="/slow"><button>Place order</button></form>
<a href="/title1.html" download>Invoice</a>
<script>window.shortcuts = 0;</script>
<select aria-label="Country">)HTML";
    for (int i = 0; i < 2500; ++i) {
      base::StrAppend(&body, {"<option>Country ", base::NumberToString(i)});
    }
    base::StrAppend(&body, {"</select><button>Far end</button>"});
    response->set_content(body);
  } else if (request.relative_url == "/slow") {
    auto slow = std::make_unique<net::test_server::DelayedHttpResponse>(
        base::Seconds(8));
    slow->set_content_type("text/html");
    slow->set_content("<title>Ordered</title><p>Order placed</p>");
    return slow;
  } else if (request.relative_url == "/poll") {
    response->set_content(
        "<title>Poll</title><script>setInterval(() => fetch('/signin'), 50)"
        "</script>");
  } else if (request.relative_url.starts_with("/gone?")) {
    // A frame of the page's origin that takes itself away while acted on.
    const std::string kind = request.relative_url.substr(6);
    response->set_content(base::StrCat(
        {"<title>Gone</title><iframe src='/gone-inner?", kind,
         "' style='width:400px;height:100px'></iframe>"}));
  } else if (request.relative_url.starts_with("/gone-inner?")) {
    const std::string kind = request.relative_url.substr(12);
    std::string body;
    if (kind == "date") {
      body = "<input type=date aria-label=Field "
             "oninput='frameElement.remove()'>";
    } else if (kind == "change") {
      body = "<input type=date aria-label=Field "
             "onchange='frameElement.remove()'>";
    } else if (kind == "password" || kind == "backspace") {
      body = "<input type=password value=old aria-label=Field "
             "oninput='frameElement.remove()'>";
    } else if (kind == "keydown") {
      body = "<input aria-label=Field onkeydown='frameElement.remove()'>";
    } else {
      body = "<button onmousedown='const t = Date.now(); "
             "while (Date.now() - t < 300) {}' "
             "onmouseup='frameElement.remove()'>Field</button>";
    }
    response->set_content(body);
  } else if (request.relative_url == "/features") {
    response->set_content(R"HTML(<!doctype html><title>Features</title>
<button onclick="navigator.credentials.get({publicKey: {challenge:
    new Uint8Array(32)}}).then(() => done('passkey yes'),
    () => done('passkey no'))">Passkey</button>
<button onclick="navigator.credentials.get({identity: {providers: [{configURL:
    location.origin + '/fedcm.json', clientId: '1'}]}}).then(
    () => done('fedcm yes'), () => done('fedcm no'))">Federated</button>
<button onclick="window.print(); done('print returned')">Print</button>
<button onclick="document.body.requestFullscreen().then(
    () => done('full yes'), () => done('full no'))">Full screen</button>
<button onclick="showDirectoryPicker().then(
    () => done('folder yes'), () => done('folder no'))">Folder</button>
<video id=video muted></video>
<button onclick="const c = document.createElement('canvas');
    c.getContext('2d').fillRect(0, 0, 9, 9);
    video.srcObject = c.captureStream();
    video.play().then(() => video.requestPictureInPicture()).then(
    () => done('small yes'), e => done('small ' + e.name))">Small window
    </button>
<a href="mailto:a@example.com">Write to us</a>
<form><input name=email autocomplete=email aria-label="Email">
<input name=name autocomplete=name aria-label="Full name"></form>
<button onclick="onbeforeunload = e => { e.preventDefault(); };
    location.href = '/title1.html'">Leave</button>
<script>window.log = []; const done = what => log.push(what);</script>)HTML");
  } else if (request.relative_url == "/vault") {
    response->set_code(net::HTTP_FOUND);
    response->AddCustomHeader("Location", "https://passwords.google.com/");
  } else if (request.relative_url == "/tabs") {
    response->set_content(R"HTML(<!doctype html><meta charset=utf-8>
<title>Tabs</title>
<a href="/title1.html" target=_blank>New tab</a>
<a href="/title2.html" target=_blank rel=noopener>Loose tab</a>
<a href="https://passwords.google.com/" target=_blank>Vault tab</a>
<button onclick="window.open('/popped', 'p', 'popup,width=300,height=200')">
Pop up</button>
<button onclick="window.open('/provider', 'p', 'width=400,height=500')">
Sign in with Provider</button>
<p id=got></p>
<script>window.log = [];
addEventListener('message', e => { log.push(e.data); got.textContent = e.data; });
</script>)HTML");
  } else if (request.relative_url == "/popped") {
    response->set_content(
        "<title>Popped</title><button onclick='window.close()'>Close me"
        "</button><button onclick=\"document.title = 'pressed'\">Stay</button>");
  } else if (request.relative_url == "/provider") {
    response->set_content(
        "<title>Provider</title><button onclick=\"opener.postMessage("
        "'signed in', '*'); window.close()\">Continue as Ada</button>");
  } else if (request.relative_url == "/dialogs") {
    response->set_content(R"HTML(<!doctype html><meta charset=utf-8>
<title>Dialogs</title>
<button onclick="alert('Saved.'); log.push('alerted')">Alert</button>
<button onclick="log.push('confirm ' + confirm('Delete it?'))">Confirm</button>
<button onclick="log.push('prompt ' + prompt('Your name?', 'Ada'))">Prompt
</button>
<button onclick="alert('one'); log.push('two ' + confirm('two'))">Twice</button>
<button onclick="setTimeout(() => { alert('late'); log.push('late done') }, 600)">
Later</button>
<button onclick="window.open('/popped-asks', 'p')">Open asker</button>
<button onclick="onbeforeunload = e => { e.preventDefault(); };
    location.href = '/title1.html'">Leave</button>
<button onclick="log.push('pressed')">Press me</button>
<script>window.log = [];</script>)HTML");
  } else if (request.relative_url == "/popped-asks") {
    response->set_content(
        "<title>Asker</title><button onclick=\"confirm('Sure?')\">Ask</button>");
  } else if (request.relative_url == "/asks") {
    response->set_content(R"HTML(<!doctype html><title>Asks</title>
<button onclick="navigator.mediaDevices.getDisplayMedia().then(
    () => done('screen yes'), e => done('screen ' + e.name))">Share screen
</button>
<button onclick="new PaymentRequest(
    [{supportedMethods: location.origin + '/pay'}],
    {total: {label: 'Total', amount: {currency: 'EUR', value: '1'}}}).show()
    .then(() => done('pay yes'), e => done('pay ' + e.name))">Pay</button>
<button onclick="navigator.clipboard.writeText('from the page').then(
    () => done('wrote'), e => done('write ' + e.name + ' ' + e.message))">Copy</button>
<button onclick="document.oncopy = e => { e.clipboardData.setData('text/plain',
    'from the page'); e.preventDefault(); };
    done('copied ' + document.execCommand('copy'))">Old copy</button>
<button onclick="navigator.clipboard.readText().then(
    t => done('read ' + t), e => done('read ' + e.name + ' ' + e.message))">Paste</button>
<button onclick="new EyeDropper().open().then(
    () => done('colour yes'), e => done('colour ' + e.name))">Pick colour
</button>
<button onclick="navigator.usb.requestDevice({filters: []}).then(
    () => done('usb yes'), e => done('usb ' + e.name))">Device</button>
<button onclick="documentPictureInPicture.requestWindow().then(
    () => done('pip yes'), e => done('pip ' + e.name))">Small window
</button>
<button onclick="navigator.install().then(
    () => done('install yes'), e => done('install ' + e.name))">Install
</button>
<script>window.log = []; const done = what => log.push(what);</script>)HTML");
  } else if (request.relative_url == "/frame") {
    response->set_content(
        "<button onclick=\"parent.log.push('frame click')\">In frame</button>"
        "<input aria-label='Framed'>");
  } else if (request.relative_url.starts_with("/echo?")) {
    const std::string text = request.relative_url.substr(6);
    response->set_content(base::StrCat(
        {"<title>Welcome ", text, "</title><p>Signed in with ", text, "</p>"}));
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
  void SetUp() override;
  void SetUpCommandLine(base::CommandLine* command_line) override;
  void SetUpOnMainThread() override;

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
        R"({"protocolVersion":3,"clientName":"Tester","clientPid":1})");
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

  // Asks for a Space under `name`, with what `extra` adds to the body.
  TestResponse RequestSpace(const Client& client,
                            const std::string& name,
                            base::DictValue extra = base::DictValue()) {
    extra.Set("name", name);
    return Post(client, "/product/spaces/create",
                base::WriteJson(extra).value_or(""));
  }

  // As RequestSpace(), and keeps what the session needs from the answer. A
  // call that names nothing gets a name of its own.
  base::DictValue OpenSpace(Client& client,
                            std::string name = "",
                            base::DictValue extra = base::DictValue()) {
    if (name.empty()) {
      name = "Task " + base::NumberToString(++next_name_);
    }
    const TestResponse response = RequestSpace(client, name, std::move(extra));
    EXPECT_EQ(200, response.status) << response.body;
    base::DictValue space = response.Dict();
    client.name = Field(space, "name");
    client.space_id = Field(space, "spaceId");
    client.epoch = space.FindIntByDottedPath("lease.epoch").value_or(0);
    return space;
  }

  bool CreateSpace(Client& client, const std::string& name = "") {
    OpenSpace(client, name);
    return !client.space_id.empty();
  }

  std::string CreateTask(Client& client) {
    return Field(Run(client, "task.create", Param("name", client.name)),
                 "result.task.id");
  }

  // What the program reads after the person has handed back.
  void RefreshEpoch(Client& client) {
    const base::DictValue view =
        Post(client, "/product/control/view",
             base::StrCat({R"({"spaceId":")", client.space_id, R"("})"}))
            .Dict();
    client.epoch =
        view.FindIntByDottedPath("controlView.leaseEpoch").value_or(0);
  }

  // The client goes away and its session with it.
  void Leave(Client& client) {
    const size_t before = service()->connected_agents();
    client.stream->Close();
    ASSERT_TRUE(base::test::RunUntil(
        [&] { return service()->connected_agents() < before; }));
  }

  ProfileAttributesEntry* Entry(const base::FilePath& path) {
    return g_browser_process->profile_manager()
        ->GetProfileAttributesStorage()
        .GetProfileAttributesWithPath(path);
  }

  void Allow(const base::FilePath& path, bool allowed) {
    ASSERT_TRUE(Entry(path));
    Entry(path)->SetLocalAgentsAllowed(allowed);
  }

  base::ListValue Profiles() {
    const std::string request =
        BuildRequest("GET", "/local/v1/profiles", "", "");
    const base::FilePath socket = service()->socket_path();
    const TestResponse response =
        OffThread([&] { return Exchange(socket, request); });
    EXPECT_EQ(200, response.status) << response.body;
    base::DictValue body = response.Dict();
    base::ListValue* profiles = body.FindList("profiles");
    return profiles ? std::move(*profiles) : base::ListValue();
  }

  static std::string ErrorCode(const TestResponse& response) {
    return Field(response.Dict(), "error.code");
  }

  BrowserWindowInterface* WindowOf(const std::string& space_id) {
    for (BrowserWindowInterface* window :
         service()->GetAgentWindowsForTesting()) {
      if (space_service()->GetSpaceForWindow(window) == space_id) {
        return window;
      }
    }
    return nullptr;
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
    command.Set("deadlineMs",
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
    // A page's alert only holds it up in a window the person has on screen;
    // see AlertInAHiddenSpaceHoldsNothingUp.
    BrowserWindowInterface* window = AgentWindow();
    switcher()->SwitchTo(window);
    ASSERT_TRUE(base::test::RunUntil(
        [&] { return switcher()->visible_space() == window; }));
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
    const std::string other = Open(
        *client,
        embedded_test_server()->GetURL("other.test", "/title1.html").spec());
    const base::DictValue look = Snapshot(*client, other);
    EXPECT_EQ("applied", Field(look, "status")) << Text(look);
  }

  int command_timeout_ms_ = 30000;
  int next_name_ = 0;
  base::ScopedTempDir runtime_dir_;
  base::ScopedAllowBlockingForTesting allow_blocking_;
};

inline void LocalAgentBrowserTest::SetUp() {
  // The socket goes into a runtime directory of the test's own.
  ASSERT_TRUE(
      runtime_dir_.CreateUniqueTempDirUnderPath(base::FilePath("/tmp")));
  ASSERT_EQ(0, chmod(runtime_dir_.GetPath().value().c_str(), 0700));
  base::Environment::Create()->SetVar("XDG_RUNTIME_DIR",
                                      runtime_dir_.GetPath().value());
  InProcessBrowserTest::SetUp();
}

inline void LocalAgentBrowserTest::SetUpCommandLine(
    base::CommandLine* command_line) {
  InProcessBrowserTest::SetUpCommandLine(command_line);
  command_line->AppendSwitch(switches::kEnableCloudBrowsing);
}

inline void LocalAgentBrowserTest::SetUpOnMainThread() {
  InProcessBrowserTest::SetUpOnMainThread();
  host_resolver()->AddRule("*", "127.0.0.1");
  embedded_test_server()->RegisterRequestHandler(
      base::BindRepeating(&ServePages));
  ASSERT_TRUE(embedded_test_server()->Start());
}

}  // namespace cloud_chrome::local_agent

#endif  // CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_BROWSERTEST_BASE_H_
