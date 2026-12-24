// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/local_agent/local_agent_test_client.h"

#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include <utility>

#include "base/json/json_reader.h"
#include "base/posix/eintr_wrapper.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "build/build_config.h"

namespace cloud_chrome::local_agent {

base::DictValue TestResponse::Dict() const {
  return base::JSONReader::ReadDict(body, base::JSON_PARSE_RFC)
      .value_or(base::DictValue());
}

TestConnection::TestConnection(const base::FilePath& socket_path) {
  base::ScopedFD fd(socket(AF_UNIX, SOCK_STREAM, 0));
  struct sockaddr_un address = {};
  address.sun_family = AF_UNIX;
  if (!fd.is_valid() ||
      socket_path.value().size() >= sizeof(address.sun_path)) {
    return;
  }
  socket_path.value().copy(address.sun_path, sizeof(address.sun_path) - 1);
  // A test that goes wrong ends instead of hanging.
  struct timeval timeout = {.tv_sec = 30, .tv_usec = 0};
  setsockopt(fd.get(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
#if BUILDFLAG(IS_MAC)
  const int no_sigpipe = 1;
  setsockopt(fd.get(), SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe,
             sizeof(no_sigpipe));
#endif
  if (HANDLE_EINTR(connect(fd.get(),
                           reinterpret_cast<struct sockaddr*>(&address),
                           sizeof(address))) == 0) {
    socket_ = std::move(fd);
  }
}

TestConnection::~TestConnection() = default;

bool TestConnection::Send(std::string_view data) {
  while (!data.empty()) {
#if BUILDFLAG(IS_MAC)
    const int flags = 0;
#else
    const int flags = MSG_NOSIGNAL;
#endif
    const ssize_t sent =
        HANDLE_EINTR(send(socket_.get(), data.data(), data.size(), flags));
    if (sent <= 0) {
      return false;
    }
    data.remove_prefix(static_cast<size_t>(sent));
  }
  return true;
}

bool TestConnection::Fill() {
  char chunk[4096];
  const ssize_t got =
      HANDLE_EINTR(recv(socket_.get(), chunk, sizeof(chunk), 0));
  if (got <= 0) {
    return false;
  }
  buffer_.append(chunk, static_cast<size_t>(got));
  return true;
}

std::optional<std::string> TestConnection::TakeUntil(std::string_view end) {
  size_t at;
  while ((at = buffer_.find(end)) == std::string::npos) {
    if (!Fill()) {
      return std::nullopt;
    }
  }
  std::string taken = buffer_.substr(0, at);
  buffer_.erase(0, at + end.size());
  return taken;
}

TestResponse TestConnection::ReadResponse() {
  TestResponse response;
  const std::optional<std::string> head = TakeUntil("\r\n\r\n");
  if (!head || head->size() < 12) {
    return response;
  }
  base::StringToInt(head->substr(9, 3), &response.status);
  const std::string lower = base::ToLowerASCII(*head);
  constexpr std::string_view kLength = "content-length:";
  size_t length = 0;
  if (const size_t at = lower.find(kLength); at != std::string::npos) {
    const size_t from = at + kLength.size();
    base::StringToSizeT(
        base::TrimWhitespaceASCII(
            std::string_view(lower).substr(from, lower.find('\r', from) - from),
            base::TRIM_ALL),
        &length);
  }
  while (buffer_.size() < length && Fill()) {
  }
  response.body = buffer_.substr(0, length);
  buffer_.erase(0, response.body.size());
  return response;
}

int TestConnection::ReadStreamStatus() {
  const std::optional<std::string> head = TakeUntil("\r\n\r\n");
  int status = 0;
  if (head && head->size() >= 12) {
    base::StringToInt(head->substr(9, 3), &status);
  }
  return status;
}

std::optional<std::string> TestConnection::ReadLine() {
  while (true) {
    // One chunk carries one line.
    const std::optional<std::string> size = TakeUntil("\r\n");
    if (!size || *size == "0") {
      return std::nullopt;
    }
    std::optional<std::string> line = TakeUntil("\n");
    if (!line || !TakeUntil("\r\n")) {
      return std::nullopt;
    }
    if (*line != R"({"type":"ping"})") {
      return line;
    }
  }
}

bool TestConnection::ReadClosed() {
  if (!buffer_.empty()) {
    return false;
  }
  char chunk[16];
  return HANDLE_EINTR(recv(socket_.get(), chunk, sizeof(chunk), 0)) <= 0 &&
         errno != EAGAIN;
}

std::string BuildRequest(std::string_view method,
                         std::string_view path,
                         std::string_view token,
                         std::string_view body,
                         std::string_view extra_headers,
                         std::string_view host) {
  std::string request =
      base::StrCat({method, " ", path, " HTTP/1.1\r\nHost: ", host, "\r\n"});
  if (!token.empty()) {
    base::StrAppend(&request, {"Authorization: Bearer ", token, "\r\n"});
  }
  if (method == "POST") {
    if (extra_headers.find("Content-Type:") == std::string_view::npos) {
      base::StrAppend(&request, {"Content-Type: application/json\r\n"});
    }
    base::StrAppend(
        &request,
        {"Content-Length: ", base::NumberToString(body.size()), "\r\n"});
  }
  base::StrAppend(&request, {extra_headers, "\r\n", body});
  return request;
}

TestResponse Exchange(const base::FilePath& socket_path,
                      std::string_view request) {
  TestConnection connection(socket_path);
  if (!connection.connected()) {
    return TestResponse();
  }
  // A request that is too large may be cut off while it is still being sent.
  connection.Send(request);
  return connection.ReadResponse();
}

}  // namespace cloud_chrome::local_agent
