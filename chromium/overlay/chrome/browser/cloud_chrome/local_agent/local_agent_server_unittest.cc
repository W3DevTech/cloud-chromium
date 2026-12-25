// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/local_agent/local_agent_server.h"

#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/run_loop.h"
#include "base/task/bind_post_task.h"
#include "base/test/bind.h"
#include "base/test/run_until.h"
#include "base/test/task_environment.h"
#include "base/threading/sequence_bound.h"
#include "base/threading/thread.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_test_client.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::local_agent {
namespace {

class LocalAgentServerTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(temp_.CreateUniqueTempDirUnderPath(base::FilePath("/tmp")));
    ASSERT_TRUE(thread_.StartWithOptions(
        base::Thread::Options(base::MessagePumpType::IO, 0)));
  }

  void StartServer(uid_t allowed_uid = geteuid(),
                   base::TimeDelta request_timeout = base::Seconds(10)) {
    LocalAgentServer::Config config;
    config.environment.uid = geteuid();
    config.environment.max_path_bytes = sizeof(sockaddr_un::sun_path);
    config.environment.tmp_dir = temp_.GetPath();
    config.user_data_dir = base::FilePath("/data/profile");
    config.browser_version = "1.2.3";
    config.allowed_uid = allowed_uid;
    config.request_timeout = request_timeout;
    LocalAgentServer::Events events;
    events.on_request = base::BindPostTaskToCurrentDefault(
        base::BindLambdaForTesting([this](LocalAgentServer::Request request) {
          OnRequest(std::move(request));
        }));
    events.on_closed = base::BindPostTaskToCurrentDefault(
        base::BindLambdaForTesting([this](int id) { closed_.push_back(id); }));
    server_ = base::SequenceBound<LocalAgentServer>(
        thread_.task_runner(), std::move(config), std::move(events));
    base::RunLoop run_loop;
    server_.AsyncCall(&LocalAgentServer::Start)
        .Then(base::BindLambdaForTesting(
            [&](base::expected<base::FilePath, std::string> result) {
              ASSERT_TRUE(result.has_value()) << result.error();
              path_ = *result;
              run_loop.Quit();
            }));
    run_loop.Run();
  }

  // Stands for the service: sessions stream, anything else is echoed.
  void OnRequest(LocalAgentServer::Request request) {
    requests_.push_back(request);
    if (request.route == LocalAgentServer::Route::kSession) {
      if (hold_sessions_) {
        return;
      }
      server_.AsyncCall(&LocalAgentServer::StartStream)
          .WithArgs(request.connection_id, std::string("first"));
      server_.AsyncCall(&LocalAgentServer::EndStream)
          .WithArgs(request.connection_id, std::string("last"));
      return;
    }
    server_.AsyncCall(&LocalAgentServer::Respond)
        .WithArgs(request.connection_id, 200, std::string("{}"));
  }

  TestResponse Send(const std::string& request) {
    return OffThread([&] { return Exchange(path_, request); });
  }

  int Status(std::string_view method,
             std::string_view path,
             std::string_view token = "t",
             std::string_view body = "{}",
             std::string_view headers = "",
             std::string_view host = "localhost") {
    return Send(BuildRequest(method, path, token, body, headers, host)).status;
  }

  base::test::TaskEnvironment task_environment_;
  base::ScopedTempDir temp_;
  base::Thread thread_{"server"};
  base::SequenceBound<LocalAgentServer> server_;
  base::FilePath path_;
  std::vector<LocalAgentServer::Request> requests_;
  std::vector<int> closed_;
  bool hold_sessions_ = false;
};

TEST_F(LocalAgentServerTest, SocketIsPrivateAndRemovedAgain) {
  StartServer();
  struct stat info = {};
  ASSERT_EQ(0, lstat(path_.value().c_str(), &info));
  EXPECT_TRUE(S_ISSOCK(info.st_mode));
  EXPECT_EQ(0600u, info.st_mode & 07777);
  ASSERT_EQ(0, lstat(path_.DirName().value().c_str(), &info));
  EXPECT_EQ(0700u, info.st_mode & 07777);

  server_.SynchronouslyResetForTest();
  EXPECT_FALSE(base::PathExists(path_));
}

TEST_F(LocalAgentServerTest, InfoNeedsNoSession) {
  StartServer();
  const TestResponse response =
      Send(BuildRequest("GET", "/local/v1/info", "", ""));
  EXPECT_EQ(200, response.status);
  const base::DictValue info = response.Dict();
  EXPECT_EQ("cloudchromium-local-agent", *info.FindString("service"));
  EXPECT_EQ("1.2.3", *info.FindString("browserVersion"));
  EXPECT_EQ("/data/profile", *info.FindString("userDataDir"));
  EXPECT_EQ(BrowserIdFor(base::FilePath("/data/profile")),
            *info.FindString("browserId"));
  EXPECT_TRUE(requests_.empty());
}

