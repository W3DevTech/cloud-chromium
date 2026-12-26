// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Own computers in the real browser, signed out: its own network context with
// its key check, the sessions, and the picture socket of the browser process.
//
// The MachineFake tests run against a stand-in in this process, for what a real
// machine does only rarely. The MachineProgram tests run the real program:
//   infra/machine/build.sh <output> scripts/chromium/machine-test-entry.ts
// and CLOUD_CHROME_TEST_MACHINE=<output>; without it they are skipped.
//
// Both give the browser an address for our service that only counts what
// reaches it: nothing may.

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/auto_reset.h"
#include "base/command_line.h"
#include "base/environment.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/json/string_escape.h"
#include "base/run_loop.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/synchronization/lock.h"
#include "base/task/sequenced_task_runner.h"
#include "base/test/run_until.h"
#include "base/test/scoped_feature_list.h"
#include "base/test/scoped_command_line.h"
#include "base/test/test_future.h"
#include "base/thread_annotations.h"
#include "base/threading/thread_restrictions.h"
#include "base/time/time.h"
#include "base/timer/elapsed_timer.h"
#include "base/values.h"
#include "build/build_config.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_recorder.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_sessions.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_helper.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_service.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_service_factory.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_targets.h"
#if BUILDFLAG(IS_LINUX)
#include "chrome/browser/cloud_chrome/machines/machine_host.h"
#endif
#include "chrome/browser/cloud_chrome/machines/machine_network.h"
#include "chrome/browser/cloud_chrome/machines/machine_pairing.h"
#include "chrome/browser/cloud_chrome/machines/machine_program_for_testing.h"
#include "chrome/browser/cloud_chrome/machines/machine_registry.h"
#include "chrome/browser/cloud_chrome/machines/machine_viewer_socket.h"
#include "chrome/browser/cloud_chrome/machines/machine_wire.h"
#include "chrome/browser/cloud_chrome/machines/paired_credentials.h"
#include "chrome/browser/cloud_chrome/machines/scoped_loopback_machines_for_testing.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/profiles/profile_test_util.h"
#include "chrome/browser/spellchecker/spellcheck_hunspell_dictionary.h"
#include "chrome/browser/ui/browser.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_tabstrip.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_menu_model.h"
#include "chrome/browser/ui/tabs/tab_menu_model_delegate.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/cloud_chrome/cloud_tab_chip.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/views/frame/vertical_tab_strip_region_view.h"
#include "chrome/browser/ui/webui/cloud_chrome_status/cloud_chrome_status_ui.h"
#include "chrome/common/chrome_switches.h"
#include "chrome/common/pref_names.h"
#include "chrome/common/url_constants.h"
#include "chrome/common/webui_url_constants.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "chrome/test/base/ui_test_utils.h"
#include "components/network_session_configurator/common/network_switches.h"
#include "components/omnibox/browser/aim_eligibility_service_features.h"
#include "components/prefs/pref_service.h"
#include "components/prefs/scoped_user_pref_update.h"
#include "components/network_time/network_time_tracker.h"
#include "content/public/browser/network_service_util.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_ui.h"
#include "content/public/common/referrer.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "mojo/public/cpp/test_support/test_utils.h"
#include "net/base/ip_address.h"
#include "net/cert/x509_certificate.h"
#include "net/log/net_log_event_type.h"
#include "net/log/test_net_log.h"
#include "net/test/embedded_test_server/create_websocket_handler.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "net/test/embedded_test_server/http_request.h"
#include "net/test/embedded_test_server/http_response.h"
#include "net/test/embedded_test_server/websocket_connection.h"
#include "net/test/embedded_test_server/websocket_handler.h"
#include "services/network/public/cpp/network_switches.h"
#include "services/network/public/mojom/network_context.mojom.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/blink/public/common/input/web_mouse_event.h"
#include "ui/base/clipboard/clipboard_buffer.h"
#include "ui/base/clipboard/scoped_clipboard_writer.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/window_open_disposition.h"
#include "ui/events/keycodes/dom/dom_code.h"
#include "ui/events/keycodes/dom/dom_key.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/events/test/event_generator.h"
#include "ui/gfx/geometry/point.h"
#include "ui/menus/simple_menu_model.h"
#include "ui/views/controls/menu/menu_controller.h"
#include "ui/views/controls/menu/menu_item_view.h"
#include "ui/views/controls/menu/submenu_view.h"
#include "ui/views/widget/widget_delegate.h"
#include "ui/views/widget/widget_utils.h"
#include "ui/views/window/dialog_delegate.h"
#include "url/gurl.h"
#include "url/url_constants.h"

namespace cloud_chrome::machines {
namespace {

using cloud_tabs::CloudSession;
using cloud_tabs::CloudSessions;
using cloud_tabs::CloudTabHelper;
using cloud_tabs::CloudTabService;
using cloud_tabs::CloudTabServiceFactory;

constexpr char kCode[] = "K7QM4XPD";

std::string Json(base::DictValue value) {
  return base::WriteJson(value).value_or("{}");
}

// Signed out, with cloud tabs on and our service's address replaced by one
// that counts what reaches it.
class MachineBrowserTest : public InProcessBrowserTest {
 protected:
  MachineBrowserTest() {
    // The browser's own errands to Google, off so that the addresses it goes to
    // can be checked.
    features_.InitWithFeatures(
        {}, {omnibox::kAimEnabled, network_time::kNetworkTimeServiceQuerying});
    service_.RegisterRequestHandler(base::BindRepeating(
        &MachineBrowserTest::CountServiceRequest, base::Unretained(this)));
  }

  // Spell checking would fetch a dictionary; this address goes nowhere.
  void SetUpInProcessBrowserTestFixture() override {
    InProcessBrowserTest::SetUpInProcessBrowserTestFixture();
    SpellcheckHunspellDictionary::SetDownloadURLForTesting(GURL("data:,"));
  }

  void SetUpCommandLine(base::CommandLine* command_line) override {
    InProcessBrowserTest::SetUpCommandLine(command_line);
    ASSERT_TRUE(service_.InitializeAndListen());
    command_line->AppendSwitchASCII(
        "cloudchromium-launcher-origin-for-testing",
        service_.base_url().spec().substr(
            0, service_.base_url().spec().size() - 1));
    command_line->AppendSwitch(switches::kEnableCloudBrowsing);
    command_line->AppendSwitch(switches::kDisableBackgroundNetworking);
    command_line->AppendSwitch(switches::kDisableComponentUpdate);
  }

  void SetUpOnMainThread() override {
    InProcessBrowserTest::SetUpOnMainThread();
    service_.StartAcceptingConnections();
  }

  void TearDownOnMainThread() override {
    // Nothing on the own-computer path calls our service.
    EXPECT_EQ(0, service_requests_.load());
    InProcessBrowserTest::TearDownOnMainThread();
  }

  MachineRegistry* registry() { return MachineRegistry::Get(); }

  content::WebContents* contents() {
    return browser()->tab_strip_model()->GetActiveWebContents();
  }

  MachinePairing::OfferResult Offer(MachinePairing& pairing,
                                    const std::string& link) {
    base::test::TestFuture<MachinePairing::OfferResult> future;
    pairing.Start(link, future.GetCallback());
    return future.Take();
  }

  MachinePairing::Result Confirm(MachinePairing& pairing) {
    base::test::TestFuture<MachinePairing::Result> future;
    pairing.Confirm("Test browser", future.GetCallback());
    return future.Take();
  }

  // The error, or empty.
  std::string Pair(const std::string& link) {
    MachinePairing pairing(registry());
    const MachinePairing::OfferResult offer = Offer(pairing, link);
    if (!offer.has_value()) {
      return offer.error();
    }
    const MachinePairing::Result result = Confirm(pairing);
    return result.has_value() ? std::string() : result.error();
  }

  // What the tab menu of the active tab says about running it elsewhere: the
  // item, then its choices. A "*" at the end marks one that cannot be chosen.
  std::vector<std::u16string> CloudMenu() {
    TabStripModel* strip = browser()->tab_strip_model();
    TabMenuModel menu(nullptr, TabMenuModelDelegate::From(browser()), strip,
                      strip->active_index());
    const std::optional<size_t> at =
        menu.GetIndexOfCommandId(TabStripModel::CommandMoveToCloudSpace);
    if (!at) {
      return {};
    }
    std::vector<std::u16string> items = {menu.GetLabelAt(*at)};
    if (ui::MenuModel* choices = menu.GetSubmenuModelAt(*at)) {
      for (size_t i = 0; i < choices->GetItemCount(); ++i) {
        items.push_back(base::StrCat(
            {choices->GetLabelAt(i), choices->IsEnabledAt(i) ? u"" : u"*"}));
      }
    } else if (!strip->IsContextMenuCommandEnabled(
                   strip->active_index(),
                   TabStripModel::CommandMoveToCloudSpace)) {
      items[0] += u"*";
    }
    return items;
  }

  // Chooses the item, or with `choice` that one of its list.
  void ChooseInCloudMenu(std::optional<size_t> choice = std::nullopt) {
    TabStripModel* strip = browser()->tab_strip_model();
    TabMenuModel menu(nullptr, TabMenuModelDelegate::From(browser()), strip,
                      strip->active_index());
    const std::optional<size_t> at =
        menu.GetIndexOfCommandId(TabStripModel::CommandMoveToCloudSpace);
    ASSERT_TRUE(at);
    if (!choice) {
      strip->ExecuteContextMenuCommand(
          strip->GetActiveTab()->GetHandle(),
          TabStripModel::CommandMoveToCloudSpace);
      return;
    }
    ui::MenuModel* choices = menu.GetSubmenuModelAt(*at);
    ASSERT_TRUE(choices);
    choices->ActivatedAt(*choice);
  }

  CloudTabService* TabService() {
    return CloudTabServiceFactory::GetForProfile(browser()->GetProfile());
  }

  const base::DictValue& Bindings() {
    return browser()->GetProfile()->GetPrefs()->GetDict(
        CloudTabService::kBindingsPref);
  }

  // As for a person who has not turned Cloud browsing on.
  void WithoutCloudBrowsing() {
    base::CommandLine::ForCurrentProcess()->RemoveSwitch(
        switches::kEnableCloudBrowsing);
    ASSERT_FALSE(cloud_tabs::IsMachineAllowed(browser()->GetProfile(),
                                              cloud_tabs::kHostedMachineId));
  }

  CloudSession* Session(const std::string& id, Profile* profile = nullptr) {
    return CloudSessions::Get(id, profile ? profile : browser()->GetProfile());
  }

  CloudSession::Reply CreatePage(const std::string& id,
                                 Profile* profile = nullptr) {
    CloudSession::Command command;
    command.route = "/product/commands";
    command.method = "pages.create";
    command.params.Set("url", "https://example.test/");
    base::test::TestFuture<CloudSession::Reply> reply;
    Session(id, profile)->Send(std::move(command), reply.GetCallback());
    return reply.Take();
  }

  ScopedLoopbackMachinesForTesting loopback_;

 private:
  std::unique_ptr<net::test_server::HttpResponse> CountServiceRequest(
      const net::test_server::HttpRequest& request) {
    ++service_requests_;
    return std::make_unique<net::test_server::BasicHttpResponse>();
  }

  base::test::ScopedFeatureList features_;
  net::EmbeddedTestServer service_;
  std::atomic<int> service_requests_ = 0;
};

// ---------------------------------------------------------------------------
// A stand-in for a machine.

class Dropped : public net::test_server::HttpResponse {
 public:
  void SendResponse(
      base::WeakPtr<net::test_server::HttpResponseDelegate> delegate) override {
    if (delegate) {
      delegate->FinishResponse();  // Closes without an answer.
    }
  }
};

class FakeMachineServer {
 public:
  struct Seen {
    std::string path;
    std::string bearer;
    std::string body;
  };

  // With `generated` the certificate has a key of its own, still one that the
  // test root signed.
  bool Start(int port = 0, bool generated = false) {
    server_ = std::make_unique<net::EmbeddedTestServer>(
        net::EmbeddedTestServer::TYPE_HTTPS);
    if (generated) {
      net::EmbeddedTestServer::ServerCertificateConfig config;
      config.ip_addresses = {net::IPAddress::IPv4Localhost()};
      server_->SetSSLConfig(config);
    }
    server_->RegisterRequestHandler(base::BindRepeating(
        &FakeMachineServer::Handle, base::Unretained(this)));
    server_->RegisterUpgradeRequestHandler(net::test_server::CreateWebSocketHandler(
        "/viewer/ws",
        base::BindRepeating(
            [](FakeMachineServer* self,
               scoped_refptr<net::test_server::WebSocketConnection> connection)
                -> std::unique_ptr<net::test_server::WebSocketHandler> {
              return std::make_unique<Picture>(self, std::move(connection));
            },
            base::Unretained(this)),
        server_.get()));
    if (!server_->InitializeAndListen(port)) {
      return false;
    }
    // Kept, as a request can still be answered while Stop() takes the server
    // away.
    id_ = *MachineIdFromCertificate(*server_->GetCertificate());
    server_->StartAcceptingConnections();
    return true;
  }
  void Stop() { server_.reset(); }

  // Picture sockets that reached it, and those still open.
  int sockets() const { return sockets_; }
  int open_sockets() const { return open_sockets_; }

  int port() const { return server_->port(); }
  std::string id() const { return id_; }
  std::string Link(const std::string& machine_id) const {
    return base::StrCat({"cloudchromium-pair:127.0.0.1:",
                         base::NumberToString(port()), "#", kCode, ".",
                         machine_id});
  }
  std::string Link() const { return Link(id()); }

  int Count(const std::string& path) {
    base::AutoLock lock(lock_);
    return std::ranges::count(seen_, path, &Seen::path);
  }
  std::vector<Seen> All(const std::string& path) {
    base::AutoLock lock(lock_);
    std::vector<Seen> result;
    std::ranges::copy_if(seen_, std::back_inserter(result),
                         [&](const Seen& seen) { return seen.path == path; });
    return result;
  }
  size_t requests() {
    base::AutoLock lock(lock_);
    return seen_.size();
  }
  int pages() {
    base::AutoLock lock(lock_);
    return receipts_.size();
  }

  void Set(base::FunctionRef<void(FakeMachineServer&)> change) {
    base::AutoLock lock(lock_);
    change(*this);
  }

  // What it refuses or gets wrong; change through Set().
  bool removed = false;
  bool refuse_caller = false;
  // The error code it answers a redeemed code with.
  std::string redeem_refusal;
  int drop_answers = 0;
  int replaced = 0;
  double clock_offset_ms = 0;
  std::set<std::string> tokens;
  // What it says about a page a tab is watching; change through Set().
  base::DictValue view;
  // Pages it was told to close.
  std::vector<std::string> closed;
  std::vector<std::string> Closed() {
    base::AutoLock lock(lock_);
    return closed;
  }

 private:
  // What a picture socket does is its ticket.
  class Picture : public net::test_server::WebSocketHandler {
   public:
    Picture(FakeMachineServer* server,
            scoped_refptr<net::test_server::WebSocketConnection> connection)
        : WebSocketHandler(std::move(connection)), server_(server) {
      ++server_->sockets_;
      ++server_->open_sockets_;
    }
    ~Picture() override { --server_->open_sockets_; }

    void OnHandshake(const net::test_server::HttpRequest& request) override {
      const std::string protocol =
          request.headers.at("Sec-WebSocket-Protocol");
      connection()->SetResponseHeader("Sec-WebSocket-Protocol", protocol);
      what_ = protocol.substr(protocol.rfind('.') + 1);
    }

