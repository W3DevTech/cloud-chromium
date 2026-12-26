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
#include "base/base_paths.h"
#include "base/command_line.h"
#include "base/environment.h"
#include "base/files/file.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/path_service.h"
#include "base/process/launch.h"
#include "base/process/process.h"
#include "base/run_loop.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "base/synchronization/lock.h"
#include "base/task/sequenced_task_runner.h"
#include "base/test/run_until.h"
#include "base/test/scoped_feature_list.h"
#include "base/test/scoped_command_line.h"
#include "base/test/test_future.h"
#include "base/test/test_timeouts.h"
#include "base/thread_annotations.h"
#include "base/threading/platform_thread.h"
#include "base/threading/thread_restrictions.h"
#include "base/time/time.h"
#include "base/timer/elapsed_timer.h"
#include "base/values.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_sessions.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_helper.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_service.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_service_factory.h"
#include "chrome/browser/cloud_chrome/machines/machine_network.h"
#include "chrome/browser/cloud_chrome/machines/machine_pairing.h"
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
#include "chrome/browser/ui/browser_tabstrip.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/common/chrome_switches.h"
#include "chrome/common/url_constants.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "chrome/test/base/ui_test_utils.h"
#include "components/network_session_configurator/common/network_switches.h"
#include "components/omnibox/browser/aim_eligibility_service_features.h"
#include "components/network_time/network_time_tracker.h"
#include "content/public/browser/network_service_util.h"
#include "content/public/browser/web_contents.h"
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
#include "third_party/re2/src/re2/re2.h"
#include "ui/gfx/geometry/point.h"
#include "url/gurl.h"
#include "url/url_constants.h"

namespace cloud_chrome::machines {
namespace {

using cloud_tabs::CloudSession;
using cloud_tabs::CloudSessions;
using cloud_tabs::CloudTabHelper;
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
    server_->StartAcceptingConnections();
    return true;
  }
  void Stop() { server_.reset(); }

  // Picture sockets that reached it, and those still open.
  int sockets() const { return sockets_; }
  int open_sockets() const { return open_sockets_; }

  int port() const { return server_->port(); }
  std::string id() const {
    return *MachineIdFromCertificate(*server_->GetCertificate());
  }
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
  int drop_answers = 0;
  int replaced = 0;
  double clock_offset_ms = 0;
  std::set<std::string> tokens;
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
      "Fake machine no longer accepts this browser. Remove it here and pair it "
      "again.",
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

// ---------------------------------------------------------------------------
// The picture socket on its own, against the stand-in.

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

// One machine's program with a home of its own.
class MachineProgram {
 public:
  ~MachineProgram() {
    base::ScopedAllowBlockingForTesting blocking;
    base::ScopedAllowBaseSyncPrimitivesForTesting waiting;
    Stop();
    End(pairing_);
  }

  bool Init(const base::FilePath& program) {
    base::ScopedAllowBlockingForTesting blocking;
    program_ = program;
    // Short: the control socket's path has a limit.
    if (!directory_.CreateUniqueTempDirUnderPath(
            base::FilePath("/tmp")) ||
        !base::PathService::Get(base::DIR_EXE, &browser_)) {
      return false;
    }
    browser_ = browser_.AppendASCII("CloudChromium");
    for (const char* name : {"home", "run", "state", "tmp"}) {
      const base::FilePath path = directory_.GetPath().AppendASCII(name);
      if (!base::CreateDirectory(path) ||
          !base::SetPosixFilePermissions(path, 0700)) {
        return false;
      }
    }
    return base::PathExists(program_) && base::PathExists(browser_);
  }

  void Start(int port = 0) {
    base::ScopedAllowBlockingForTesting blocking;
    port_ = port;
    serve_ = Launch("serve", Output("serve"));
  }

  void Stop() {
    if (!serve_.IsValid()) {
      return;
    }
    Run({"stop"});
    End(serve_);
  }

  // Runs a command to its end and gives what it said.
  std::string Run(const std::vector<std::string>& arguments) {
    base::ScopedAllowBlockingForTesting blocking;
    base::ScopedAllowBaseSyncPrimitivesForTesting waiting;
    const base::FilePath output = Output("command");
    base::Process process = Launch(arguments, output);
    int code = 0;
    if (!process.WaitForExitWithTimeout(TestTimeouts::action_max_timeout(),
                                        &code)) {
      process.Terminate(1, /*wait=*/true);
    }
    return Read(output);
  }

