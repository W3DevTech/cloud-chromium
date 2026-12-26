// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/account/loopback_callback_server.h"

#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <string_view>
#include <utility>

#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/time/time.h"
#include "build/build_config.h"

namespace cloud_chrome::account {
namespace {

constexpr char kCompletedRedirectUri[] = "http://127.0.0.1:49152/complete";
constexpr size_t kMaxCallbackBytes = 16 * 1024;

void SendCallbackResponse(int client_fd, bool accepted) {
  if (accepted) {
    const std::string response =
        "HTTP/1.1 303 See Other\r\nLocation: " +
        std::string(kCompletedRedirectUri) +
        "\r\nCache-Control: no-store\r\nReferrer-Policy: no-referrer\r\n"
        "X-Content-Type-Options: nosniff\r\nContent-Length: 0\r\n"
        "Connection: close\r\n\r\n";
#if BUILDFLAG(IS_MAC)
    int no_sigpipe = 1;
    setsockopt(client_fd, SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe,
               sizeof(no_sigpipe));
#endif
#if BUILDFLAG(IS_LINUX)
    send(client_fd, response.data(), response.size(), MSG_NOSIGNAL);
#else
    send(client_fd, response.data(), response.size(), 0);
#endif
    return;
  }
  const std::string body = "This sign-in callback was rejected.";
  const std::string response =
      "HTTP/1.1 " + std::string(accepted ? "200 OK" : "400 Bad Request") +
      "\r\nContent-Type: text/plain; charset=utf-8\r\nCache-Control: "
      "no-store\r\n"
      "Referrer-Policy: no-referrer\r\nX-Content-Type-Options: nosniff\r\n"
      "Connection: close\r\nContent-Length: " +
      base::NumberToString(body.size()) + "\r\n\r\n" + body;
#if BUILDFLAG(IS_MAC)
  int no_sigpipe = 1;
  setsockopt(client_fd, SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe,
             sizeof(no_sigpipe));
#endif
#if BUILDFLAG(IS_LINUX)
  send(client_fd, response.data(), response.size(), MSG_NOSIGNAL);
#else
  send(client_fd, response.data(), response.size(), 0);
#endif
}

}  // namespace

base::ScopedFD CreateCallbackSocket() {
  base::ScopedFD socket_fd(socket(AF_INET, SOCK_STREAM, 0));
  if (!socket_fd.is_valid()) {
    return {};
  }
  fcntl(socket_fd.get(), F_SETFD, FD_CLOEXEC);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(49152);
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  int reuse_address = 1;
  setsockopt(socket_fd.get(), SOL_SOCKET, SO_REUSEADDR, &reuse_address,
             sizeof(reuse_address));
  if (bind(socket_fd.get(), reinterpret_cast<sockaddr*>(&address),
           sizeof(address)) != 0 ||
      listen(socket_fd.get(), 4) != 0) {
    return {};
  }
  return socket_fd;
}

std::optional<identity::LoginCallback> WaitForCallback(
    base::ScopedFD server_fd,
    std::string expected_state,
    std::shared_ptr<std::atomic_bool> cancelled) {
  const base::TimeTicks deadline = base::TimeTicks::Now() + base::Minutes(5);
  std::optional<identity::LoginCallback> accepted_callback;
  while (!cancelled->load() && base::TimeTicks::Now() < deadline) {
    pollfd ready{.fd = server_fd.get(), .events = POLLIN};
    const int wait_ms = static_cast<int>(std::min<int64_t>(
        (deadline - base::TimeTicks::Now()).InMilliseconds(), 500));
    if (poll(&ready, 1, std::max(wait_ms, 1)) <= 0) {
      continue;
    }
    base::ScopedFD client(accept(server_fd.get(), nullptr, nullptr));
    if (!client.is_valid()) {
      continue;
    }
    timeval timeout{.tv_sec = 2, .tv_usec = 0};
    setsockopt(client.get(), SOL_SOCKET, SO_RCVTIMEO, &timeout,
               sizeof(timeout));
    std::string request;
    std::array<char, 2048> buffer{};
    // Checking `cancelled` here too keeps a client that sends slowly from
    // holding the port after a cancel.
    while (!cancelled->load() && request.size() < kMaxCallbackBytes &&
           request.find("\r\n\r\n") == std::string::npos) {
      const ssize_t count = recv(client.get(), buffer.data(), buffer.size(), 0);
      if (count <= 0) {
        break;
      }
      request.append(buffer.data(), static_cast<size_t>(count));
    }
    const size_t headers_end = request.find("\r\n\r\n");
    if (headers_end == std::string::npos) {
      SendCallbackResponse(client.get(), false);
      continue;
    }
    const std::string_view headers(request.data(), headers_end);
    const size_t first_end = headers.find("\r\n");
    const std::string_view request_line = headers.substr(0, first_end);
    std::string_view host;
    for (const auto line : base::SplitStringPiece(
             first_end == std::string_view::npos
                 ? std::string_view()
                 : headers.substr(first_end + 2),
             "\r\n", base::KEEP_WHITESPACE, base::SPLIT_WANT_ALL)) {
      constexpr std::string_view kHostPrefix = "Host: ";
      if (base::StartsWith(line, kHostPrefix,
                           base::CompareCase::INSENSITIVE_ASCII)) {
        if (!host.empty()) {
          host = {};
          break;
        }
        host = line.substr(kHostPrefix.size());
      }
    }
    if (accepted_callback && host == "127.0.0.1:49152" &&
        request_line == "GET /complete HTTP/1.1") {
      const std::string body = "Sign-in complete. Return to Cloud Chromium.";
      const std::string response =
          "HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\n"
          "Cache-Control: no-store\r\nReferrer-Policy: no-referrer\r\n"
          "X-Content-Type-Options: nosniff\r\nConnection: "
          "close\r\nContent-Length: " +
          base::NumberToString(body.size()) + "\r\n\r\n" + body;
#if BUILDFLAG(IS_MAC)
      int no_sigpipe = 1;
      setsockopt(client.get(), SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe,
                 sizeof(no_sigpipe));
#endif
#if BUILDFLAG(IS_LINUX)
      send(client.get(), response.data(), response.size(), MSG_NOSIGNAL);
#else
      send(client.get(), response.data(), response.size(), 0);
#endif
      return accepted_callback;
    }
    auto callback = identity::ParseLoginCallbackRequest(
        request_line, host, expected_state);
    SendCallbackResponse(client.get(), callback.has_value());
    if (callback) {
      accepted_callback = std::move(callback);
    }
  }
  return std::nullopt;
}


}  // namespace cloud_chrome::account