    void OnHandshakeComplete() override {
      if (what_ == "steady") {
        Send(1);
      } else if (what_ == "late") {
        SendLater(2, base::Milliseconds(1500));
      } else if (what_ == "refused") {
        connection()->StartClosingHandshake(1000, "");
      } else if (what_ == "split") {
        // One binary message in two frames.
        const uint8_t first[] = {0x02, 0x02, 7, 8};
        const uint8_t second[] = {0x80, 0x02, 9, 10};
        connection()->SendRaw(first);
        connection()->SendRaw(second);
      } else if (what_ == "bigtext") {
        connection()->SendTextMessage(std::string(9 * 1024, 'a'));
      } else if (what_ == "bigframe") {
        connection()->SendBinaryMessage(
            std::vector<uint8_t>(16 * 1024 * 1024 + 1));
      }
    }

   private:
    void Send(uint8_t kind) {
      const uint8_t frame[] = {kind};
      connection()->SendBinaryMessage(frame);
      SendLater(kind, base::Milliseconds(100));
    }
    // Ends with the socket, which deletes this.
    void SendLater(uint8_t kind, base::TimeDelta delay) {
      base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
          FROM_HERE,
          base::BindOnce(&Picture::Send, weak_factory_.GetWeakPtr(), kind),
          delay);
    }

    const raw_ptr<FakeMachineServer> server_;
    std::string what_;
    base::WeakPtrFactory<Picture> weak_factory_{this};
  };

  double NowMs() const {
    return base::Time::Now().InMillisecondsFSinceUnixEpoch() + clock_offset_ms;
  }

  static std::unique_ptr<net::test_server::HttpResponse> Answer(
      net::HttpStatusCode status,
      const std::string& body) {
    auto response = std::make_unique<net::test_server::BasicHttpResponse>();
    response->set_code(status);
    response->set_content_type("application/json");
    response->set_content(body);
    return response;
  }
  static std::unique_ptr<net::test_server::HttpResponse> Refuse(
      net::HttpStatusCode status,
      const char* code) {
    return Answer(status, Json(base::DictValue().Set("errorCode", code)));
  }

  std::unique_ptr<net::test_server::HttpResponse> Handle(
      const net::test_server::HttpRequest& request) {
    base::AutoLock lock(lock_);
    const std::string path = request.relative_url;
    std::string bearer;
    if (auto it = request.headers.find("Authorization");
        it != request.headers.end() && it->second.size() > 7) {
      bearer = it->second.substr(7);
    }
    seen_.push_back({path, bearer, request.content});
    const std::optional<base::DictValue> body =
        base::JSONReader::ReadDict(request.content, base::JSON_PARSE_RFC);

    if (path == "/machine") {
      return Answer(net::HTTP_OK,
                    Json(base::DictValue()
                             .Set("machineId", id())
                             .Set("name", "Fake machine")
                             .Set("version", "1.0.0")
                             .Set("protocol", 1)
                             .Set("viewerProtocol", 1)
                             .Set("timeMs", NowMs())));
    }
    if (path == "/pair/redeem") {
      if (!redeem_refusal.empty()) {
        return Refuse(net::HTTP_FORBIDDEN, redeem_refusal.c_str());
      }
      return Answer(net::HTTP_OK,
                    Json(base::DictValue().Set("deviceId", "device-1")));
    }
    if (path == "/pair/challenge") {
      if (removed) {
        return Refuse(net::HTTP_FORBIDDEN, "DEVICE_REMOVED");
      }
      return Answer(net::HTTP_OK, Json(base::DictValue()
                                           .Set("challenge", "a-challenge")
                                           .Set("expiresInMs", 30000)));
    }
    if (path == "/pair/session") {
      const std::string token =
          base::StrCat({"token-", base::NumberToString(++issued_)});
      tokens.insert(token);
      return Answer(net::HTTP_OK, Json(base::DictValue()
                                           .Set("token", token)
                                           .Set("expiresInMs", 3600000)
                                           .Set("renewed", false)
                                           .Set("timeMs", NowMs())));
    }
    if (path == "/pair/leave") {
      if (!tokens.contains(bearer)) {
        return Refuse(net::HTTP_FORBIDDEN, "NOT_AUTHORIZED");
      }
      return Answer(net::HTTP_OK, Json(base::DictValue()
                                           .Set("removed", true)
                                           .Set("persisted", true)));
    }
    if (refuse_caller) {
      return Refuse(net::HTTP_FORBIDDEN, "CALLER_REFUSED");
    }
    if (!tokens.contains(bearer)) {
      return Refuse(net::HTTP_FORBIDDEN, "NOT_AUTHORIZED");
    }
    if (path == "/product/profiles" && body) {
      const std::string* profile = body->FindString("profileId");
      const std::string space = base::StrCat({"space-", *profile});
      spaces_.insert(space);
      return Answer(net::HTTP_OK,
                    Json(base::DictValue().Set("spaceId", space)));
    }
    if (path == "/product/runtime") {
      return Answer(net::HTTP_OK, "{}");
    }
    if (path == "/product/spaces") {
      base::ListValue list;
      for (const std::string& space : spaces_) {
        list.Append(base::DictValue()
                        .Set("id", space)
                        .Set("runtimeGeneration", 1)
                        .Set("lease", base::DictValue()
                                          .Set("holder", "human")
                                          .Set("heldByYou", true)
                                          .Set("epoch", 1)
                                          .Set("expiresAtMs",
                                               NowMs() + 3600000)));
      }
      return Answer(net::HTTP_OK, base::WriteJson(list).value_or("[]"));
    }
    if (path == "/viewer/session") {
      return Answer(net::HTTP_CREATED,
                    Json(base::DictValue().Set("ticket",
                                               std::string(43, 't'))));
    }
    if (path == "/viewer/command" && body) {
      base::DictValue result;
      if (const std::string* method = body->FindString("method");
          method && *method == "page.viewer_state") {
        result = view.Clone();
      }
      return Answer(net::HTTP_OK,
                    Json(base::DictValue()
                             .Set("requestId", *body->FindString("requestId"))
                             .Set("status", "applied")
                             .Set("result", std::move(result))));
    }
    if (path != "/product/commands" || !body) {
      return Refuse(net::HTTP_NOT_FOUND, "INVALID_ARGUMENT");
    }
    const std::string* request_id = body->FindString("requestId");
    const double deadline = body->FindDouble("deadlineMs").value_or(0);
    // As a machine: not past, and not further ahead than a command may take.
    if (deadline < NowMs() || deadline > NowMs() + 45000) {
      return Refuse(net::HTTP_BAD_REQUEST, "DEADLINE_EXCEEDED");
    }
    if (replaced > 0) {
      --replaced;
      return Refuse(net::HTTP_CONFLICT, "RUNTIME_REPLACED");
    }
    if (const std::string* method = body->FindString("method");
        method && *method == "page.close") {
      closed.push_back(*body->FindString("pageId"));
    }
    // A request ID that was run is answered again, not run again.
    std::string& receipt = receipts_[*request_id];
    if (receipt.empty()) {
      receipt = Json(
          base::DictValue()
              .Set("requestId", *request_id)
              .Set("status", "applied")
              .Set("result",
                   base::DictValue().Set(
                       "page", base::DictValue().Set(
                                   "pageId",
                                   base::StrCat({"page-",
                                                 base::NumberToString(
                                                     receipts_.size())})))));
    }
    if (drop_answers > 0) {
      --drop_answers;
      return std::make_unique<Dropped>();
    }
    return Answer(net::HTTP_OK, receipt);
  }

  base::Lock lock_;
  std::vector<Seen> seen_;
  std::set<std::string> spaces_;
  std::map<std::string, std::string> receipts_;
  int issued_ = 0;
  std::string id_;
  std::atomic<int> sockets_ = 0;
  std::atomic<int> open_sockets_ = 0;
  // Last: its thread uses the rest until it has stopped.
  std::unique_ptr<net::EmbeddedTestServer> server_;
};

class MachineFakeTest : public MachineBrowserTest {
 protected:
  void SetUpCommandLine(base::CommandLine* command_line) override {
    MachineBrowserTest::SetUpCommandLine(command_line);
    // The port has to be known now for the switch below.
    ASSERT_TRUE(probe_.InitializeAndListen());
    fake_port_ = probe_.port();
    // Makes the machine an address of the local network, as a Tailscale one is:
    // the check of requests to the local network stays on and lets this
    // browser through.
    command_line->AppendSwitchASCII(
        network::switches::kIpAddressSpaceOverrides,
        base::StrCat(
            {"127.0.0.1:", base::NumberToString(fake_port_), "=local"}));
  }

  void SetUpOnMainThread() override {
    MachineBrowserTest::SetUpOnMainThread();
    {
      base::ScopedAllowBlockingForTesting allow;
      probe_.StartAcceptingConnections();
      ASSERT_TRUE(probe_.ShutdownAndWaitUntilComplete());
      ASSERT_TRUE(fake_.Start(fake_port_));
    }
  }

  void TearDownOnMainThread() override {
    {
      base::ScopedAllowBlockingForTesting allow;
      fake_.Stop();
    }
    MachineBrowserTest::TearDownOnMainThread();
  }

  // Same port, another key, still a certificate that is trusted.
  void ReplaceWithAnotherKey() {
    base::ScopedAllowBlockingForTesting allow;
    fake_.Stop();
    ASSERT_TRUE(other_.Start(fake_port_, /*generated=*/true));
  }