TEST_F(LocalAgentServerTest, ProfilesNeedNoSession) {
  StartServer();
  EXPECT_EQ(200, Status("GET", "/local/v1/profiles", "", ""));
  ASSERT_EQ(1u, requests_.size());
  EXPECT_EQ(LocalAgentServer::Route::kProfiles, requests_[0].route);
  EXPECT_EQ(403, Status("GET", "/local/v1/profiles", "", "",
                        "Origin: https://example.com\r\n"));
}

TEST_F(LocalAgentServerTest, RefusesWhatAWebPageWouldSend) {
  StartServer();
  EXPECT_EQ(403, Status("GET", "/local/v1/info", "", "",
                        "Origin: https://example.com\r\n"));
  EXPECT_EQ(403, Status("POST", "/product/commands", "t", "{}",
                        "Sec-Fetch-Site: same-origin\r\n"));
  EXPECT_EQ(403,
            Status("GET", "/local/v1/info", "", "", "", "evil.example.com"));
  // A WebSocket upgrade gets no answer.
  EXPECT_EQ(0, Status("GET", "/local/v1/info", "", "",
                      "Connection: Upgrade\r\nUpgrade: websocket\r\n"
                      "Sec-WebSocket-Version: 13\r\n"
                      "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"));
  EXPECT_TRUE(requests_.empty());
}

TEST_F(LocalAgentServerTest, ChecksRouteTypeSizeAndToken) {
  StartServer();
  EXPECT_EQ(404, Status("GET", "/json/version"));
  EXPECT_EQ(405, Status("GET", "/product/commands"));
  EXPECT_EQ(415, Status("POST", "/product/commands", "t", "{}",
                        "Content-Type: text/plain\r\n"));
  EXPECT_EQ(401, Status("GET", "/product/spaces", ""));
  EXPECT_EQ(413, Status("POST", "/product/commands", "t",
                        std::string(LocalAgentServer::kMaxBodyBytes + 1, 'a')));
  EXPECT_EQ(
      413,
      Status("GET", "/product/spaces", "t", "",
             "X-Pad: " + std::string(LocalAgentServer::kMaxHeaderBytes, 'a') +
                 "\r\n"));
  EXPECT_TRUE(requests_.empty());

  EXPECT_EQ(200, Status("GET", "/product/spaces", "secret"));
  ASSERT_EQ(1u, requests_.size());
  EXPECT_EQ("secret", requests_[0].token);
  EXPECT_EQ(LocalAgentServer::Route::kSpaces, requests_[0].route);
}

TEST_F(LocalAgentServerTest, ClosesASlowRequest) {
  StartServer(geteuid(), base::Milliseconds(100));
  EXPECT_TRUE(OffThread([&] {
    TestConnection connection(path_);
    connection.Send("POST /product/commands HTTP/1.1\r\nHost: localhost\r\n");
    return connection.ReadClosed();
  }));
  EXPECT_TRUE(requests_.empty());
}

TEST_F(LocalAgentServerTest, RefusesAnotherUser) {
  StartServer(geteuid() + 1);
  EXPECT_EQ(0, Status("GET", "/local/v1/info", "", ""));
}

// The client closes before its stream is started. The first write then fails
// and frees the connection while the stream is still being set up.
TEST_F(LocalAgentServerTest, ClientGoneBeforeTheStream) {
  StartServer();
  auto connection = std::make_unique<TestConnection>(path_);
  hold_sessions_ = true;
  connection->Send(BuildRequest("POST", "/local/v1/session", "", "{}"));
  ASSERT_TRUE(base::test::RunUntil([&] { return !requests_.empty(); }));
  // On the server's thread, so that it cannot see the close in between.
  server_.PostTaskWithThisObject(base::BindOnce(
      [](std::unique_ptr<TestConnection> client, int id,
         LocalAgentServer* server) {
        client.reset();
        server->StartStream(id, "first");
      },
      std::move(connection), requests_[0].connection_id));
  EXPECT_TRUE(base::test::RunUntil([&] { return !closed_.empty(); }));
  EXPECT_EQ(200, Status("GET", "/product/spaces", "secret"));
}

TEST_F(LocalAgentServerTest, Streams) {
  StartServer();
  const std::string request =
      BuildRequest("POST", "/local/v1/session", "", "{}");
  EXPECT_EQ("200 first last end", OffThread([&] {
              TestConnection connection(path_);
              connection.Send(request);
              std::string seen = std::to_string(connection.ReadStreamStatus()) +
                                 " " + connection.ReadLine().value_or("-") +
                                 " " + connection.ReadLine().value_or("-");
              return seen + (connection.ReadLine() ? " more" : " end");
            }));
}

}  // namespace
}  // namespace cloud_chrome::local_agent