  // A new pairing link from `cloudchromium pair`, which then waits.
  std::string Link() {
    base::ScopedAllowBlockingForTesting blocking;
    base::ScopedAllowBaseSyncPrimitivesForTesting waiting;
    End(pairing_);
    std::string link;
    const base::TimeTicks deadline =
        base::TimeTicks::Now() + TestTimeouts::action_max_timeout();
    while (link.empty() && base::TimeTicks::Now() < deadline) {
      const base::FilePath output = Output("pair");
      pairing_ = Launch("pair", output);
      // Until it shows a link, or gave up because the service is not up yet.
      while (base::TimeTicks::Now() < deadline) {
        if (re2::RE2::PartialMatch(Read(output),
                                   "(cloudchromium-pair:\\S+)", &link)) {
          break;
        }
        int code = 0;
        if (pairing_.WaitForExitWithTimeout(base::Milliseconds(100), &code)) {
          break;
        }
      }
    }
    return link;
  }

  // Sets how far this machine's clock is ahead.
  void SetClock(int offset_ms) {
    base::ScopedAllowBlockingForTesting blocking;
    EXPECT_TRUE(base::WriteFile(directory_.GetPath().AppendASCII("clock"),
                                base::NumberToString(offset_ms)));
  }

 private:
  base::FilePath Output(const std::string& name) {
    return directory_.GetPath().AppendASCII(
        base::StrCat({name, base::NumberToString(++outputs_), ".log"}));
  }

  static std::string Read(const base::FilePath& path) {
    std::string text;
    base::ReadFileToString(path, &text);
    return text;
  }

  static void End(base::Process& process) {
    if (!process.IsValid()) {
      return;
    }
    int code = 0;
    if (!process.WaitForExitWithTimeout(base::Seconds(10), &code)) {
      process.Terminate(1, /*wait=*/true);
    }
    process.Close();
  }

  base::Process Launch(const std::string& command,
                       const base::FilePath& output) {
    return Launch(std::vector<std::string>{command}, output);
  }

  base::Process Launch(const std::vector<std::string>& arguments,
                       const base::FilePath& output) {
    base::CommandLine command_line(program_);
    for (const std::string& argument : arguments) {
      command_line.AppendArg(argument);
    }
    base::File file(output,
                    base::File::FLAG_CREATE_ALWAYS | base::File::FLAG_APPEND);
    const base::FilePath& root = directory_.GetPath();
    base::LaunchOptions options;
    // Nothing of this computer's own settings, sessions or folders.
    options.clear_environment = true;
    options.environment = {
        {"PATH", "/usr/bin:/bin"},
        {"HOME", root.AppendASCII("home").value()},
        {"XDG_RUNTIME_DIR", root.AppendASCII("run").value()},
        {"XDG_STATE_HOME", root.AppendASCII("state").value()},
        {"TMPDIR", root.AppendASCII("tmp").value()},
        {"CLOUD_CHROME_CHROME_BINARY", browser_.value()},
        {"CC_TEST_CLOCK_OFFSET_FILE", root.AppendASCII("clock").value()},
        {"CC_TEST_PORT", base::NumberToString(port_)},
    };
    options.fds_to_remap = {{file.GetPlatformFile(), 1},
                            {file.GetPlatformFile(), 2}};
    return base::LaunchProcess(command_line, options);
  }

  base::ScopedTempDir directory_;
  base::FilePath program_;
  base::FilePath browser_;
  base::Process serve_;
  base::Process pairing_;
  int port_ = 0;
  int outputs_ = 0;
};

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
          if (!request.relative_url.starts_with("/click")) {
            return nullptr;
          }
          auto response =
              std::make_unique<net::test_server::BasicHttpResponse>();
          response->set_content_type("text/html");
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
        "This link has expired. Run `cloudchromium pair` on that computer to "
        "get a new one.",
        result.error());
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

}  // namespace
}  // namespace cloud_chrome::machines