  net::EmbeddedTestServer probe_{net::EmbeddedTestServer::TYPE_HTTPS};
  int fake_port_ = 0;
  FakeMachineServer fake_;
  FakeMachineServer other_;
};

IN_PROC_BROWSER_TEST_F(MachineFakeTest, SignsInAndSendsWithoutOurService) {
  ASSERT_EQ("", Pair(fake_.Link()));
  const CloudSession::Reply reply = CreatePage(fake_.id());
  EXPECT_EQ("", reply.session_error);
  EXPECT_TRUE(reply.applied());
  EXPECT_EQ(1, fake_.pages());
  EXPECT_EQ(1, fake_.Count("/pair/session"));
  EXPECT_EQ("token-1", fake_.All("/product/commands")[0].bearer);
}

IN_PROC_BROWSER_TEST_F(MachineFakeTest, PairsOnlyWithTheKeyOfTheLink) {
  const std::string other(43, 'A');
  EXPECT_EQ(
      "This is not the computer the link is from. Get a new link on the "
      "computer you want to use.",
      Pair(fake_.Link(other)));
  // The handshake failed: not a byte of a request reached it.
  EXPECT_EQ(0u, fake_.requests());
  EXPECT_TRUE(registry()->List().empty());
}

IN_PROC_BROWSER_TEST_F(MachineFakeTest, RefusesAnotherKeyWithATrustedCertificate) {
  const std::string id = fake_.id();
  ASSERT_EQ("", Pair(fake_.Link()));
  ASSERT_TRUE(CreatePage(id).applied());
  ReplaceWithAnotherKey();
  ASSERT_NE(id, other_.id());
  const CloudSession::Reply reply = CreatePage(id);
  EXPECT_EQ(
      "This is not the computer you paired with, so this browser stopped using "
      "it. If you replaced that computer, remove it here and pair again.",
      reply.session_error);
  EXPECT_EQ(0u, other_.requests());
}

IN_PROC_BROWSER_TEST_F(MachineFakeTest, TurnsItselfOffWithoutCertificateChecks) {
  const std::string id = fake_.id();
  ASSERT_EQ("", Pair(fake_.Link()));
  const size_t requests = fake_.requests();
  for (const char* name :
       {switches::kIgnoreCertificateErrors,
        network::switches::kIgnoreCertificateErrorsSPKIList}) {
    base::test::ScopedCommandLine command_line;
    command_line.GetProcessCommandLine()->AppendSwitch(name);
    EXPECT_NE(std::string::npos,
              CreatePage(id).session_error.find("certificate checks off"))
        << name;
    EXPECT_NE(std::string::npos,
              Pair(fake_.Link()).find("certificate checks off"))
        << name;
  }
  EXPECT_EQ(requests, fake_.requests());
}

IN_PROC_BROWSER_TEST_F(MachineFakeTest,
                       HasOneSpacePerProfileAndOneSignInPerMachine) {
  FakeMachineServer second;
  {
    base::ScopedAllowBlockingForTesting allow;
    ASSERT_TRUE(second.Start(0, /*generated=*/true));
  }
  ASSERT_EQ("", Pair(fake_.Link()));
  ASSERT_EQ("", Pair(second.Link()));
  ProfileManager* manager = g_browser_process->profile_manager();
  Profile& other = profiles::testing::CreateProfileSync(
      manager, manager->GenerateNextProfileDirectoryPath());

  for (const std::string& id : {fake_.id(), second.id()}) {
    EXPECT_NE(Session(id), Session(id, &other));
    ASSERT_TRUE(CreatePage(id).applied());
    ASSERT_TRUE(CreatePage(id, &other).applied());
    EXPECT_NE(Session(id)->space_id(), Session(id, &other)->space_id());
  }
  EXPECT_NE(Session(fake_.id()), Session(second.id()));
  for (FakeMachineServer* server : {&fake_, &second}) {
    EXPECT_EQ(1, server->Count("/pair/session"));
    EXPECT_EQ(2, server->Count("/product/profiles"));
  }
  // A profile is the same one on every machine.
  EXPECT_EQ(Session(fake_.id())->space_id(), Session(second.id())->space_id());
  // Nothing of an own computer in a window that keeps nothing.
  EXPECT_FALSE(
      Session(fake_.id(),
              browser()->GetProfile()->GetPrimaryOTRProfile(true)));
  EXPECT_FALSE(Session("unknown"));
  base::ScopedAllowBlockingForTesting allow;
  second.Stop();
}

IN_PROC_BROWSER_TEST_F(MachineFakeTest, SignsInAgainWhenTheBearerIsRefused) {
  ASSERT_EQ("", Pair(fake_.Link()));
  ASSERT_TRUE(CreatePage(fake_.id()).applied());
  fake_.Set([](FakeMachineServer& fake) { fake.tokens.clear(); });
  const CloudSession::Reply reply = CreatePage(fake_.id());
  EXPECT_EQ("", reply.session_error);
  EXPECT_TRUE(reply.applied());
  EXPECT_EQ(2, fake_.Count("/pair/session"));
  EXPECT_EQ(2, fake_.pages());
}

IN_PROC_BROWSER_TEST_F(MachineFakeTest, SaysThatItWasRemovedThere) {
  ASSERT_EQ("", Pair(fake_.Link()));
  ASSERT_TRUE(CreatePage(fake_.id()).applied());
  fake_.Set([](FakeMachineServer& fake) {
    fake.tokens.clear();
    fake.removed = true;
  });
  EXPECT_EQ(
      "Fake machine no longer accepts this browser. Get a new pairing link "
      "there and add it again.",
      CreatePage(fake_.id()).session_error);
  EXPECT_EQ(1, fake_.pages());
}

IN_PROC_BROWSER_TEST_F(MachineFakeTest, SaysThatThisComputerIsNotAccepted) {
  ASSERT_EQ("", Pair(fake_.Link()));
  fake_.Set([](FakeMachineServer& fake) { fake.refuse_caller = true; });
  EXPECT_EQ(
      "Fake machine does not accept this computer. Check that both are in the "
      "same Tailscale network.",
      CreatePage(fake_.id()).session_error);
  // Signing in again would not help.
  EXPECT_EQ(1, fake_.Count("/pair/session"));
}

IN_PROC_BROWSER_TEST_F(MachineFakeTest, ALostAnswerOpensOnePage) {
  ASSERT_EQ("", Pair(fake_.Link()));
  fake_.Set([](FakeMachineServer& fake) { fake.drop_answers = 1; });
  EXPECT_TRUE(CreatePage(fake_.id()).applied());
  EXPECT_EQ(1, fake_.pages());

  // No answer at all: the same request only, never a new one.
  fake_.Set([](FakeMachineServer& fake) { fake.drop_answers = 100; });
  const size_t before = fake_.All("/product/commands").size();
  const CloudSession::Reply reply = CreatePage(fake_.id());
  EXPECT_EQ(
      "Fake machine is not answering. Check that it is awake and that "
      "Tailscale is on, on both computers.",
      reply.session_error);
  EXPECT_EQ(2, fake_.pages());
  const std::vector<FakeMachineServer::Seen> sent =
      fake_.All("/product/commands");
  ASSERT_GT(sent.size(), before);
  for (size_t i = before; i < sent.size(); ++i) {
    EXPECT_EQ(sent[before].body, sent[i].body);
  }
}

IN_PROC_BROWSER_TEST_F(MachineFakeTest, CountsDeadlinesByTheMachinesClock) {
  fake_.Set([](FakeMachineServer& fake) { fake.clock_offset_ms = 60000; });
  ASSERT_EQ("", Pair(fake_.Link()));
  EXPECT_TRUE(CreatePage(fake_.id()).applied());
  // Its clock is set back two minutes: one command is refused, and the clock
  // is read again.
  fake_.Set([](FakeMachineServer& fake) { fake.clock_offset_ms = -60000; });
  EXPECT_EQ("DEADLINE_EXCEEDED", CreatePage(fake_.id()).error_code());
  ASSERT_TRUE(
      base::test::RunUntil([&] { return fake_.Count("/machine") == 3; }));
  EXPECT_TRUE(base::test::RunUntil(
      [&] { return CreatePage(fake_.id()).applied(); }));
}

IN_PROC_BROWSER_TEST_F(MachineFakeTest, AsksAStartingBrowserAgain) {
  ASSERT_EQ("", Pair(fake_.Link()));
  ASSERT_TRUE(CreatePage(fake_.id()).applied());
  fake_.Set([](FakeMachineServer& fake) { fake.replaced = 3; });
  EXPECT_TRUE(CreatePage(fake_.id()).applied());
  EXPECT_EQ(2, fake_.pages());
}

IN_PROC_BROWSER_TEST_F(MachineFakeTest, WorksAfterTheNetworkServiceRestarts) {
  const std::string id = fake_.id();
  ASSERT_EQ("", Pair(fake_.Link()));
  ASSERT_TRUE(CreatePage(id).applied());
  SimulateNetworkServiceCrash();
  // The old pipe's end is noticed on this thread.
  base::RunLoop().RunUntilIdle();
  const CloudSession::Reply reply = CreatePage(id);
  EXPECT_EQ("", reply.session_error);
  EXPECT_TRUE(reply.applied());
  // The new context checks the key as the old one did.
  ReplaceWithAnotherKey();
  SimulateNetworkServiceCrash();
  base::RunLoop().RunUntilIdle();
  EXPECT_NE(std::string::npos,
            CreatePage(id).session_error.find(
                "not the computer you paired with"));
  EXPECT_EQ(0u, other_.requests());
}

IN_PROC_BROWSER_TEST_F(MachineFakeTest, ForgetsARemovedComputer) {
  const std::string id = fake_.id();
  ASSERT_EQ("", Pair(fake_.Link()));
  ASSERT_TRUE(CreatePage(id).applied());
  base::test::TestFuture<bool> told;
  registry()->Remove(id, told.GetCallback());
  EXPECT_TRUE(told.Get());
  EXPECT_EQ(1, fake_.Count("/pair/leave"));
  EXPECT_FALSE(Session(id));
}

// The machine keeps sessions in memory, so a restart forgets the bearer.
IN_PROC_BROWSER_TEST_F(MachineFakeTest, IsToldAfterItForgotTheBearer) {
  const std::string id = fake_.id();
  ASSERT_EQ("", Pair(fake_.Link()));
  ASSERT_TRUE(CreatePage(id).applied());
  fake_.Set([](FakeMachineServer& fake) { fake.tokens.clear(); });
  base::test::TestFuture<bool> told;
  registry()->Remove(id, told.GetCallback());
  EXPECT_TRUE(told.Get());
  EXPECT_EQ(2, fake_.Count("/pair/leave"));
}

// The network service remembers what the key check said and does not ask it
// again, so the reason has to come from each request.
IN_PROC_BROWSER_TEST_F(MachineFakeTest, SaysWhatEachRequestFound) {
  constexpr char kOther[] = "not the computer you paired with";
  constexpr char kAsleep[] = "is not answering";
  // The right computer has a key of its own here, so that the wrong one, with
  // the test certificate, can come back as it was.
  const auto swap = [&](FakeMachineServer* stop, FakeMachineServer* start,
                        bool generated) {
    base::ScopedAllowBlockingForTesting allow;
    stop->Stop();
    if (start) {
      ASSERT_TRUE(start->Start(fake_port_, generated));
    }
  };
  swap(&fake_, &other_, /*generated=*/true);
  const std::string id = other_.id();
  ASSERT_EQ("", Pair(other_.Link()));
  ASSERT_TRUE(CreatePage(id).applied());

  swap(&other_, &fake_, /*generated=*/false);
  EXPECT_THAT(CreatePage(id).session_error, testing::HasSubstr(kOther));
  swap(&fake_, nullptr, false);
  EXPECT_THAT(CreatePage(id).session_error, testing::HasSubstr(kAsleep));
  swap(&fake_, &fake_, /*generated=*/false);
  EXPECT_THAT(CreatePage(id).session_error, testing::HasSubstr(kOther));
}

IN_PROC_BROWSER_TEST_F(MachineFakeTest, KeepsPagesToCloseWhenPairedAgain) {
  const std::string id = fake_.id();
  ASSERT_EQ("", Pair(fake_.Link()));
  ASSERT_TRUE(CreatePage(id).applied());
  {
    base::ScopedAllowBlockingForTesting allow;
    fake_.Stop();
  }
  Session(id)->ClosePage("page-1");
  EXPECT_NE("", CreatePage(id).session_error);
  {
    base::ScopedAllowBlockingForTesting allow;
    ASSERT_TRUE(fake_.Start(fake_port_));
  }
  ASSERT_EQ("", Pair(fake_.Link()));
  ASSERT_TRUE(CreatePage(id).applied());
  EXPECT_TRUE(base::test::RunUntil(
      [&] { return fake_.Closed() == std::vector<std::string>{"page-1"}; }));
}

IN_PROC_BROWSER_TEST_F(MachineFakeTest, TheTabMenuOffersEveryComputer) {
  ASSERT_TRUE(embedded_test_server()->Start());
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      browser(), embedded_test_server()->GetURL("/title1.html")));
  EXPECT_THAT(CloudMenu(), testing::ElementsAre(u"Move tab to Cloud"));

  ASSERT_EQ("", Pair(fake_.Link()));
  registry()->Rename(fake_.id(), "Studio & Linux");
  EXPECT_THAT(CloudMenu(),
              testing::ElementsAre(u"Move tab to", u"Studio && Linux",
                                   u"Cloud"));
  registry()->Rename(fake_.id(), "Studio Linux");

  std::string attic;
  {
    base::ScopedAllowBlockingForTesting allow;
    ASSERT_TRUE(other_.Start(0, /*generated=*/true));
    attic = other_.id();
  }
  ASSERT_EQ("", Pair(other_.Link()));
  registry()->Rename(attic, "attic");
  EXPECT_THAT(CloudMenu(), testing::ElementsAre(u"Move tab to", u"attic",
                                                u"Studio Linux", u"Cloud"));

  // Opening the menu asks each computer; the next one says what was found.
  {
    base::ScopedAllowBlockingForTesting allow;
    other_.Stop();
  }
  ASSERT_TRUE(base::test::RunUntil([&] {
    CloudMenu();
    return registry()->CredentialsFor(attic)->UnavailableReason() == "offline";
  }));
  EXPECT_THAT(CloudMenu(),
              testing::ElementsAre(u"Move tab to", u"attic (offline)*",
                                   u"Studio Linux", u"Cloud"));
}

IN_PROC_BROWSER_TEST_F(MachineFakeTest, APairedComputerAloneBringsCloudTabs) {
  WithoutCloudBrowsing();
  ASSERT_TRUE(embedded_test_server()->Start());
  const GURL page = embedded_test_server()->GetURL("/title1.html");
  const GURL status(kCloudChromeStatusURL);
  VerticalTabStripRegionView* sidebar =
      BrowserView::GetBrowserViewForBrowser(browser())
          ->vertical_tab_strip_region_view_for_testing();
  ASSERT_TRUE(sidebar->cloud_status_button_for_testing());
  const auto button = [&] {
    return sidebar->cloud_status_button_for_testing()->GetVisible();
  };
  // Whether the status page is one: after a visit its files stay readable,
  // without the page's way to the browser.
  const auto status_opens = [&] {
    std::ignore = ui_test_utils::NavigateToURL(browser(), status);
    return !contents()->GetPrimaryMainFrame()->IsErrorDocument() &&
           contents()->GetWebUI() != nullptr;
  };
  // The sidebar was made while the switch of the test held Cloud browsing on.
  PrefService* prefs = browser()->GetProfile()->GetPrefs();
  prefs->SetBoolean(prefs::kCloudChromeBrowsingEnabled, true);
  prefs->SetBoolean(prefs::kCloudChromeBrowsingEnabled, false);

  // Nothing paired: nothing of it shows.
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), page));
  EXPECT_THAT(CloudMenu(), testing::IsEmpty());
  EXPECT_FALSE(button());
  EXPECT_FALSE(status_opens());

  ASSERT_EQ("", Pair(fake_.Link()));
  EXPECT_TRUE(base::test::RunUntil(button));
  EXPECT_TRUE(status_opens());
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), page));
  EXPECT_THAT(CloudMenu(),
              testing::ElementsAre(u"Move tab to Fake machine"));

  base::test::TestFuture<bool> told;
  registry()->Remove(fake_.id(), told.GetCallback());
  EXPECT_TRUE(told.Get());
  EXPECT_TRUE(base::test::RunUntil([&] { return !button(); }));
  EXPECT_THAT(CloudMenu(), testing::IsEmpty());
  EXPECT_FALSE(status_opens());
}

IN_PROC_BROWSER_TEST_F(MachineFakeTest, OnlyOwnComputersOpenLocalAddresses) {
  ASSERT_EQ("", Pair(fake_.Link()));
  Profile* profile = browser()->GetProfile();
  const std::string& hosted = cloud_tabs::kHostedMachineId;
  // The test switch allows local addresses for the test cloud, so it is taken
  // away while the rules are asked.
  base::test::ScopedCommandLine command_line;
  command_line.GetProcessCommandLine()->RemoveSwitch(
      "cloudchromium-launcher-origin-for-testing");
  for (const char* address :
       {"http://localhost:3000/", "http://127.0.0.1:8080/",
        "http://192.168.1.4/", "http://printer.local/", "http://[::1]/"}) {
    const GURL url(address);
    // Not moved from here, to either: the address means another place there.
    EXPECT_FALSE(CloudTabHelper::CanMove(profile, url, fake_.id())) << url;
    EXPECT_FALSE(CloudTabHelper::CanMove(profile, url, hosted)) << url;
    // A tab already there opens its own.
    EXPECT_TRUE(CloudTabHelper::CanOpen(profile, url, fake_.id())) << url;
    EXPECT_FALSE(CloudTabHelper::CanOpen(profile, url, hosted)) << url;
  }
  const GURL site("https://example.test/");
  EXPECT_TRUE(CloudTabHelper::CanMove(profile, site, fake_.id()));
  for (const char* address :
       {"chrome://settings/", "file:///etc/hosts",
        "http://user:secret@example.test/"}) {
    EXPECT_FALSE(CloudTabHelper::CanOpen(profile, GURL(address), fake_.id()))
        << address;
  }
}

IN_PROC_BROWSER_TEST_F(MachineFakeTest, ClosesAForgottenPageWhereItIs) {
  const std::string id = fake_.id();
  ASSERT_EQ("", Pair(fake_.Link()));
  // A second computer, which is not reached before the first sweep.
  {
    base::ScopedAllowBlockingForTesting allow;
    ASSERT_TRUE(other_.Start(0, /*generated=*/true));
  }
  const std::string other = other_.id();
  ASSERT_EQ("", Pair(other_.Link()));
  ASSERT_TRUE(CreatePage(id).applied());
  const std::string space = Session(id)->space_id();
  ASSERT_FALSE(space.empty());
  ASSERT_TRUE(Session(other)->space_id().empty());
  {
    ScopedDictPrefUpdate update(browser()->GetProfile()->GetPrefs(),
                                CloudTabService::kBindingsPref);
    const auto entry = [&](const char* page) {
      return base::DictValue()
          .Set("spaceId", space)
          .Set("pageId", page)
          .Set("lastUrl", "https://example.test/")
          .Set("lastSeen", 0.0);
    };
    update->Set("own", entry("page-own").Set("machineId", id));
    update->Set("other", entry("page-other").Set("machineId", other));
    update->Set("gone", entry("page-gone")
                            .Set("machineId", std::string(43, 'B')));
    // Every computer names its Space alike, the hosted cloud too.
    update->Set("hosted", entry("page-hosted"));
  }
  TabService()->Sweep();
  EXPECT_TRUE(base::test::RunUntil(
      [&] { return fake_.Closed() == std::vector<std::string>{"page-own"}; }));
  // Only what is closed, or belongs to no computer, is forgotten: whose page a
  // binding is cannot be told before its computer was reached.
  EXPECT_FALSE(Bindings().contains("own"));
  EXPECT_FALSE(Bindings().contains("gone"));
  EXPECT_TRUE(Bindings().contains("other"));
  EXPECT_TRUE(Bindings().contains("hosted"));

  ASSERT_TRUE(CreatePage(other).applied());
  TabService()->Sweep();
  EXPECT_TRUE(base::test::RunUntil([&] {
    return other_.Closed() == std::vector<std::string>{"page-other"};
  }));
  EXPECT_FALSE(Bindings().contains("other"));
  EXPECT_TRUE(Bindings().contains("hosted"));
}

// ---------------------------------------------------------------------------
// The picture socket on its own, against the stand-in.

// A tab watching a page of the fake computer, which says about it whatever a
// test has it say.
class MachineViewTest : public MachineFakeTest {
 protected:
  static base::DictValue EntryOf(int id,
                                 const std::string& url,
                                 const std::string& title) {
    return base::DictValue().Set("id", id).Set("url", url).Set("title", title);
  }

  // The page's history, the last entry current.
  void Show(base::ListValue entries, base::ListValue opened = {}) {
    const int last = static_cast<int>(entries.size()) - 1;
    ShowAt(last, std::move(entries), std::move(opened));
  }

  void ShowAt(int index, base::ListValue entries, base::ListValue opened = {}) {
    const std::string url = *entries[index].GetDict().FindString("url");
    const int revision = ++revision_;
    fake_.Set([&](FakeMachineServer& fake) {
      fake.view = base::DictValue()
                      .Set("history", base::DictValue()
                                          .Set("index", index)
                                          .Set("entries", std::move(entries)))
                      .Set("url", url)
                      .Set("documentGeneration", 0)
                      .Set("stateRevision", revision)
                      .Set("viewerProtocol", 2)
                      .Set("opened", std::move(opened));
    });
  }

  base::ListValue Entries(int count) {
    base::ListValue entries;
    entries.Append(EntryOf(1, page_.spec(), "One"));
    for (int i = 2; i <= count; ++i) {
      entries.Append(EntryOf(
          i, base::StrCat({"https://", base::NumberToString(i), ".example/"}),
          base::NumberToString(i)));
    }
    return entries;
  }

  // The page reports `count` tabs it opened, their IDs starting with `name`.
  void Opens(const std::string& name, int count) {
    base::ListValue opened;
    for (int i = 0; i < count; ++i) {
      const std::string id = name + base::NumberToString(i);
      opened.Append(base::DictValue()
                        .Set("openId", id)
                        .Set("pageId", "p-" + id)
                        .Set("url", "https://opened.example/")
                        .Set("foreground", false));
    }
    Show(Entries(1), std::move(opened));
  }

