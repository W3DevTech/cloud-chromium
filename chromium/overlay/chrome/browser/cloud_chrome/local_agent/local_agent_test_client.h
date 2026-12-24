// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_TEST_CLIENT_H_
#define CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_TEST_CLIENT_H_

#include <optional>
#include <string>
#include <string_view>

#include "base/files/file_path.h"
#include "base/files/scoped_file.h"
#include "base/run_loop.h"
#include "base/task/thread_pool.h"
#include "base/test/bind.h"
#include "base/threading/thread_restrictions.h"
#include "base/values.h"

// A program that uses the local agent socket, for tests. Its calls block, so
// run them with OffThread(); the server answers on other threads.
namespace cloud_chrome::local_agent {

struct TestResponse {
  // 0: the connection closed without an answer.
  int status = 0;
  std::string body;

  base::DictValue Dict() const;
};

// One connection to the socket.
class TestConnection {
 public:
  explicit TestConnection(const base::FilePath& socket_path);
  ~TestConnection();

  bool connected() const { return socket_.is_valid(); }
  bool Send(std::string_view data);
  // The answer to a request with a content length.
  TestResponse ReadResponse();
  // The status of a streamed answer, after which ReadLine() gives its lines.
  int ReadStreamStatus();
  // The next line of the stream that is not a ping; unset when it closed.
  std::optional<std::string> ReadLine();
  // True when the server closes without sending anything more.
  bool ReadClosed();
  void Close() { socket_.reset(); }

 private:
  bool Fill();
  std::optional<std::string> TakeUntil(std::string_view end);

  base::ScopedFD socket_;
  std::string buffer_;
};

// A request as the MCP server sends it. `extra_headers` are whole lines, each
// ending in CRLF. An empty `token` sends no Authorization header.
std::string BuildRequest(std::string_view method,
                         std::string_view path,
                         std::string_view token,
                         std::string_view body,
                         std::string_view extra_headers = "",
                         std::string_view host = "localhost");

// Sends `request` on a new connection and reads the answer. Blocks.
TestResponse Exchange(const base::FilePath& socket_path,
                      std::string_view request);

// Runs blocking `call` on another thread while this one keeps working.
template <typename Call>
auto OffThread(Call call) {
  decltype(call()) result{};
  base::RunLoop run_loop(base::RunLoop::Type::kNestableTasksAllowed);
  base::ThreadPool::PostTaskAndReply(
      FROM_HERE, {base::MayBlock()},
      base::BindLambdaForTesting([&] { result = call(); }),
      run_loop.QuitClosure());
  run_loop.Run();
  return result;
}

}  // namespace cloud_chrome::local_agent

#endif  // CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_TEST_CLIENT_H_
