// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/local_agent/local_agent_server.h"

#include <unistd.h>

#include <optional>
#include <utility>

#include "base/functional/bind.h"
#include "base/strings/strcat.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/strings/stringprintf.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_protocol.h"
#include "net/base/net_errors.h"
#include "net/server/http_server_request_info.h"
#include "net/server/http_server_response_info.h"
#include "net/socket/unix_domain_server_socket_posix.h"
#include "net/traffic_annotation/network_traffic_annotation.h"

namespace cloud_chrome::local_agent {

namespace {

constexpr int kListenBacklog = 16;
// Room to receive a body somewhat over the limit and say so.
constexpr int kReceiveBufferBytes = 128 * 1024;
constexpr int kSendBufferBytes =
    LocalAgentServer::kMaxResponseBytes + 64 * 1024;
constexpr base::TimeDelta kStreamCloseDelay = base::Seconds(1);

constexpr net::NetworkTrafficAnnotationTag kTrafficAnnotation =
    net::DefineNetworkTrafficAnnotation("cloud_chrome_local_agent", R"(
      semantics {
        sender: "CloudChromium local agent connection"
        description:
          "Answers programs of the same user on this computer that drive an "
          "agent Space, over a Unix domain socket."
        trigger:
          "A program connects while 'Let agents on this computer use the "
          "browser' is on."
        data: "The address, title and text of pages in the agent's Space."
        destination: LOCAL
      }
      policy {
        cookies_allowed: NO
        setting: "chrome://settings/labs. Off by default."
        policy_exception_justification: "No enterprise policy yet."
      })");

bool IsAllowedPeer(uid_t allowed_uid,
                   const net::UnixDomainServerSocket::Credentials& peer) {
  return peer.user_id == allowed_uid;
}

struct RouteInfo {
  std::string_view path;
  std::string_view method;
  std::optional<LocalAgentServer::Route> route;  // Unset: /local/v1/info.
};

constexpr std::string_view kInfoPath = "/local/v1/info";

}  // namespace

LocalAgentServer::Config::Config() = default;
LocalAgentServer::Config::Config(const Config&) = default;
LocalAgentServer::Config& LocalAgentServer::Config::operator=(const Config&) =
    default;
LocalAgentServer::Config::~Config() = default;
LocalAgentServer::Events::Events() = default;
LocalAgentServer::Events::Events(const Events&) = default;
LocalAgentServer::Events& LocalAgentServer::Events::operator=(const Events&) =
    default;
LocalAgentServer::Events::~Events() = default;
LocalAgentServer::Connection::Connection() = default;
LocalAgentServer::Connection::~Connection() = default;

LocalAgentServer::LocalAgentServer(Config config, Events events)
    : config_(std::move(config)), events_(std::move(events)) {}

LocalAgentServer::~LocalAgentServer() {
  server_.reset();
  connections_.clear();
  struct stat info = {};
  if (!socket_path_.empty() &&
      lstat(socket_path_.value().c_str(), &info) == 0 &&
      info.st_dev == socket_device_ && info.st_ino == socket_inode_) {
    unlink(socket_path_.value().c_str());
  }
}

base::expected<base::FilePath, std::string> LocalAgentServer::Start() {
  auto path = PrepareSocketPath(config_.environment, config_.user_data_dir);
  if (!path.has_value()) {
    return path;
  }
  auto socket = std::make_unique<net::UnixDomainServerSocket>(
      base::BindRepeating(&IsAllowedPeer, config_.allowed_uid),
      /*use_abstract_namespace=*/false);
  if (socket->BindAndListen(path->value(), kListenBacklog) != net::OK) {
    return base::unexpected(std::string("The socket could not be opened."));
  }
  struct stat info = {};
  if (chmod(path->value().c_str(), 0600) != 0 ||
      lstat(path->value().c_str(), &info) != 0) {
    unlink(path->value().c_str());
    return base::unexpected(std::string("The socket could not be protected."));
  }
  socket_path_ = *path;
  socket_device_ = info.st_dev;
  socket_inode_ = info.st_ino;
  server_ = std::make_unique<net::HttpServer>(std::move(socket), this);
  return path;
}

LocalAgentServer::Connection* LocalAgentServer::Find(int connection_id) {
  auto it = connections_.find(connection_id);
  return it == connections_.end() ? nullptr : it->second.get();
}

void LocalAgentServer::CloseAfter(int connection_id, base::TimeDelta delay) {
  if (Connection* connection = Find(connection_id)) {
    connection->timer.Start(
        FROM_HERE, delay,
        base::BindOnce(&net::HttpServer::Close, base::Unretained(server_.get()),
                       connection_id));
  }
}

void LocalAgentServer::Respond(int connection_id,
                               int status,
                               std::string body) {
  Connection* connection = Find(connection_id);
  if (!server_ || !connection || connection->stream) {
    return;
  }
  if (body.size() > kMaxResponseBytes) {
    status = 500;
    body = ErrorBody("INTERNAL", "The answer is too large.");
  }
  connection->waiting = false;
  net::HttpServerResponseInfo response(
      static_cast<net::HttpStatusCode>(status));
  response.AddHeader("cache-control", "no-store");
  response.AddHeader("connection", "close");
  response.SetBody(body, "application/json");
  server_->SendResponse(connection_id, response, kTrafficAnnotation);
  // Closing here would drop what is not written yet: the client closes.
  CloseAfter(connection_id, config_.drain_timeout);
}

void LocalAgentServer::RespondError(int connection_id,
                                    int status,
                                    std::string_view code,
                                    std::string_view message) {
  Respond(connection_id, status, ErrorBody(code, message));
}

void LocalAgentServer::SendLine(int connection_id, std::string_view line) {
  const std::string data = base::StrCat({line, "\n"});
  server_->SendRaw(
      connection_id,
      base::StrCat({base::StringPrintf("%zx\r\n", data.size()), data, "\r\n"}),
      kTrafficAnnotation);
}

void LocalAgentServer::StartStream(int connection_id, std::string line) {
  Connection* connection = Find(connection_id);
  if (!server_ || !connection) {
    // The client left while the answer was made.
    events_.on_closed.Run(connection_id);
    return;
  }
  connection->waiting = false;
  connection->stream = true;
  connection->timer.Stop();
  // Before the first write: a write to a client that has gone closes the
  // connection at once, which frees `connection`.
  connection->ping_timer.Start(
      FROM_HERE, config_.ping_interval,
      base::BindRepeating(&LocalAgentServer::SendLine, base::Unretained(this),
                          connection_id,
                          std::string_view(R"({"type":"ping"})")));
  server_->SendRaw(connection_id,
                   "HTTP/1.1 200 OK\r\n"
                   "content-type: application/x-ndjson\r\n"
                   "transfer-encoding: chunked\r\n"
                   "cache-control: no-store\r\n"
                   "connection: close\r\n\r\n",
                   kTrafficAnnotation);
  SendLine(connection_id, line);
}

void LocalAgentServer::EndStream(int connection_id, std::string line) {
  Connection* connection = Find(connection_id);
  if (!server_ || !connection || !connection->stream) {
    return;
  }
  connection->ping_timer.Stop();
  SendLine(connection_id, line);
  server_->SendRaw(connection_id, "0\r\n\r\n", kTrafficAnnotation);
  CloseAfter(connection_id, kStreamCloseDelay);
}

void LocalAgentServer::OnConnect(int connection_id) {
  const bool full = connections_.size() >= kMaxConnections;
  connections_.emplace(connection_id, std::make_unique<Connection>());
  server_->SetReceiveBufferSize(connection_id, kReceiveBufferBytes);
  server_->SetSendBufferSize(connection_id, kSendBufferBytes);
  if (full) {
    RespondError(connection_id, 429, "TOO_MANY", "Too many connections.");
    server_->Close(connection_id);
    return;
  }
  CloseAfter(connection_id, config_.request_timeout);
}

std::string LocalAgentServer::InfoBody() const {
  return ToJson(
      base::DictValue()
          .Set("service", "cloudchromium-local-agent")
          .Set("protocolVersions", base::ListValue().Append(kProtocolVersion))
          .Set("browserId", BrowserIdFor(config_.user_data_dir))
          .Set("browserVersion", config_.browser_version)
          .Set("userDataDir", config_.user_data_dir.value()));
}

void LocalAgentServer::OnHttpRequest(int connection_id,
                                     const net::HttpServerRequestInfo& info) {
  Connection* connection = Find(connection_id);
  if (!connection) {
    return;
  }
  // One request at a time: a second one on a stream, or before the answer to
  // the first, ends the connection.
  if (connection->stream || connection->waiting) {
    server_->Close(connection_id);
    return;
  }
  connection->timer.Stop();

  size_t header_bytes = info.method.size() + info.path.size();
  for (const auto& [name, value] : info.headers) {
    header_bytes += name.size() + value.size() + 4;
    // No web page can open a Unix socket. These headers would mean one did.
    if (name == "origin" || base::StartsWith(name, "sec-fetch-")) {
      RespondError(connection_id, 403, "NOT_AUTHORIZED",
                   "Web pages cannot use this connection.");
      return;
    }
  }
  if (info.GetHeaderValue("host") != "localhost") {
    RespondError(connection_id, 403, "NOT_AUTHORIZED",
                 "The Host header must be localhost.");
    return;
  }
  if (header_bytes > kMaxHeaderBytes || info.data.size() > kMaxBodyBytes) {
    RespondError(connection_id, 413, "TOO_LARGE", "The request is too large.");
    return;
  }

  static constexpr RouteInfo kRoutes[] = {
      {kInfoPath, "GET", std::nullopt},
      {"/local/v1/session", "POST", Route::kSession},
      {"/local/v1/profiles", "GET", Route::kProfiles},
      {"/local/v1/mobile", "POST", Route::kMobile},
      {"/product/spaces", "GET", Route::kSpaces},
      {"/product/spaces/create", "POST", Route::kCreateSpace},
      {"/product/runtime", "POST", Route::kRuntime},
      {"/product/control/view", "POST", Route::kControlView},
      {"/product/commands", "POST", Route::kCommands},
  };
  const RouteInfo* found = nullptr;
  for (const RouteInfo& route : kRoutes) {
    if (info.path == route.path) {
      found = &route;
      break;
    }
  }
  if (!found) {
    RespondError(connection_id, 404, "NOT_FOUND", "Unknown route.");
    return;
  }
  if (info.method != found->method) {
    RespondError(connection_id, 405, "METHOD_NOT_ALLOWED",
                 "Method not allowed.");
    return;
  }
  if (found->method == "POST") {
    const std::vector<std::string_view> type = base::SplitStringPiece(
        info.headers.contains("content-type")
            ? std::string_view(info.headers.at("content-type"))
            : std::string_view(),
        ";", base::TRIM_WHITESPACE, base::SPLIT_WANT_ALL);
    if (type.empty() ||
        !base::EqualsCaseInsensitiveASCII(type[0], "application/json")) {
      RespondError(connection_id, 415, "INVALID_ARGUMENT",
                   "The content type must be application/json.");
      return;
    }
  }
  if (!found->route) {
    Respond(connection_id, 200, InfoBody());
    return;
  }

  Request request;
  request.connection_id = connection_id;
  request.route = *found->route;
  request.body = info.data;
  if (request.route != Route::kSession && request.route != Route::kProfiles) {
    const std::string authorization = info.GetHeaderValue("authorization");
    constexpr std::string_view kBearer = "Bearer ";
    if (!base::StartsWith(authorization, kBearer) ||
        authorization.size() == kBearer.size()) {
      RespondError(connection_id, 401, "SESSION_ENDED", "There is no session.");
      return;
    }
    request.token = authorization.substr(kBearer.size());
  }
  connection->waiting = true;
  events_.on_request.Run(std::move(request));
}

void LocalAgentServer::OnWebSocketRequest(
    int connection_id,
    const net::HttpServerRequestInfo& info) {
  server_->Close(connection_id);
}

void LocalAgentServer::OnWebSocketMessage(int connection_id, std::string data) {
}

void LocalAgentServer::OnClose(int connection_id) {
  if (connections_.erase(connection_id) > 0) {
    events_.on_closed.Run(connection_id);
  }
}

}  // namespace cloud_chrome::local_agent