  // Moves the tab to the fake computer and waits until it takes input.
  void Watch() {
    ASSERT_TRUE(embedded_test_server()->Start());
    page_ = embedded_test_server()->GetURL("/title2.html");
    Show(Entries(1));
    ASSERT_EQ("", Pair(fake_.Link()));
    ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), page_));
    CloudTabHelper::CreateForWebContents(contents());
    CloudTabHelper::FromWebContents(contents())->set_machine_id(fake_.id());
    base::test::TestFuture<const std::string&> moved;
    TabService()->MoveTab(contents(), moved.GetCallback());
    ASSERT_EQ("", moved.Get());
    ASSERT_TRUE(base::test::RunUntil([&] {
      return fake_.sockets() > 0 &&
             content::EvalJs(contents(),
                             "!!document.querySelector('#keys') && "
                             "document.querySelector('#card').hidden",
                             content::EXECUTE_SCRIPT_DEFAULT_OPTIONS,
                             /*world_id=*/1)
                 .ExtractBool();
    }));
    // The picture is what is clicked; the fake computer sends none.
    ASSERT_TRUE(content::ExecJs(
        contents(), "document.querySelector('#surface').hidden = false",
        content::EXECUTE_SCRIPT_DEFAULT_OPTIONS, /*world_id=*/1));
    content::WaitForCopyableViewInWebContents(contents());
  }

  int Inputs() {
    int count = 0;
    for (const auto& seen : fake_.All("/viewer/command")) {
      count += seen.body.find("\"up\"") != std::string::npos;
    }
    return count;
  }

  // A click on the page, once the computer has it.
  void Click() {
    const int before = Inputs();
    content::SimulateMouseClickAt(contents(), 0,
                                  blink::WebMouseEvent::Button::kLeft,
                                  gfx::Point(60, 60));
    ASSERT_TRUE(base::test::RunUntil([&] { return Inputs() > before; }));
  }

  // Until the tab has asked a few more times.
  void AskedAgain() {
    const int before = fake_.Count("/viewer/command");
    ASSERT_TRUE(base::test::RunUntil(
        [&] { return fake_.Count("/viewer/command") >= before + 3; }));
  }

  std::set<std::string> ClosedPages() {
    const std::vector<std::string> closed = fake_.Closed();
    return std::set<std::string>(closed.begin(), closed.end());
  }

  int tabs() { return browser()->tab_strip_model()->count(); }

  GURL page_;
  int revision_ = 0;
};

// A computer that lists tabs without end costs a few requests, not all the
// memory there is.
IN_PROC_BROWSER_TEST_F(MachineViewTest, TakesOnlyAFewOfTheTabsAStateLists) {
  Watch();
  // Short IDs, so that the whole list is within the longest answer taken.
  base::ListValue opened;
  for (int i = 0; i < 20000; ++i) {
    const std::string id = base::NumberToString(i);
    opened.Append(
        base::DictValue().Set("openId", id).Set("pageId", id).Set("url", "x"));
  }
  Show(Entries(1), std::move(opened));
  ASSERT_TRUE(
      base::test::RunUntil([&] { return fake_.Closed().size() >= 32u; }));
  AskedAgain();
  EXPECT_EQ(32u, fake_.Closed().size());
  EXPECT_EQ(32u, ClosedPages().size());
  EXPECT_EQ(1, tabs());
}

IN_PROC_BROWSER_TEST_F(MachineViewTest, OneClickOpensAFewTabs) {
  Watch();
  Click();
  Opens("a", 10);
  ASSERT_TRUE(base::test::RunUntil([&] { return tabs() == 4; }));
  // However many states report more of them.
  Opens("b", 3);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return ClosedPages().contains("p-b2"); }));
  EXPECT_TRUE(ClosedPages().contains("p-b0"));
  EXPECT_EQ(4, tabs());

  // Nor can a computer have tabs without end while the person clicks away.
  for (int i = 0; i < 12; ++i) {
    const std::string name = "c" + base::NumberToString(i) + "-";
    Click();
    const int before = tabs();
    Opens(name, 3);
    ASSERT_TRUE(base::test::RunUntil([&] {
      return tabs() == std::min(before + 3, 31) &&
             (before < 31 || ClosedPages().contains("p-" + name + "2"));
    })) << tabs();
  }
  EXPECT_EQ(31, tabs());
}

IN_PROC_BROWSER_TEST_F(MachineViewTest,
                       OnlyWhatThePersonDidAddsToTheTabAndToHistory) {
  Watch();
  content::NavigationController& controller = contents()->GetController();
  const int entries = controller.GetEntryCount();
  const auto title_is = [&](const std::u16string& title) {
    return base::test::RunUntil(
        [&] { return contents()->GetTitle() == title; });
  };
  const auto visited = [&] {
    ui_test_utils::HistoryEnumerator history(browser()->GetProfile());
    return history.urls();
  };
  const std::vector<GURL> before = visited();

  // Nobody did anything: the tab follows, and neither its history nor the
  // browser's grows.
  Show(Entries(2));
  ASSERT_TRUE(title_is(u"2"));
  Show(Entries(3));
  ASSERT_TRUE(title_is(u"3"));
  EXPECT_EQ(GURL("https://3.example/"), contents()->GetVisibleURL());
  EXPECT_EQ(entries, controller.GetEntryCount());
  EXPECT_EQ(before, visited());

  // What follows a click is where the person went.
  Click();
  Show(Entries(4));
  ASSERT_TRUE(title_is(u"4"));
  EXPECT_TRUE(base::test::RunUntil(
      [&] { return controller.GetEntryCount() == entries + 1; }));

  // More entries than a tab has are not taken at all, a title only in part.
  Show(Entries(101));
  AskedAgain();
  EXPECT_EQ(u"4", contents()->GetTitle());
  base::ListValue long_title = Entries(4);
  long_title.back().GetDict().Set("title", std::string(100000, 'x'));
  Show(std::move(long_title));
  ASSERT_TRUE(title_is(std::u16string(4096, u'x')));
}

// Going back and forth between entries the tab has would be a visit each time.
IN_PROC_BROWSER_TEST_F(MachineViewTest, GoingBackAndForthAloneIsNoVisit) {
  Watch();
  content::NavigationController& controller = contents()->GetController();
  const int entries = controller.GetEntryCount();
  Click();
  Show(Entries(2));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return controller.GetEntryCount() == entries + 1; }));

  const auto visited = [&] {
    ui_test_utils::HistoryEnumerator history(browser()->GetProfile());
    return history.urls().size();
  };
  const size_t before = visited();
  for (int i = 0; i < 40; ++i) {
    const std::string name = base::StrCat({"n", base::NumberToString(i)});
    const std::string url = base::StrCat({"https://", name, ".example/"});
    base::ListValue both;
    both.Append(EntryOf(1, url, name));
    both.Append(EntryOf(2, url, name));
    ShowAt(i % 2, std::move(both));
    ASSERT_TRUE(base::test::RunUntil([&] {
      return contents()->GetTitle() == base::UTF8ToUTF16(name);
    })) << i;
  }
  // The click allows ten in all.
  EXPECT_LE(visited(), before + 9);
  EXPECT_EQ(entries + 1, controller.GetEntryCount());
}

class MachineViewerTest : public MachineFakeTest, public MachineViewer::Delegate {
 protected:
  struct Shown {
    std::vector<uint8_t> frame;
    base::TimeTicks at;
  };

  void SetUpOnMainThread() override {
    MachineFakeTest::SetUpOnMainThread();
    network_ = std::make_unique<MachineNetwork>(
        "127.0.0.1", static_cast<uint16_t>(fake_port_), fake_.id());
    viewer_ = std::make_unique<MachineViewer>(this);
  }

  void TearDownOnMainThread() override {
    viewer_.reset();
    network_.reset();
    MachineFakeTest::TearDownOnMainThread();
  }

  // machines::MachineViewer::Delegate:
  void RequestViewerTicket() override {
    ++asked_;
    if (tickets_.empty()) {
      return;
    }
    const std::string ticket = tickets_.front();
    tickets_.erase(tickets_.begin());
    if (ticket.empty()) {
      viewer_->RetryLater();  // The request for one failed.
      return;
    }
    Connect(ticket);
  }
  void ShowViewerFrame(std::vector<uint8_t> frame,
                       base::OnceClosure shown) override {
    shown_.push_back({std::move(frame), base::TimeTicks::Now()});
    std::move(shown).Run();
  }

  GURL Url(const char* scheme = "wss") const {
    return GURL(base::StrCat({scheme, "://127.0.0.1:",
                              base::NumberToString(fake_port_), "/viewer/ws"}));
  }
  void Connect(const std::string& ticket) {
    viewer_->Connect(network_->network_context(), Url(), ticket);
  }

  int Frames(uint8_t kind) const {
    return std::ranges::count_if(shown_, [&](const Shown& shown) {
      return shown.frame == std::vector<uint8_t>{kind};
    });
  }

  // The longest time without a picture.
  base::TimeDelta LongestGap() const {
    base::TimeDelta longest;
    for (size_t i = 1; i < shown_.size(); ++i) {
      longest = std::max(longest, shown_[i].at - shown_[i - 1].at);
    }
    return longest;
  }

  // From the old socket to the new one without a pause, and the old one ends.
  void ExpectHandover() {
    ASSERT_TRUE(base::test::RunUntil([&] { return Frames(2) >= 5; }));
    EXPECT_TRUE(
        base::test::RunUntil([&] { return fake_.open_sockets() == 1; }));
    EXPECT_GT(Frames(1), 5);
    const auto first_new = std::ranges::find(
        shown_, std::vector<uint8_t>{2}, &Shown::frame);
    EXPECT_EQ(0, std::ranges::count(first_new, shown_.end(),
                                    std::vector<uint8_t>{1}, &Shown::frame));
    EXPECT_LT(LongestGap(), base::Milliseconds(900));
  }

  std::unique_ptr<MachineNetwork> network_;
  std::unique_ptr<MachineViewer> viewer_;
  std::vector<std::string> tickets_;
  std::vector<Shown> shown_;
  int asked_ = 0;
};

IN_PROC_BROWSER_TEST_F(MachineViewerTest, KeepsThePictureAcrossARenewal) {
  base::AutoReset<base::TimeDelta> soon(&MachineViewer::renew_every(),
                                        base::Seconds(3));
  tickets_ = {"late"};
  Connect("steady");
  ExpectHandover();
  EXPECT_EQ(1, asked_);
}

IN_PROC_BROWSER_TEST_F(MachineViewerTest,
                       KeepsThePictureWhileARenewalIsTriedAgain) {
  base::AutoReset<base::TimeDelta> soon(&MachineViewer::renew_every(),
                                        base::Seconds(2));
  // No ticket, then a socket that fails, then one that works.
  tickets_ = {"", "refused", "late"};
  Connect("steady");
  ExpectHandover();
  EXPECT_EQ(3, asked_);
  EXPECT_EQ(3, fake_.sockets());
}

IN_PROC_BROWSER_TEST_F(MachineViewerTest, TakesMessagesUpToTheirLimits) {
  Connect("split");
  ASSERT_TRUE(base::test::RunUntil([&] { return !shown_.empty(); }));
  EXPECT_EQ((std::vector<uint8_t>{7, 8, 9, 10}), shown_[0].frame);
  // Text over 8 KiB, and a picture over 16 MiB, end the socket.
  Connect("bigtext");
  ASSERT_TRUE(base::test::RunUntil([&] { return asked_ == 1; }));
  Connect("bigframe");
  ASSERT_TRUE(base::test::RunUntil([&] { return asked_ == 2; }));
  EXPECT_EQ(1u, shown_.size());
}

// With the network service in this process, what it calls a broken message can
// be seen.
class MachineViewerMessageTest : public MachineViewerTest {
 protected:
  MachineViewerMessageTest() { content::ForceInProcessNetworkService(); }
};

IN_PROC_BROWSER_TEST_F(MachineViewerMessageTest,
                       DoesNotConnectWithoutAGoodAddress) {
  network::mojom::NetworkContext* context = network_->network_context();
  ASSERT_TRUE(context);
  mojo::test::BadMessageObserver bad_message;
  const auto refused = [&](const GURL& url, const std::string& ticket) {
    const int before = asked_;
    viewer_->Connect(network_->network_context(), url, ticket);
    EXPECT_TRUE(base::test::RunUntil([&] { return asked_ == before + 1; }))
        << url << " " << ticket;
    network_->network_context();
    EXPECT_EQ(1, network_->contexts_for_testing()) << url << " " << ticket;
  };
  refused(GURL(), "steady");
  refused(Url("ws"), "steady");
  refused(Url(), "");
  refused(Url(), "a b");
  refused(Url(), "a,b");
  refused(Url(), std::string(257, 'a'));
  EXPECT_EQ(0, fake_.sockets());
  EXPECT_FALSE(bad_message.got_bad_message());
  // The same context still works.
  Connect("steady");
  EXPECT_TRUE(base::test::RunUntil([&] { return Frames(1) > 0; }));
  EXPECT_EQ(1, network_->contexts_for_testing());
}

// ---------------------------------------------------------------------------
// The real program.

class MachineProgramTest : public MachineBrowserTest {
 protected:
  MachineProgramTest() {
    // So that every request and connection of the browser can be seen.
    content::ForceInProcessNetworkService();
  }

  void SetUp() override {
    path_ = base::Environment::Create()
                ->GetVar("CLOUD_CHROME_TEST_MACHINE")
                .value_or("");
    if (path_.empty()) {
      GTEST_SKIP() << "No machine program.";
    }
    // The picture is read back, so drawing must happen.
    EnablePixelOutput();
    MachineBrowserTest::SetUp();
  }

  void SetUpOnMainThread() override {
    MachineBrowserTest::SetUpOnMainThread();
    embedded_test_server()->RegisterRequestHandler(base::BindRepeating(
        [](const net::test_server::HttpRequest& request)
            -> std::unique_ptr<net::test_server::HttpResponse> {
          const bool opener = request.relative_url.starts_with("/opener");
          const bool form = request.relative_url.starts_with("/form");
          if (!opener && !form &&
              !request.relative_url.starts_with("/click")) {
            return nullptr;
          }
          auto response =
              std::make_unique<net::test_server::BasicHttpResponse>();
          response->set_content_type("text/html");
          if (opener) {
            response->set_content(
                "<title>Opener</title><button style='position:fixed;left:0;"
                "top:0;width:100%;height:100%;font-size:80px' "
                "onclick=\"window.open('/click?child')\">Open</button>");
            return response;
          }
          if (form) {
            // Not an input field: autofill would ask Google about it, as on
            // any site.
            response->set_content(
                "<title>Form</title><div contenteditable style='position:fixed;"
                "left:0;top:0;width:100%;height:100%;font-size:80px' oninput="
                "\"document.title='typed ' + this.textContent\"></div>");
            return response;
          }
          response->set_content(
              "<title>Waiting</title><button style='position:fixed;left:0;"
              "top:0;width:100%;height:100%;font-size:80px' "
              "onclick=\"document.title='clicked'\">Click me</button>");
          return response;
        }));
    ASSERT_TRUE(embedded_test_server()->Start());
    ASSERT_TRUE(machine_.Init(base::FilePath(path_)));
    machine_.Start();
  }

  void TearDownOnMainThread() override {
    {
      base::ScopedAllowBlockingForTesting blocking;
      base::ScopedAllowBaseSyncPrimitivesForTesting waiting;
      machine_.Stop();
    }
    CheckAddresses();
    MachineBrowserTest::TearDownOnMainThread();
  }

  bool opens_new_tab_page_ = false;

