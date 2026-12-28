// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_SERVER_H_
#define CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_SERVER_H_

#include <sys/stat.h>
#include <sys/types.h>

#include <cstddef>
#include <map>
#include <memory>
#include <string>
#include <string_view>

#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "base/types/expected.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_socket_path.h"
#include "net/server/http_server.h"

namespace cloud_chrome::local_agent {

// HTTP/1.1 over a Unix domain socket that only the user's own processes can
// open. It checks what can be checked without knowing the browser (peer user,
// headers, sizes, routes) and hands the rest to `Events`. Lives on one
// sequence with an IO message pump.
class LocalAgentServer final : public net::HttpServer::Delegate {
 public:
  static constexpr size_t kMaxBodyBytes = 64 * 1024;
  static constexpr size_t kMaxHeaderBytes = 16 * 1024;
  static constexpr size_t kMaxResponseBytes = 8 * 1024 * 1024;
  static constexpr size_t kMaxConnections = 32;

  enum class Route {
    kSession,
    kSpaces,
    kCreateSpace,
    kRuntime,
    kControlView,
    kCommands,
    // The profiles agents may use; needs no session, like /local/v1/info.
    kProfiles,
    kMobile,
  };

  struct Request {
    int connection_id = 0;
    Route route = Route::kSession;
    // The bearer token; empty only for kSession and kProfiles.
    std::string token;
    std::string body;
  };

  struct Config {
    Config();
    Config(const Config&);
    Config& operator=(const Config&);
    ~Config();

    SocketPathEnvironment environment;
    base::FilePath user_data_dir;
    std::string browser_version;
    // Only a peer with this effective user id is accepted.
    uid_t allowed_uid = 0;
    // Time to send a complete request.
    base::TimeDelta request_timeout = base::Seconds(10);
    // Time a client has to read a response and close.
    base::TimeDelta drain_timeout = base::Seconds(30);
    base::TimeDelta ping_interval = base::Seconds(15);
  };

  struct Events {
    Events();
    Events(const Events&);
    Events& operator=(const Events&);
    ~Events();

    base::RepeatingCallback<void(Request)> on_request;
    // A connection that carried a request or a stream closed.
    base::RepeatingCallback<void(int)> on_closed;
  };

  LocalAgentServer(Config config, Events events);
  LocalAgentServer(const LocalAgentServer&) = delete;
  LocalAgentServer& operator=(const LocalAgentServer&) = delete;
  // Closes every connection and removes the socket.
  ~LocalAgentServer() override;

  // Opens the socket and returns its path, or why it could not.
  base::expected<base::FilePath, std::string> Start();

  // Answers a request with `body`, a JSON document.
  void Respond(int connection_id, int status, std::string body);
  // Answers a request with a stream of JSON lines that stays open.
  void StartStream(int connection_id, std::string line);
  // Sends the last line of a stream and closes it.
  void EndStream(int connection_id, std::string line);

  // net::HttpServer::Delegate:
  void OnConnect(int connection_id) override;
  void OnHttpRequest(int connection_id,
                     const net::HttpServerRequestInfo& info) override;
  void OnWebSocketRequest(int connection_id,
                          const net::HttpServerRequestInfo& info) override;
  void OnWebSocketMessage(int connection_id, std::string data) override;
  void OnClose(int connection_id) override;

 private:
  struct Connection {
    Connection();
    ~Connection();

    // Closes a connection that stays silent or does not read.
    base::OneShotTimer timer;
    base::RepeatingTimer ping_timer;
    // A request was handed out and not answered yet.
    bool waiting = false;
    bool stream = false;
  };

  Connection* Find(int connection_id);
  void CloseAfter(int connection_id, base::TimeDelta delay);
  void RespondError(int connection_id,
                    int status,
                    std::string_view code,
                    std::string_view message);
  void SendLine(int connection_id, std::string_view line);
  std::string InfoBody() const;

  const Config config_;
  const Events events_;
  base::FilePath socket_path_;
  // The socket file made by Start(), so that only that one is removed.
  dev_t socket_device_ = 0;
  ino_t socket_inode_ = 0;
  std::map<int, std::unique_ptr<Connection>> connections_;
  std::unique_ptr<net::HttpServer> server_;
};

}  // namespace cloud_chrome::local_agent

#endif  // CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_SERVER_H_