  // Every request and connection of this browser went to the machine or to the
  // test site.
  void CheckAddresses() {
    std::set<int> ports = machine_ports_;
    ports.insert(embedded_test_server()->port());
    for (const net::NetLogEntry& entry : log_.GetEntries()) {
      if (entry.type == net::NetLogEventType::URL_REQUEST_START_JOB) {
        const std::string* url = entry.params.FindString("url");
        if (!url || (!GURL(*url).SchemeIsHTTPOrHTTPS() &&
                     !GURL(*url).SchemeIsWSOrWSS())) {
          continue;
        }
        // The new tab page asks its search provider for things, whatever a
        // tab did before; the test's resolver lets none of it out.
        if (opens_new_tab_page_ && GURL(*url).DomainIs("google.com")) {
          continue;
        }
        EXPECT_EQ("127.0.0.1", GURL(*url).host()) << *url;
        EXPECT_TRUE(ports.contains(GURL(*url).EffectiveIntPort())) << *url;
      }
      if (entry.type == net::NetLogEventType::TCP_CONNECT_ATTEMPT) {
        if (const std::string* address = entry.params.FindString("address")) {
          int port = 0;
          EXPECT_TRUE(address->starts_with("127.0.0.1:")) << *address;
          base::StringToInt(address->substr(address->rfind(':') + 1), &port);
          EXPECT_TRUE(ports.contains(port)) << *address;
        }
      }
    }
  }

  // Pairs from a new link; the machine's id.
  std::string PairWithProgram() {
    const std::string link = machine_.Link();
    const std::optional<PairingLink> parsed = ParsePairingLink(link);
    EXPECT_TRUE(parsed) << "No link.";
    if (!parsed) {
      return std::string();
    }
    machine_ports_.insert(parsed->port);
    port_ = parsed->port;
    EXPECT_EQ("", Pair(link));
    return parsed->machine_id;
  }

  // Opens the test page on the machine in the current tab of `window`.
  std::string MoveTo(const std::string& id,
                     BrowserWindowInterface* window = nullptr) {
    window = window ? window : browser();
    EXPECT_TRUE(ui_test_utils::NavigateToURL(
        window, embedded_test_server()->GetURL("/click")));
    content::WebContents* tab =
        window->GetTabStripModel()->GetActiveWebContents();
    CloudTabHelper::CreateForWebContents(tab);
    CloudTabHelper::FromWebContents(tab)->set_machine_id(id);
    base::test::TestFuture<const std::string&> moved;
    CloudTabServiceFactory::GetForProfile(window->GetProfile())
        ->MoveTab(tab, moved.GetCallback());
    return moved.Get();
  }

  MachineNetwork* Network(const std::string& id) {
    return static_cast<MachineNetwork*>(
        registry()->CredentialsFor(id)->transport());
  }

  // So that only a picture drawn from now on counts.
  void ForgetThePicture() {
    ASSERT_TRUE(content::ExecJs(contents(), "delete document.body.dataset.drawn",
                                content::EXECUTE_SCRIPT_DEFAULT_OPTIONS,
                                /*world_id=*/1));
  }

  // Waits until a picture is drawn.
  void Drawn() {
    EXPECT_TRUE(content::ExecJs(contents(), R"(new Promise(resolve => {
          const canvas = document.querySelector('#surface');
          const check = () => {
            document.body?.dataset.drawn !== undefined && canvas &&
                    !canvas.hidden && canvas.width > 0
                ? resolve() : setTimeout(check, 50);
          };
          check();
        }))",
                                content::EXECUTE_SCRIPT_DEFAULT_OPTIONS,
                                /*world_id=*/1));
  }

  bool TitleIs(const std::u16string& title) {
    return base::test::RunUntil(
        [&] { return contents()->GetTitle() == title; });
  }

  void ClickThePage(content::WebContents* tab = nullptr) {
    tab = tab ? tab : contents();
    content::WaitForCopyableViewInWebContents(tab);
    content::InputEventAckWaiter ack(
        tab->GetPrimaryMainFrame()->GetRenderWidgetHost(),
        blink::WebInputEvent::Type::kMouseUp);
    content::SimulateMouseClickAt(tab, 0,
                                  blink::WebMouseEvent::Button::kLeft,
                                  gfx::Point(100, 100));
    ack.Wait();
  }

  void PressKey(char16_t character, ui::DomCode code, ui::KeyboardCode key) {
    content::SimulateKeyPress(contents(),
                              ui::DomKey::FromCharacter(character), code, key,
                              /*control=*/false, /*shift=*/false,
                              /*alt=*/false, /*command=*/false);
  }

  // Opens the menu of the active tab with the right mouse button.
  void RightClickTheTab() {
    ::views::View* tab =
        BrowserView::GetBrowserViewForBrowser(browser())
            ->tab_strip_view()
            ->GetTabAnchorView(
                browser()->tab_strip_model()->GetActiveTab()->GetHandle());
    ASSERT_TRUE(tab);
    ui::test::EventGenerator mouse(::views::GetRootWindow(tab->GetWidget()));
    mouse.MoveMouseTo(tab->GetBoundsInScreen().CenterPoint());
    mouse.ClickRightButton();
    ASSERT_TRUE(base::test::RunUntil(
        [] { return ::views::MenuController::GetActiveInstance(); }));
  }

  // Clicks the item `title` of the menu that is open.
  void PickInOpenMenu(const std::u16string& title) {
    ::views::MenuItemView* root = ::views::MenuController::GetActiveInstance()
                                    ->GetSelectedMenuItem()
                                    ->GetRootMenuItem();
    ::views::MenuItemView* picked = nullptr;
    std::vector<std::u16string> titles;
    for (::views::MenuItemView* item : root->GetSubmenu()->GetMenuItems()) {
      titles.push_back(item->title());
      if (item->title() == title) {
        picked = item;
      }
    }
    ASSERT_TRUE(picked) << base::JoinString(titles, u", ");
    ASSERT_TRUE(picked->GetEnabled());
    ui::test::EventGenerator mouse(::views::GetRootWindow(picked->GetWidget()));
    mouse.MoveMouseTo(picked->GetBoundsInScreen().CenterPoint());
    mouse.ClickLeftButton();
    ASSERT_TRUE(base::test::RunUntil(
        [] { return !::views::MenuController::GetActiveInstance(); }));
  }

  // Text or visibility of a part of the drawing page.
  std::string Part(const std::string& expression) {
    return content::EvalJs(contents(), expression,
                           content::EXECUTE_SCRIPT_DEFAULT_OPTIONS,
                           /*world_id=*/1)
        .ExtractString();
  }

  // The buttons of the card: the text of each one that shows.
  std::string CardButtons() {
    return Part(R"(document.querySelector('#card').hidden ? '' :
        ['#resume', '#here'].map(id => document.querySelector(id))
            .filter(button => !button.hidden)
            .map(button => button.textContent).join('|'))");
  }

  CloudTabHelper* Helper() {
    return CloudTabHelper::FromWebContents(contents());
  }

  CloudTabChip* Chip() {
    return CloudTabChip::From(*browser()->tab_strip_model()->GetActiveTab());
  }

  // Closes the current tab, with another one left, and opens it again.
  void CloseAndReopen() {
    CloudTabService::release_delay() = base::Milliseconds(100);
    TabStripModel* strip = browser()->tab_strip_model();
    ASSERT_TRUE(ui_test_utils::NavigateToURLWithDisposition(
        browser(), GURL("about:blank"),
        WindowOpenDisposition::kNewBackgroundTab,
        ui_test_utils::BROWSER_TEST_WAIT_FOR_LOAD_STOP));
    strip->CloseWebContentsAt(strip->active_index(),
                              TabCloseTypes::CLOSE_CREATE_HISTORICAL_TAB);
    ASSERT_EQ(1, strip->count());
    ASSERT_TRUE(base::test::RunUntil([&] { return Bindings().empty(); }));
    chrome::RestoreTab(browser());
    ASSERT_TRUE(base::test::RunUntil(
        [&] { return strip->count() == 2 && Helper(); }));
    content::WaitForLoadStop(contents());
  }

  net::RecordingNetLogObserver log_;
  MachineProgram machine_;
  std::string path_;
  std::set<int> machine_ports_;
  int port_ = 0;
};

IN_PROC_BROWSER_TEST_F(MachineProgramTest, OpensATabAndShowsAndClicksIt) {
  const std::string id = PairWithProgram();
  ASSERT_EQ(1u, registry()->List().size());
  ASSERT_EQ("", MoveTo(id));
  CloudTabHelper* helper = CloudTabHelper::FromWebContents(contents());
  ASSERT_TRUE(helper->showing_cloud());
  EXPECT_EQ(embedded_test_server()->GetURL("/click"),
            contents()->GetVisibleURL());
  // The picture comes over the browser process's socket: the page has no way
  // to the machine.
  Drawn();
  ASSERT_TRUE(TitleIs(u"Waiting"));

  // Renewed with itself: the same bearer, now good for longer.
  PairedCredentials* credentials = registry()->CredentialsFor(id);
  const std::string bearer = credentials->bearer_for_testing();
  ASSERT_FALSE(bearer.empty());
  const int connection = Session(id)->connection();
  const base::LiveTicks ends = credentials->expires_at_for_testing();
  constexpr int kMinute = 60 * 1000;
  machine_.SetClock(50 * kMinute);
  credentials->RenewForTesting();
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return credentials->expires_at_for_testing() > ends; }));
  EXPECT_EQ(bearer, credentials->bearer_for_testing());

  // More than an hour after the sign-in there, within the renewed time.
  const double before = credentials->NowMs();
  machine_.SetClock(70 * kMinute);
  credentials->RefreshClock();
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return credentials->NowMs() > before + 19 * kMinute; }));
  EXPECT_TRUE(CreatePage(id).applied());
  EXPECT_EQ(bearer, credentials->bearer_for_testing());
  EXPECT_EQ(connection, Session(id)->connection());
  // The picture goes on.
  ForgetThePicture();
  ClickThePage();
  ASSERT_TRUE(TitleIs(u"clicked"));
  Drawn();

  // Removing it here ends this browser's access there.
  base::test::TestFuture<bool> told;
  registry()->Remove(id, told.GetCallback());
  EXPECT_TRUE(told.Get());
  EXPECT_NE(std::string::npos,
            machine_.Run({"devices"}).find("No browser is paired"));
}

// A ticket answered while the session is being made again has no address to
// go with.
IN_PROC_BROWSER_TEST_F(MachineProgramTest, ATicketThatComesLateIsNotSent) {
  const std::string id = PairWithProgram();
  ASSERT_EQ("", MoveTo(id));
  Drawn();
  ASSERT_TRUE(TitleIs(u"Waiting"));
  CloudTabHelper* helper = CloudTabHelper::FromWebContents(contents());
  ASSERT_TRUE(helper->viewer_for_testing());
  const int socket =
      helper->viewer_for_testing()->delivering_socket_for_testing();
  ASSERT_GT(socket, 0);
  mojo::test::BadMessageObserver bad_message;
  helper->RequestStream();
  Session(id)->Reset();
  // The ticket is asked for again, which connects the session, and a new
  // socket brings the picture.
  ASSERT_TRUE(base::test::RunUntil([&] {
    return helper->viewer_for_testing() &&
           helper->viewer_for_testing()->delivering_socket_for_testing() >
               socket;
  }));
  EXPECT_FALSE(bad_message.got_bad_message());
}

IN_PROC_BROWSER_TEST_F(MachineProgramTest, SaysWhenItIsRemovedHere) {
  const std::string id = PairWithProgram();
  ASSERT_EQ("", MoveTo(id));
  Drawn();
  base::test::TestFuture<bool> told;
  registry()->Remove(id, told.GetCallback());
  EXPECT_TRUE(told.Get());
  CloudTabHelper* helper = CloudTabHelper::FromWebContents(contents());
  ASSERT_TRUE(base::test::RunUntil([&] { return helper->lost(); }));
  // Trying again says the same; opening it here still works.
  helper->Resume();
  EXPECT_TRUE(helper->lost());
  helper->BringBack();
  ASSERT_TRUE(content::WaitForLoadStop(contents()));
  EXPECT_TRUE(
      base::test::RunUntil([&] { return !helper->showing_cloud(); }));
}

// A machine speaks HTTP/1.1, so this browser has 6 connections to it, and
// every state request that is held open takes one.
IN_PROC_BROWSER_TEST_F(MachineProgramTest, SevenTabsLeaveInputItsWay) {
  // The hidden ones do not pause during the test.
  CloudTabHelper::timing().hidden_pause = base::Minutes(5);
  const std::string id = PairWithProgram();
  for (int i = 0; i < 7; ++i) {
    if (i) {
      chrome::AddTabAt(browser(), GURL(url::kAboutBlankURL), -1,
                       /*foreground=*/true);
    }
    ASSERT_EQ("", MoveTo(id)) << i;
  }
  Drawn();
  ASSERT_TRUE(TitleIs(u"Waiting"));
  const base::ElapsedTimer timer;
  ClickThePage();
  ASSERT_TRUE(TitleIs(u"clicked"));
  EXPECT_LT(timer.Elapsed(), base::Seconds(5));
}

// Windows stay shown, so here the number of held requests is what counts.
IN_PROC_BROWSER_TEST_F(MachineProgramTest, SevenWindowsLeaveInputItsWay) {
  const std::string id = PairWithProgram();
  BrowserWindowInterface* window = browser();
  for (int i = 0; i < 7; ++i) {
    if (i) {
      window = CreateBrowser(browser()->GetProfile());
    }
    ASSERT_EQ("", MoveTo(id, window)) << i;
  }
  content::WebContents* last =
      window->GetTabStripModel()->GetActiveWebContents();
  ASSERT_TRUE(
      base::test::RunUntil([&] { return last->GetTitle() == u"Waiting"; }));
  // Long enough for every window to have its state request waiting.
  base::RunLoop loop;
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, loop.QuitClosure(), base::Seconds(3));
  loop.Run();
  const base::ElapsedTimer timer;
  ASSERT_TRUE(base::test::RunUntil([&] {
    ClickThePage(last);
    return last->GetTitle() == u"clicked";
  }));
  EXPECT_LT(timer.Elapsed(), base::Seconds(5));
}

IN_PROC_BROWSER_TEST_F(MachineProgramTest, RefusesAnOldOrUsedCode) {
  const std::string expired = machine_.Link();
  machine_ports_.insert(ParsePairingLink(expired)->port);
  {
    MachinePairing pairing(registry());
    ASSERT_TRUE(Offer(pairing, expired).has_value());
    // Six minutes pass there: a code lasts five.
    machine_.SetClock(6 * 60 * 1000);
    const MachinePairing::Result result = Confirm(pairing);
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(
        "This link has expired. Get a new one on that computer: choose Add a "
        "browser under Settings > Machines, or run cloudchromium pair.",
        result.error());
    EXPECT_TRUE(pairing.code_refused());
  }
  EXPECT_TRUE(registry()->List().empty());
  machine_.SetClock(0);

  const std::string used = machine_.Link();
  ASSERT_EQ("", Pair(used));
  base::test::TestFuture<bool> told;
  registry()->Remove(ParsePairingLink(used)->machine_id, told.GetCallback());
  ASSERT_TRUE(told.Get());
  // Another key with the same code.
  EXPECT_NE(std::string::npos, Pair(used).find("This link has expired"));
}

IN_PROC_BROWSER_TEST_F(MachineProgramTest, SaysWhenItWasRemovedThere) {
  CloudTabHelper::timing().reconnect = base::Seconds(10);
  const std::string id = PairWithProgram();
  ASSERT_EQ("", MoveTo(id));
  Drawn();
  EXPECT_NE(std::string::npos,
            machine_.Run({"remove", "--all"}).find("no access"));
  CloudTabHelper* helper = CloudTabHelper::FromWebContents(contents());
  ASSERT_TRUE(base::test::RunUntil([&] { return helper->lost(); }));
  EXPECT_NE(std::string::npos,
            CreatePage(id).session_error.find(
                "no longer accepts this browser"));

  // Added again from a new link, the same tab can go on.
  const auto goes_on = [&] {
    ASSERT_EQ("", Pair(machine_.Link()));
    ASSERT_TRUE(base::test::RunUntil([&] {
      return Part("document.querySelector('#card-text').textContent")
                 .find("was paired again.") != std::string::npos;
    }));
    EXPECT_EQ("Try again|Open on This Computer", CardButtons());
    helper->Resume();
    ASSERT_TRUE(base::test::RunUntil([&] {
      return !helper->lost() && !helper->page_id().empty() &&
             CardButtons().empty();
    }));
    Drawn();
    ASSERT_TRUE(TitleIs(u"Waiting"));
  };
  goes_on();

  // Also after it was removed here, which only offered to open the tab here.
  base::test::TestFuture<bool> told;
  registry()->Remove(id, told.GetCallback());
  ASSERT_TRUE(told.Get());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return CardButtons() == "Open on This Computer"; }))
      << CardButtons();
  goes_on();
}

IN_PROC_BROWSER_TEST_F(MachineProgramTest,
                       NeverLoadsHereWhatOnlyThatComputerHas) {
  opens_new_tab_page_ = true;
  WithoutCloudBrowsing();
  const std::string id = PairWithProgram();
  registry()->Rename(id, "Test computer");
  ASSERT_EQ("", MoveTo(id));
  Drawn();
  ASSERT_TRUE(TitleIs(u"Waiting"));
  EXPECT_EQ("", Helper()->BringBackNote());
  // Without the test switch the test site is what it is: a local address.
  base::CommandLine::ForCurrentProcess()->RemoveSwitch(
      "cloudchromium-launcher-origin-for-testing");
  EXPECT_NE("", Helper()->BringBackNote());
  // The menu cannot say why, so it does not offer it.
  EXPECT_THAT(CloudMenu(), testing::IsEmpty());

  // The card says it before the button is pressed.
  CloseAndReopen();
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return CardButtons().starts_with("Continue on Test computer|"); }))
      << CardButtons();
  EXPECT_NE(std::string::npos,
            Part("document.querySelector('#card-text').textContent")
                .find("This address only works on that computer."));
  // An address typed in a tab that is not connected yet is that computer's too.
  const GURL typed = embedded_test_server()->GetURL("/opener");
  contents()->GetController().LoadURL(typed, content::Referrer(),
                                      ui::PAGE_TRANSITION_TYPED,
                                      std::string());
  ASSERT_TRUE(TitleIs(u"Opener"));
  EXPECT_TRUE(Helper()->showing_cloud());
  EXPECT_EQ(typed, contents()->GetVisibleURL());

  // Opening the tab here does not ask this computer for that address.
  Helper()->BringBack();
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return !Helper()->showing_cloud(); }));
  ASSERT_TRUE(content::WaitForLoadStop(contents()));
  EXPECT_EQ(GURL(chrome::kChromeUINewTabURL),
            contents()->GetLastCommittedURL());
}

IN_PROC_BROWSER_TEST_F(MachineProgramTest, CarriesOnAfterTheMachineRestarts) {
  const std::string id = PairWithProgram();
  ASSERT_EQ("", MoveTo(id));
  Drawn();
  ASSERT_TRUE(TitleIs(u"Waiting"));
  {
    base::ScopedAllowBlockingForTesting blocking;
    base::ScopedAllowBaseSyncPrimitivesForTesting waiting;
    machine_.Stop();
  }
  // So that only a picture from the restarted machine counts. Its document
  // numbers start again.
  ASSERT_TRUE(content::ExecJs(contents(), "delete document.body.dataset.drawn",
                              content::EXECUTE_SCRIPT_DEFAULT_OPTIONS,
                              /*world_id=*/1));
  machine_.Start();
  // The same key and port, a new session; the Space's tabs come back.
  ASSERT_TRUE(base::test::RunUntil([&] {
    CloudTabHelper* helper = CloudTabHelper::FromWebContents(contents());
    return !helper->lost() && Session(id)->ready() &&
           registry()->CredentialsFor(id)->bearer_for_testing().size() > 0 &&
           CreatePage(id).applied();
  }));
  Drawn();
  ASSERT_TRUE(base::test::RunUntil([&] {
    ClickThePage();
    return contents()->GetTitle() == u"clicked";
  }));
}

IN_PROC_BROWSER_TEST_F(MachineProgramTest, RefusesAMachineWithAnotherKey) {
  const std::string id = PairWithProgram();
  ASSERT_TRUE(CreatePage(id).applied());
  MachineProgram other;
  ASSERT_TRUE(other.Init(base::FilePath(path_)));
  {
    base::ScopedAllowBlockingForTesting blocking;
    base::ScopedAllowBaseSyncPrimitivesForTesting waiting;
    machine_.Stop();
  }
  // Another computer takes the address.
  other.Start(port_);
  ASSERT_FALSE(other.Link().empty());
  const CloudSession::Reply reply = CreatePage(id);
  EXPECT_EQ(
      "This is not the computer you paired with, so this browser stopped using "
      "it. If you replaced that computer, remove it here and pair again.",
      reply.session_error);
  EXPECT_NE(std::string::npos,
            other.Run({"devices"}).find("No browser is paired"));
}

class CountingSink : public analytics::RecorderSink {
 public:
  void RecordEvent(analytics::Event event,
                   std::optional<analytics::ErrorCode> code) override {
    events.push_back(event);
  }
  std::vector<analytics::Event> events;
};

// The whole way of a person who never turned Cloud browsing on.
IN_PROC_BROWSER_TEST_F(MachineProgramTest, MovesAndComesBackByTheTabMenu) {
  WithoutCloudBrowsing();
  CountingSink sink;
  analytics::ScopedRecorderSink recording(&sink);
  const std::string id = PairWithProgram();
  registry()->Rename(id, "Test computer");
  const GURL page = embedded_test_server()->GetURL("/click");
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), page));
  ASSERT_THAT(CloudMenu(),
              testing::ElementsAre(u"Move tab to Test computer"));
  ChooseInCloudMenu();
  CloudTabHelper* helper = Helper();
  ASSERT_TRUE(helper);
  EXPECT_THAT(CloudMenu(),
              testing::ElementsAre(u"Cancel move to Test computer"));
  ASSERT_TRUE(base::test::RunUntil([&] { return helper->showing_cloud(); }));
  Drawn();
  ASSERT_TRUE(TitleIs(u"Waiting"));
  EXPECT_EQ(id, helper->machine_id());
  EXPECT_EQ(page, contents()->GetVisibleURL());
  EXPECT_EQ(id, contents()->GetController().GetLastCommittedEntry()->GetURL()
                    .query());
  EXPECT_TRUE(CloudTabHelper::RunsOnOwnComputer(contents()));
  EXPECT_EQ(" - on Test computer", helper->AccessibleSuffix());
  ASSERT_EQ(1u, Bindings().size());
  EXPECT_EQ(id, *Bindings().begin()->second.GetDict().FindString("machineId"));

  EXPECT_EQ(u"Test computer", Chip()->text_for_testing());
  EXPECT_EQ(u"This tab is running on Test computer",
            Chip()->tooltip_for_testing());
  Chip()->OnClicked();
  ASSERT_TRUE(Chip()->bubble_for_testing());
  EXPECT_EQ(u"Test computer", Chip()
                                  ->bubble_for_testing()
                                  ->widget_delegate()
                                  ->GetWindowTitle());
  Chip()->bubble_for_testing()->CloseNow();

  EXPECT_THAT(CloudMenu(),
              testing::ElementsAre(u"Bring tab back to this computer"));
  ChooseInCloudMenu();
  ASSERT_TRUE(base::test::RunUntil([&] { return !helper->showing_cloud(); }));
  ASSERT_TRUE(content::WaitForLoadStop(contents()));
  EXPECT_EQ(page, contents()->GetLastCommittedURL());
  EXPECT_FALSE(CloudTabHelper::RunsOnOwnComputer(contents()));
  EXPECT_TRUE(Chip()->text_for_testing().empty());
  // A tab on a person's own computer is no use of the cloud.
  EXPECT_THAT(sink.events, testing::Not(testing::Contains(
                               analytics::Event::kTabMovedToCloud)));
}

IN_PROC_BROWSER_TEST_F(MachineProgramTest, OpensAnAddressTypedForThatComputer) {
  const std::string id = PairWithProgram();
  ASSERT_EQ("", MoveTo(id));
  Drawn();
  ASSERT_TRUE(TitleIs(u"Waiting"));
  // Without the test switch a local address cannot be moved; the tab that is
  // there already opens it there.
  base::CommandLine::ForCurrentProcess()->RemoveSwitch(
      "cloudchromium-launcher-origin-for-testing");
  const GURL local = embedded_test_server()->GetURL("/opener");
  EXPECT_FALSE(
      CloudTabHelper::CanMove(browser()->GetProfile(), local, id));
  contents()->GetController().LoadURL(local, content::Referrer(),
                                      ui::PAGE_TRANSITION_TYPED,
                                      std::string());
  ASSERT_TRUE(TitleIs(u"Opener"));
  // Not loaded here: the tab still shows the computer's page.
  EXPECT_TRUE(Helper()->showing_cloud());
  EXPECT_EQ(local, contents()->GetVisibleURL());
}

IN_PROC_BROWSER_TEST_F(MachineProgramTest, APageItOpensIsOnTheSameComputer) {
  WithoutCloudBrowsing();
  const std::string id = PairWithProgram();
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      browser(), embedded_test_server()->GetURL("/opener")));
  ChooseInCloudMenu();
  CloudTabHelper* helper = Helper();
  ASSERT_TRUE(base::test::RunUntil([&] { return helper->showing_cloud(); }));
  Drawn();
  ASSERT_TRUE(TitleIs(u"Opener"));
  TabStripModel* strip = browser()->tab_strip_model();
  ClickThePage();
  ASSERT_TRUE(base::test::RunUntil([&] { return strip->count() == 2; }));
  ASSERT_TRUE(base::test::RunUntil([&] {
    return Helper() && Helper()->showing_cloud() && !Helper()->page_id().empty();
  }));
  EXPECT_EQ(id, Helper()->machine_id());
  EXPECT_NE(helper->page_id(), Helper()->page_id());
  ASSERT_TRUE(TitleIs(u"Waiting"));
}

// Neither the Cloud browsing setting nor the account is an own computer's.
IN_PROC_BROWSER_TEST_F(MachineProgramTest, StaysWhenTheCloudIsNoLongerUsed) {
  PrefService* prefs = browser()->GetProfile()->GetPrefs();
  prefs->SetBoolean(prefs::kCloudChromeBrowsingEnabled, true);
  base::CommandLine::ForCurrentProcess()->RemoveSwitch(
      switches::kEnableCloudBrowsing);
  const std::string id = PairWithProgram();
  ASSERT_EQ("", MoveTo(id));
  Drawn();
  ASSERT_TRUE(TitleIs(u"Waiting"));
  const std::string own = Helper()->cloud_tab_id();
  const auto add_hosted = [&] {
    ScopedDictPrefUpdate(prefs, CloudTabService::kBindingsPref)
        ->Set("hosted", base::DictValue()
                            .Set("spaceId", "space")
                            .Set("pageId", "page")
                            .Set("lastUrl", "https://example.test/")
                            .Set("lastSeen", 0.0));
  };

  prefs->SetBoolean(prefs::kCloudChromeBrowsingEnabled, false);
  EXPECT_FALSE(Helper()->lost());
  EXPECT_TRUE(Helper()->showing_cloud());

  add_hosted();
  TabService()->set_account_for_testing("another");
  TabService()->OnCloudAccountChanged();
  EXPECT_FALSE(Bindings().contains("hosted"));
  EXPECT_TRUE(Bindings().contains(own));
  EXPECT_FALSE(Helper()->lost());
  ForgetThePicture();
  ClickThePage();
  ASSERT_TRUE(TitleIs(u"clicked"));
  Drawn();
}

IN_PROC_BROWSER_TEST_F(MachineProgramTest, AReopenedTabGoesBackToItsComputer) {
  WithoutCloudBrowsing();
  const std::string id = PairWithProgram();
  registry()->Rename(id, "Test computer");
  ASSERT_EQ("", MoveTo(id));
  Drawn();
  CloseAndReopen();
  EXPECT_EQ(id, Helper()->machine_id());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return CardButtons().starts_with("Continue on Test computer|"); }))
      << CardButtons();
  EXPECT_EQ(CloudTabHelper::State::kRestored, Helper()->state());
  Helper()->Resume();
  ASSERT_TRUE(base::test::RunUntil([&] {
    return !Helper()->lost() && !Helper()->page_id().empty() &&
           CardButtons().empty();
  }));
  Drawn();
  ASSERT_TRUE(TitleIs(u"Waiting"));
  EXPECT_EQ(id, *Bindings().begin()->second.GetDict().FindString("machineId"));
}

IN_PROC_BROWSER_TEST_F(MachineProgramTest, ARemovedComputersTabsOpenHere) {
  WithoutCloudBrowsing();
  const std::string id = PairWithProgram();
  const GURL page = embedded_test_server()->GetURL("/click");
  ASSERT_EQ("", MoveTo(id));
  Drawn();
  base::test::TestFuture<bool> told;
  registry()->Remove(id, told.GetCallback());
  // At once, whatever the computer answers.
  EXPECT_TRUE(Helper()->lost());
  EXPECT_TRUE(Bindings().empty());
  EXPECT_TRUE(told.Get());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return CardButtons() == "Open on This Computer"; }))
      << CardButtons();
  EXPECT_EQ("That computer was removed from this browser.",
            Part("document.querySelector('#card-text').textContent"));
  EXPECT_EQ(u"Removed computer", Chip()->text_for_testing());
  EXPECT_EQ(" - on a removed computer", Helper()->AccessibleSuffix());
  Chip()->OnClicked();
  ASSERT_TRUE(Chip()->bubble_for_testing());
  EXPECT_EQ(u"Open on This Computer",
            Chip()
                ->bubble_for_testing()
                ->widget_delegate()
                ->AsDialogDelegate()
                ->GetDialogButtonLabel(ui::mojom::DialogButton::kOk));
  Chip()->bubble_for_testing()->CloseNow();

  // Closed and opened again it says the same, and can only come here.
  CloseAndReopen();
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return Helper()->lost() &&
                   CardButtons() == "Open on This Computer"; }))
      << CardButtons();
  EXPECT_THAT(CloudMenu(),
              testing::ElementsAre(u"Bring tab back to this computer"));
  ChooseInCloudMenu();
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return !Helper()->showing_cloud(); }));
  ASSERT_TRUE(content::WaitForLoadStop(contents()));
  EXPECT_EQ(page, contents()->GetLastCommittedURL());
}

// ---------------------------------------------------------------------------
// chrome://settings/machines.

constexpr char kMachinesURL[] = "chrome://settings/machines";

// The shadow root of the Machines page, or nothing.
constexpr char kPageRoot[] =
    "document.querySelector('settings-ui')?.shadowRoot"
    ".querySelector('settings-main')?.shadowRoot"
    ".querySelector('settings-machines-page')?.shadowRoot";

// Waits until `condition`, about `root`, holds on the Machines page. Gives up
// with what the page says.
[[nodiscard]] bool WaitOnPage(content::WebContents* tab,
                              const std::string& condition) {
  const std::string said =
      content::EvalJs(tab, base::StrCat({R"(new Promise(resolve => {
        const until = Date.now() + 20000;
        const check = () => {
          const root = )",
                                         kPageRoot, R"(;
          let holds = false;
          try {
            holds = !!root && !!()",
                                         condition, R"();
          } catch (e) {}
          if (holds) {
            resolve('');
          } else if (Date.now() > until) {
            resolve(root ? [...root.querySelectorAll('settings-section')]
                               .map(s => s.textContent.replace(/\s+/g, ' '))
                               .join(' | ')
                         : 'No page.');
          } else {
            setTimeout(check, 50);
          }
        };
        check();
      }))"}))
          .ExtractString();
  EXPECT_EQ("", said) << condition;
  return said.empty();
}

// The words of the part `selector`, on one line, or "-" without it.
std::string TextOnPage(content::WebContents* tab, const std::string& selector) {
  return content::EvalJs(
             tab, base::StrCat({"(() => { const part = (", kPageRoot,
                                ").querySelector(",
                                base::GetQuotedJSONString(selector),
                                "); return part ? part.textContent.replace("
                                "/\\s+/g, ' ').trim() : '-'; })()"}))
      .ExtractString();
}

[[nodiscard]] bool WaitForText(content::WebContents* tab,
                               const std::string& selector,
                               const std::string& words) {
  return WaitOnPage(
      tab, base::StrCat({"root.querySelector(",
                         base::GetQuotedJSONString(selector),
                         ")?.textContent.replace(/\\s+/g, ' ').includes(",
                         base::GetQuotedJSONString(words), ")"}));
}

// Clicks the part `selector` once it is there.
void ClickOnPage(content::WebContents* tab, const std::string& selector) {
  const std::string part = base::StrCat(
      {"root.querySelector(", base::GetQuotedJSONString(selector), ")"});
  ASSERT_TRUE(WaitOnPage(tab, base::StrCat({part, " && !", part,
                                            ".disabled"})))
      << selector;
  ASSERT_TRUE(content::ExecJs(
      tab, base::StrCat({"(", kPageRoot, ").querySelector(",
                         base::GetQuotedJSONString(selector), ").click()"})));
}

void TypeOnPage(content::WebContents* tab,
                const std::string& selector,
                const std::string& words) {
  ASSERT_TRUE(WaitOnPage(
      tab, base::StrCat({"root.querySelector(",
                         base::GetQuotedJSONString(selector), ")"})))
      << selector;
  ASSERT_TRUE(content::ExecJs(
      tab, base::StrCat({"(async () => { const input = (", kPageRoot,
                         ").querySelector(",
                         base::GetQuotedJSONString(selector),
                         "); input.value = ",
                         base::GetQuotedJSONString(words),
                         "; await input.updateComplete; })()"})));
}

// Presses the left mouse button on the part `selector`, where it is on screen.
void PressOnPage(content::WebContents* tab, const std::string& selector) {
  const std::string part = base::StrCat(
      {"root.querySelector(", base::GetQuotedJSONString(selector), ")"});
  ASSERT_TRUE(WaitOnPage(tab, base::StrCat({part, " && !", part,
                                            ".disabled"})))
      << selector;
  const base::ListValue at =
      content::EvalJs(
          tab, base::StrCat({R"((async () => {
            const part = ()",
                             kPageRoot, ").querySelector(",
                             base::GetQuotedJSONString(selector), R"();
            part.scrollIntoView({block: 'center'});
            for (let i = 0; i < 3; ++i) {
              await new Promise(resolve => requestAnimationFrame(resolve));
            }
            const box = part.getBoundingClientRect();
            return [Math.round(box.x + box.width / 2),
                    Math.round(box.y + box.height / 2)];
          })())"}))
          .TakeValue()
          .TakeList();
  ASSERT_EQ(2u, at.size());
  content::WaitForCopyableViewInWebContents(tab);
  content::SimulateMouseClickAt(tab, 0, blink::WebMouseEvent::Button::kLeft,
                                gfx::Point(at[0].GetInt(), at[1].GetInt()));
}

// Whether the side menu of Settings offers the Machines page.
bool MenuOffersMachines(content::WebContents* tab) {
  return content::EvalJs(tab, R"(new Promise(resolve => {
        const check = () => {
          const item = document.querySelector('settings-ui')?.shadowRoot
              .querySelector('settings-menu')?.shadowRoot
              .querySelector('#machines');
          item ? resolve(!item.hidden) : setTimeout(check, 50);
        };
        check();
      }))")
      .ExtractBool();
}

// All of it as a person does it, with the mouse, the keyboard and the menu that
// a right click opens: add the computer by its link, move a tab, type, go on
// after the service there restarted, and remove the computer.
IN_PROC_BROWSER_TEST_F(MachineProgramTest, AsAPersonDoesIt) {
  WithoutCloudBrowsing();
  const std::string link = machine_.Link();
  const std::optional<PairingLink> parsed = ParsePairingLink(link);
  ASSERT_TRUE(parsed);
  machine_ports_.insert(parsed->port);
  const std::string id = parsed->machine_id;

  // Adds it. The dialog's field has the focus, so the link is just pasted.
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), GURL(kMachinesURL)));
  contents()->Focus();
  PressOnPage(contents(), "#machinesAdd");
  ASSERT_TRUE(WaitOnPage(contents(),
                         "root.activeElement?.id === 'machineLink'"));
  {
    ui::ScopedClipboardWriter clipboard(ui::ClipboardBuffer::kCopyPaste);
    clipboard.WriteText(base::UTF8ToUTF16(link));
  }
  contents()->Paste();
  ASSERT_TRUE(WaitOnPage(contents(),
                         "root.querySelector('#machineLink').value !== ''"));
  PressOnPage(contents(), "#machinesContinue");
  ASSERT_TRUE(WaitForText(contents(), "#machinesOffer", "127.0.0.1"));
  EXPECT_TRUE(registry()->List().empty());
  PressOnPage(contents(), "#machinesPair");
  ASSERT_TRUE(WaitOnPage(contents(),
                         "root.querySelector('.computer[data-state="
                         "connected]')"));
  ASSERT_EQ(1u, registry()->List().size());
  const std::u16string name = base::UTF8ToUTF16(registry()->List()[0].name);

  // Moves a tab by its menu.
  const GURL page = embedded_test_server()->GetURL("/form");
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), page));
  RightClickTheTab();
  PickInOpenMenu(base::StrCat({u"Move tab to ", name}));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return Helper() && Helper()->showing_cloud(); }));
  EXPECT_EQ(id, Helper()->machine_id());
  Drawn();
  ASSERT_TRUE(TitleIs(u"Form"));
  EXPECT_EQ(name, Chip()->text_for_testing());

  // Types.
  ClickThePage();
  PressKey('h', ui::DomCode::US_H, ui::VKEY_H);
  PressKey('i', ui::DomCode::US_I, ui::VKEY_I);
  ASSERT_TRUE(TitleIs(u"typed hi"));

  // The service there restarts. The page is loaded again and takes keys.
  {
    base::ScopedAllowBlockingForTesting blocking;
    base::ScopedAllowBaseSyncPrimitivesForTesting waiting;
    machine_.Stop();
  }
  ForgetThePicture();
  machine_.Start();
  ASSERT_TRUE(TitleIs(u"Form"));
  EXPECT_TRUE(Helper()->showing_cloud());
  EXPECT_FALSE(Helper()->lost());
  Drawn();
  ClickThePage();
  PressKey('y', ui::DomCode::US_Y, ui::VKEY_Y);
  PressKey('o', ui::DomCode::US_O, ui::VKEY_O);
  ASSERT_TRUE(TitleIs(u"typed yo"));

  // Removes the computer.
  ASSERT_TRUE(ui_test_utils::NavigateToURLWithDisposition(
      browser(), GURL(kMachinesURL), WindowOpenDisposition::kNewForegroundTab,
      ui_test_utils::BROWSER_TEST_WAIT_FOR_LOAD_STOP));
  PressOnPage(contents(), ".computer .remove");
  PressOnPage(contents(), "#machinesRemoveConfirm");
  ASSERT_TRUE(WaitOnPage(contents(), "root.querySelector('#machinesNone')"));
  EXPECT_TRUE(registry()->List().empty());
  EXPECT_TRUE(base::test::RunUntil([&] {
    return machine_.Run({"devices"}).find("No browser is paired") !=
           std::string::npos;
  }));
  EXPECT_EQ("-", TextOnPage(contents(), "#machinesNotTold"));

  // Its tab says so and comes back by its menu.
  browser()->tab_strip_model()->ActivateTabAt(0);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return CardButtons() == "Open on This Computer"; }));
  RightClickTheTab();
  PickInOpenMenu(u"Bring tab back to this computer");
  ASSERT_TRUE(
      base::test::RunUntil([&] { return !Helper()->showing_cloud(); }));
  ASSERT_TRUE(content::WaitForLoadStop(contents()));
  EXPECT_EQ(page, contents()->GetLastCommittedURL());
  EXPECT_FALSE(CloudTabHelper::RunsOnOwnComputer(contents()));
}

class MachineSettingsTest : public MachineFakeTest {
 protected:
  void OpenPage() {
    ASSERT_TRUE(
        ui_test_utils::NavigateToURL(browser(), GURL(kMachinesURL)));
    ASSERT_TRUE(WaitOnPage(contents(), "root.querySelector('#machinesAdd')"));
  }
  [[nodiscard]] bool Wait(const std::string& condition) {
    return WaitOnPage(contents(), condition);
  }
  [[nodiscard]] bool Says(const std::string& selector,
                          const std::string& words) {
    return WaitForText(contents(), selector, words);
  }
  std::string Read(const std::string& selector) {
    return TextOnPage(contents(), selector);
  }
  void Click(const std::string& selector) {
    ClickOnPage(contents(), selector);
  }
  void Type(const std::string& selector, const std::string& words) {
    TypeOnPage(contents(), selector, words);
  }
};

IN_PROC_BROWSER_TEST_F(MachineSettingsTest, AddsAComputerByItsLink) {
  WithoutCloudBrowsing();
  OpenPage();
  EXPECT_TRUE(MenuOffersMachines(contents()));
  EXPECT_TRUE(Says("#machinesNone", "No computer added yet."));
  EXPECT_TRUE(
      Says("#machinesCloud", "Optional. Hosted by us, needs approval"));

  Click("#machinesAdd");
  Type("#machineLink", fake_.Link());
  // Not saved for filling in again.
  ASSERT_TRUE(Wait(
      "root.querySelector('#machineLink').type === 'text' && "
      "root.querySelector('#machineLink').inputElement.autocomplete === "
      "'off'"));
  Click("#machinesContinue");
  ASSERT_TRUE(Says("#machinesOffer", "Fake machine \u00b7 127.0.0.1"));
  // Nothing is paired before the person says so.
  EXPECT_EQ(0, fake_.Count("/pair/redeem"));
  EXPECT_EQ("-", Read("#machinesOfferId"));
  EXPECT_EQ("Not mine", Read("#machinesAddCancel"));

  Click("#machinesPair");
  ASSERT_TRUE(Wait(
      "root.querySelector('.computer[data-state=connected]') && "
      "!root.querySelector('#machinesAddDialog')"));
  EXPECT_EQ(1u, registry()->List().size());
  EXPECT_EQ("Connected \u00b7 127.0.0.1", Read(".computer .status"));
  EXPECT_TRUE(Says("#machinesAdded", "Fake machine is added."));
  EXPECT_EQ("-", Read("#machinesNone"));

  // The hosted computer is set up on the Labs page.
  Click("#machinesCloudSetUp");
  EXPECT_TRUE(Wait("location.pathname === '/labs'"));
}

IN_PROC_BROWSER_TEST_F(MachineSettingsTest, AddsByAddressAndCodeOrNotAtAll) {
  OpenPage();
  EXPECT_TRUE(Says("#machinesCloud", "Cloud browsing is on for this profile."));
  Click("#machinesAdd");
  Click("#machinesTyped");
  Type("#machineAddress",
       base::StrCat({"127.0.0.1:", base::NumberToString(fake_.port())}));
  Type("#machineCode", "K7QM-4XPD");
  Click("#machinesContinue");
  // Without the link there is a number to compare.
  ASSERT_TRUE(Says("#machinesOfferId", fake_.id().substr(0, 8)));
  Click("#machinesAddCancel");
  ASSERT_TRUE(Wait("!root.querySelector('#machinesAddDialog')"));
  EXPECT_TRUE(registry()->List().empty());
  EXPECT_EQ(0, fake_.Count("/pair/redeem"));
}

IN_PROC_BROWSER_TEST_F(MachineSettingsTest, SaysWhyItCouldNotAdd) {
  OpenPage();
  Click("#machinesAdd");
  Type("#machineLink", "not a link");
  Click("#machinesContinue");
  ASSERT_TRUE(Wait("root.querySelector('#machinesAddError')"));
  EXPECT_NE("", Read("#machinesAddError"));
  // Another computer than the one the link is from.
  Type("#machineLink", fake_.Link(std::string(43, 'A')));
  Click("#machinesContinue");
  EXPECT_TRUE(
      Says("#machinesAddError", "This is not the computer the link is from."));
  EXPECT_TRUE(registry()->List().empty());
}

IN_PROC_BROWSER_TEST_F(MachineSettingsTest, KeepsTheLinkUntilTheComputerAnswers) {
  OpenPage();
  const std::string link = fake_.Link();
  {
    base::ScopedAllowBlockingForTesting allow;
    fake_.Stop();
  }
  Click("#machinesAdd");
  Type("#machineLink", link);
  EXPECT_EQ("Continue", Read("#machinesContinue"));
  Click("#machinesContinue");
  ASSERT_TRUE(Says("#machinesAddError", "is not answering"));
  EXPECT_TRUE(Wait(base::StrCat({"root.querySelector('#machineLink').value === ",
                                 base::GetQuotedJSONString(link)})));
  EXPECT_EQ("Try again", Read("#machinesContinue"));
  {
    base::ScopedAllowBlockingForTesting allow;
    ASSERT_TRUE(fake_.Start(fake_port_));
  }
  Click("#machinesContinue");
  ASSERT_TRUE(Wait("root.querySelector('#machinesOffer')"));

  // What can be tried again with the same code.
  fake_.Set([](FakeMachineServer& fake) {
    fake.redeem_refusal = "RATE_LIMITED";
  });
  Click("#machinesPair");
  ASSERT_TRUE(Says("#machinesAddError", "Try again in a minute."));
  EXPECT_EQ("Try again", Read("#machinesPair"));
  EXPECT_EQ("-", Read("#machinesNewLink"));

  // What cannot.
  fake_.Set([](FakeMachineServer& fake) {
    fake.redeem_refusal = "PAIRING_CODE_INVALID";
  });
  Click("#machinesPair");
  ASSERT_TRUE(Says("#machinesAddError", "This link has expired."));
  ASSERT_TRUE(Wait("!root.querySelector('#machinesPair')"));
  EXPECT_EQ("Paste a new link", Read("#machinesNewLink"));
  EXPECT_EQ("Cancel", Read("#machinesAddCancel"));
  Click("#machinesNewLink");
  EXPECT_TRUE(Wait("root.querySelector('#machineLink')?.value === '' && "
                   "!root.querySelector('#machinesAddError')"));
  EXPECT_TRUE(registry()->List().empty());
}

IN_PROC_BROWSER_TEST_F(MachineSettingsTest, SaysHowEachComputerIs) {
  ASSERT_EQ("", Pair(fake_.Link()));
  OpenPage();
  ASSERT_TRUE(Wait("root.querySelector('.computer[data-state=connected]')"));
  // What is said about it uses the name it has now.
  registry()->Rename(fake_.id(), "Studio Linux");

  {
    base::ScopedAllowBlockingForTesting allow;
    fake_.Stop();
  }
  ASSERT_TRUE(content::ExecJs(contents(), "chrome.send('cloudMachinesCheck')"));
  ASSERT_TRUE(Wait("root.querySelector('.computer[data-state=offline]')"));
  EXPECT_EQ("Asleep or offline \u00b7 127.0.0.1", Read(".computer .status"));
  EXPECT_TRUE(Says(".computer .detail", "Studio Linux is not answering."));

  {
    base::ScopedAllowBlockingForTesting allow;
    ASSERT_TRUE(fake_.Start(fake_port_));
  }
  fake_.Set([](FakeMachineServer& fake) {
    fake.tokens.clear();
    fake.removed = true;
  });
  ASSERT_TRUE(content::ExecJs(contents(), "chrome.send('cloudMachinesCheck')"));
  ASSERT_TRUE(Wait("root.querySelector('.computer[data-state=removed]')"));
  EXPECT_TRUE(Says(".computer .detail", "no longer accepts this browser."));
}

IN_PROC_BROWSER_TEST_F(MachineSettingsTest, RenamesAndRemoves) {
  ASSERT_EQ("", Pair(fake_.Link()));
  OpenPage();
  Click(".computer .rename");
  Type("#machineName", "Studio <Linux>");
  Click("#machinesRenameSave");
  ASSERT_TRUE(Says(".computer .name", "Studio"));
  ASSERT_EQ(1u, registry()->List().size());
  EXPECT_EQ(registry()->List()[0].name, Read(".computer .name"));

  Click(".computer .remove");
  ASSERT_TRUE(Wait("root.querySelector('#machinesRemoveDialog')"));
  EXPECT_TRUE(Says("#machinesRemoveDialog [slot=body]",
                   "Tabs that run there stay here and can be opened on this "
                   "computer."));
  EXPECT_EQ(1u, registry()->List().size());
  Click("#machinesRemoveConfirm");
  ASSERT_TRUE(Wait("!root.querySelector('.computer')"));
  EXPECT_TRUE(registry()->List().empty());
  EXPECT_TRUE(
      base::test::RunUntil([&] { return fake_.Count("/pair/leave") == 1; }));
  EXPECT_EQ("-", Read("#machinesNotTold"));

  // One that cannot be told: what to do there.
  ASSERT_EQ("", Pair(fake_.Link()));
  ASSERT_TRUE(Wait("root.querySelector('.computer')"));
  {
    base::ScopedAllowBlockingForTesting allow;
    fake_.Stop();
  }
  Click(".computer .remove");
  Click("#machinesRemoveConfirm");
  ASSERT_TRUE(Wait("root.querySelector('#machinesNotTold')"));
  // The way of a computer that was set up in Settings first.
  EXPECT_TRUE(Says("#machinesNotTold",
                   "open Settings > Machines and remove it there, or run "
                   "cloudchromium devices and then cloudchromium remove"));
  EXPECT_TRUE(registry()->List().empty());
}

IN_PROC_BROWSER_TEST_F(MachineSettingsTest, IsNotThereInAGuestWindow) {
  ASSERT_EQ("", Pair(fake_.Link()));
  EXPECT_FALSE(cloud_tabs::MayUseOwnMachines(
      browser()->GetProfile()->GetPrimaryOTRProfile(true)));
  BrowserWindowInterface* guest = CreateGuestBrowser();
  ASSERT_TRUE(ui_test_utils::NavigateToURL(guest, GURL(kMachinesURL)));
  content::WebContents* tab =
      guest->GetTabStripModel()->GetActiveWebContents();
  EXPECT_FALSE(MenuOffersMachines(tab));
  EXPECT_TRUE(content::EvalJs(tab, base::StrCat({"!(", kPageRoot, ")"}))
                  .ExtractBool());
}

IN_PROC_BROWSER_TEST_F(MachineSettingsTest, TheStatusPageListsEachComputer) {
  WithoutCloudBrowsing();
  ASSERT_EQ("", Pair(fake_.Link()));
  const auto row = [&] {
    return content::EvalJs(contents(), R"(new Promise(resolve => {
          const check = () => {
            const row = document.querySelector(
                'li[data-label="Computer: Fake machine"]');
            document.body.dataset.ready === 'true' && row
                ? resolve(row.dataset.state + '|' + row.dataset.detail + '|' +
                          document.querySelector('li').dataset.reason)
                : setTimeout(check, 50);
          };
          check();
        }))")
        .ExtractString();
  };
  ASSERT_TRUE(
      ui_test_utils::NavigateToURL(browser(), GURL(kCloudChromeStatusURL)));
  EXPECT_THAT(row(),
              testing::StartsWith("pass|Connected \u00b7 127.0.0.1|"));
  EXPECT_THAT(row(), testing::HasSubstr("Your own computers do not need it."));
  {
    base::ScopedAllowBlockingForTesting allow;
    fake_.Stop();
  }
  ASSERT_TRUE(content::ExecJs(contents(),
                              "document.querySelector('#refresh').click()"));
  EXPECT_THAT(row(),
              testing::StartsWith("fail|Asleep or offline \u00b7 127.0.0.1|"));
}

#if BUILDFLAG(IS_LINUX)

// "Let my other browsers use this computer", with a program that only says
// what the real one would: no system service is touched.
class MachineHostSettingsTest : public MachineSettingsTest {
 protected:
  void SetUpOnMainThread() override {
    MachineSettingsTest::SetUpOnMainThread();
    base::ScopedAllowBlockingForTesting allow;
    ASSERT_TRUE(directory_.CreateUniqueTempDir());
    const base::FilePath program = Path("program");
    std::string script = R"sh(#!/bin/sh
d="$FAKE_DIR"
link="cloudchromium-pair:127.0.0.1:7843#K7QM4XPD.@ID@"
show() {
  echo 'Pairing with This box'
  trap 'echo > "$d/withdrawn"; exit 130' TERM
  echo "Link   $link"
  echo 'Code   K7QM-4XPD'
  echo 'Works once. Expires in 4 minutes.'
  n=0
  while [ ! -f "$d/use" ] && [ $n -lt 600 ]; do
    if [ -f "$d/expire" ]; then
      rm "$d/expire"
      echo 'The code expired. Run `cloudchromium pair` for a new one.'
      exit 1
    fi
    sleep 0.1
    n=$((n+1))
  done
  rm -f "$d/use"
  echo > "$d/paired"
  echo 'Paired: Work laptop (me@example.test)'
}
echo "$*" >> "$d/calls"
case "$1" in
  status)
    if [ -f "$d/on" ]; then
      echo '{"running":true,"name":"This box","address":"100.101.102.103","checks":[{"ok":true,"text":"Fine"}]}'
    else
      echo '{"running":false}'
    fi ;;
  devices)
    if [ -f "$d/paired" ]; then
      echo '[{"id":"dev-1","name":"Work laptop","login":"me@example.test","pairedAtMs":1000,"lastUsedAtMs":2000}]'
    else
      echo '[]'
    fi ;;
  setup)
    if [ -f "$d/broken" ]; then
      echo '  FIX   Tailscale is not running.'
      echo '          Run: sudo tailscale up'
      exit 1
    fi
    echo '  ok    Tailscale is on'
    # Said when found, and again at the end.
    linger() {
      if [ -f "$d/nolinger" ]; then
        echo '  FIX   This system did not allow lingering. Run:'
        echo '          sudo loginctl enable-linger me'
      fi
    }
    linger
    while [ -f "$d/slow" ]; do sleep 0.1; done
    echo > "$d/on"
    linger
    show ;;
  pair) show ;;
  disable) rm -f "$d/on" ;;
  remove) rm -f "$d/paired" ;;
esac
)sh";
    base::ReplaceSubstringsAfterOffset(&script, 0, "@ID@",
                                       std::string(43, 'A'));
    ASSERT_TRUE(base::WriteFile(program, script));
    ASSERT_TRUE(base::SetPosixFilePermissions(program, 0700));
    MachineHost::SetProgramForTesting(
        program, {{"PATH", "/usr/bin:/bin"},
                  {"FAKE_DIR", directory_.GetPath().value()}});
  }

  base::FilePath Path(const char* name) {
    return directory_.GetPath().AppendASCII(name);
  }
  void Mark(const char* name) {
    base::ScopedAllowBlockingForTesting allow;
    ASSERT_TRUE(base::WriteFile(Path(name), ""));
  }
  void Unmark(const char* name) {
    base::ScopedAllowBlockingForTesting allow;
    ASSERT_TRUE(base::DeleteFile(Path(name)));
  }
  bool Marked(const char* name) {
    base::ScopedAllowBlockingForTesting allow;
    return base::PathExists(Path(name));
  }
  std::string Calls() {
    base::ScopedAllowBlockingForTesting allow;
    std::string calls;
    base::ReadFileToString(Path("calls"), &calls);
    return calls;
  }

  base::ScopedTempDir directory_;
};

IN_PROC_BROWSER_TEST_F(MachineHostSettingsTest, TurnsThisComputerOnAndOff) {
  OpenPage();
  ASSERT_TRUE(Says("#machinesHostState", "Off"));
  EXPECT_TRUE(Says("#machinesHostWarning",
                   "A paired browser has your full trust."));
  EXPECT_EQ("-", Read("#machinesHostAddBrowser"));

  // What cannot be done is said in the program's words.
  Mark("broken");
  Click("#machinesHostTurnOn");
  ASSERT_TRUE(Says("#machinesHostProblems", "Tailscale is not running."));
  EXPECT_TRUE(Says("#machinesHostProblems", "Run: sudo tailscale up"));
  Unmark("broken");

  Click("#machinesHostTurnOn");
  ASSERT_TRUE(Says("#machinesHostLink",
                   "cloudchromium-pair:127.0.0.1:7843#K7QM4XPD."));
  // As long as the program says.
  EXPECT_TRUE(Says("#machinesHostLinkHelp", "It works once, for 4 minutes."));
  EXPECT_TRUE(Says("#machinesHostCode", "K7QM-4XPD"));
  EXPECT_TRUE(Says("#machinesHostCode", "127.0.0.1:7843"));
  EXPECT_TRUE(Says("#machinesHostCode", "AAAAAAAA"));
  EXPECT_TRUE(Says("#machinesHostState",
                   "On \u00b7 This box \u00b7 100.101.102.103"));
  EXPECT_EQ("-", Read("#machinesHostProblems"));

  Mark("use");
  ASSERT_TRUE(
      Says("#machinesHostPaired", "Paired: Work laptop (me@example.test)"));
  ASSERT_TRUE(Says(".browser .name", "Work laptop"));
  EXPECT_TRUE(Says(".browser", "me@example.test"));
  EXPECT_EQ("-", Read("#machinesHostLink"));

  Click(".browser .remove");
  Click("#machinesRemoveBrowserConfirm");
  ASSERT_TRUE(Wait("root.querySelector('#machinesHostNoBrowsers')"));
  EXPECT_THAT(Calls(), testing::HasSubstr("remove --id dev-1\n"));

  Click("#machinesHostTurnOff");
  ASSERT_TRUE(Says("#machinesHostState", "Off"));
  // Never `uninstall`: it deletes the installed CloudChromium.
  EXPECT_THAT(Calls(), testing::HasSubstr("disable\n"));
  EXPECT_THAT(Calls(), testing::Not(testing::HasSubstr("uninstall")));
}

IN_PROC_BROWSER_TEST_F(MachineHostSettingsTest, SaysEachProblemOnce) {
  Mark("nolinger");
  OpenPage();
  Click("#machinesHostTurnOn");
  ASSERT_TRUE(Wait("root.querySelector('#machinesHostLink')"));
  EXPECT_TRUE(
      Wait("root.querySelector('#machinesHostProblems').textContent"
           ".split('did not allow lingering').length === 2"));
}

IN_PROC_BROWSER_TEST_F(MachineHostSettingsTest,
                       SetupGoesOnWhenThePageIsLoadedAgain) {
  Mark("slow");
  OpenPage();
  Click("#machinesHostTurnOn");
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return Calls().find("setup\n") != std::string::npos; }));
  OpenPage();
  ASSERT_TRUE(Says("#machinesHostState", "Turning on"));
  Unmark("slow");
  ASSERT_TRUE(Wait("root.querySelector('#machinesHostLink')"));
  EXPECT_FALSE(Marked("withdrawn"));
}

IN_PROC_BROWSER_TEST_F(MachineHostSettingsTest, PointsToAddABrowserAfterACode) {
  Mark("on");
  OpenPage();
  Click("#machinesHostAddBrowser");
  ASSERT_TRUE(Wait("root.querySelector('#machinesHostLink')"));
  Mark("expire");
  ASSERT_TRUE(Says("#machinesHostProblems",
                   "The code expired. Choose Add a browser for a new one."));
  EXPECT_EQ("-", Read("#machinesHostLink"));
  EXPECT_TRUE(Wait("root.querySelector('#machinesHostAddBrowser')"));
}

IN_PROC_BROWSER_TEST_F(MachineHostSettingsTest, ACodeEndsWithThePage) {
  Mark("on");
  OpenPage();
  Click("#machinesHostAddBrowser");
  ASSERT_TRUE(Wait("root.querySelector('#machinesHostLink')"));
  Click("#machinesHostCancel");
  ASSERT_TRUE(Wait("!root.querySelector('#machinesHostLink')"));
  EXPECT_TRUE(base::test::RunUntil([&] { return Marked("withdrawn"); }));
  Unmark("withdrawn");

  Click("#machinesHostAddBrowser");
  ASSERT_TRUE(Wait("root.querySelector('#machinesHostLink')"));
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), GURL("about:blank")));
  EXPECT_TRUE(base::test::RunUntil([&] { return Marked("withdrawn"); }));
}

IN_PROC_BROWSER_TEST_F(MachineHostSettingsTest, SaysWhenThePackageHasNoProgram) {
  MachineHost::SetProgramForTesting(Path("missing"), {});
  OpenPage();
  EXPECT_TRUE(Says("#machinesHostNoProgram",
                   "does not include the program"));
  EXPECT_EQ("-", Read("#machinesHostTurnOn"));
  // The other half of the page works without it.
  EXPECT_TRUE(Wait("!root.querySelector('#machinesAdd').disabled"));
}

// The same page over the real program, without its setup, which would make a
// system service.
IN_PROC_BROWSER_TEST_F(MachineProgramTest, SettingsAddsAndRemovesABrowser) {
  ASSERT_TRUE(base::test::RunUntil([&] {
    return machine_.Run({"status", "--json"}).find("\"running\":true") !=
           std::string::npos;
  }));
  MachineHost::SetProgramForTesting(machine_.program(),
                                    machine_.Environment());
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), GURL(kMachinesURL)));
  ClickOnPage(contents(), "#machinesHostAddBrowser");
  ASSERT_TRUE(WaitOnPage(contents(), "root.querySelector('#machinesHostLink')"));
  const std::string link = TextOnPage(contents(), "#machinesHostLink");
  const std::optional<PairingLink> parsed = ParsePairingLink(link);
  ASSERT_TRUE(parsed);
  ASSERT_TRUE(WaitForText(contents(), "#machinesHostLinkHelp",
                          "It works once, for 5 minutes."));
  machine_ports_.insert(parsed->port);
  ASSERT_EQ("", Pair(link));
  ASSERT_TRUE(WaitForText(contents(), "#machinesHostPaired",
                          "Paired: Test browser"));
  ASSERT_TRUE(WaitForText(contents(), ".browser .name", "Test browser"));
  // The computer it now uses is in the other half of the page.
  ASSERT_TRUE(WaitOnPage(contents(),
                         "root.querySelector('.computer[data-state="
                         "connected]')"));

  ClickOnPage(contents(), ".browser .remove");
  ClickOnPage(contents(), "#machinesRemoveBrowserConfirm");
  ASSERT_TRUE(WaitOnPage(contents(),
                         "root.querySelector('#machinesHostNoBrowsers')"));
  ASSERT_TRUE(content::ExecJs(contents(), "chrome.send('cloudMachinesCheck')"));
  ASSERT_TRUE(WaitOnPage(contents(),
                         "root.querySelector('.computer[data-state="
                         "removed]')"));
  EXPECT_THAT(machine_.Run({"devices", "--json"}), testing::HasSubstr("[]"));
}

#endif  // BUILDFLAG(IS_LINUX)

}  // namespace
}  // namespace cloud_chrome::machines
