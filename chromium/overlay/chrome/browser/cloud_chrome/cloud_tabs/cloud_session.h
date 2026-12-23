// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_SESSION_H_
#define CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_SESSION_H_

#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "base/values.h"
#include "url/gurl.h"

namespace network {
class SimpleURLLoader;
}  // namespace network

namespace cloud_chrome::launcher {
struct SandboxStatus;
}  // namespace cloud_chrome::launcher

namespace cloud_chrome::cloud_tabs {

// The browser-wide connection to this install's cloud browser: it gets the
// sandbox from the launcher, opens the default Space, and sends every worker
// request with the Space's current lease. The sandbox belongs to the install,
// not to a profile, so one object serves all profiles. Credentials stay here.
class CloudSession {
 public:
  // One worker command, sent as a command envelope.
  struct Command {
    Command();
    Command(Command&&);
    Command& operator=(Command&&);
    ~Command();

    // "/product/commands", "/viewer/command" or "/viewer/session".
    std::string route;
    std::string method;
    base::DictValue params;
    std::string page_id;  // Empty for pages.create.
    // The document the command is about, when the worker must check it.
    std::optional<int> document_generation;
    // Never sent a second time, as for input.
    bool once = false;
    // How long the worker may take; the request waits a little longer.
    base::TimeDelta timeout = base::Seconds(10);
  };

  struct Reply {
    Reply();
    Reply(Reply&&);
    Reply& operator=(Reply&&);
    ~Reply();

    // The HTTP status, or -1 without an answer.
    int status = -1;
    base::DictValue body;
    // Set when the session itself could not be made ready.
    std::string session_error;

    // True for a command receipt with status "applied".
    bool applied() const;
    std::string error_code() const;
  };
  using ReplyCallback = base::OnceCallback<void(Reply)>;
  // `error` is empty once the session is ready.
  using ReadyCallback = base::OnceCallback<void(const std::string& error)>;

  CloudSession();
  CloudSession(const CloudSession&) = delete;
  CloudSession& operator=(const CloudSession&) = delete;
  ~CloudSession();

  // The session owned by GlobalFeatures, or null.
  static CloudSession* Get();

  void EnsureReady(ReadyCallback callback);

  // Makes the session ready if needed and sends the command. A request with no
  // answer is sent once more with the same body, so nothing happens twice. A
  // stale lease, a restarted worker, or a sandbox that sleeps or moved is
  // refreshed through the launcher and retried once.
  void Send(Command command, ReplyCallback callback);

  // Closes a cloud page. A sandbox that is asleep is not woken for it: the page
  // is then closed the next time the session becomes ready.
  void ClosePage(const std::string& page_id);

  // Forgets the connection, as when the account changes.
  void Reset();
  const std::string& space_id() const { return space_id_; }
  // False while the worker has to be reached (again).
  bool ready() const { return ready_; }
  // Changes whenever the worker was reached anew.
  int connection() const { return connection_; }

  // The worker's viewer socket, ws(s)://.../viewer/ws. Empty until ready.
  GURL viewer_socket_url() const;

 private:
  struct Pending;

  void OnSandbox(const launcher::SandboxStatus& status);
  void RequestSpaces(bool opened, bool took_over);
  void OnSpaces(bool opened, bool took_over, int status, std::string body);
  void OnRuntimeOpened(int status, std::string body);
  void FinishReady(const std::string& result);
  // Forgets connection number `connection`, unless a newer one replaced it.
  void Invalidate(int connection);

  void SendCloses();

  void SendReady(std::unique_ptr<Pending> pending, const std::string& error);
  void Transmit(std::unique_ptr<Pending> pending);
  void OnSent(std::unique_ptr<Pending> pending, int status, std::string body);

  using HttpCallback = base::OnceCallback<void(int status, std::string body)>;
  void Fetch(const std::string& path,
             std::optional<std::string> body,
             base::TimeDelta timeout,
             HttpCallback callback);
  void OnFetched(int id,
                 HttpCallback callback,
                 std::optional<std::string> body);

  bool ready_ = false;
  bool connecting_ = false;
  // Reset() ran while connecting: what is being connected to is not ours.
  bool abandoned_ = false;
  int connection_ = 0;  // Counts the times the session became ready.
  std::vector<ReadyCallback> waiting_;
  std::set<std::string> closing_;  // Cloud pages still to close.

  GURL worker_origin_;
  std::string token_;
  std::string space_id_;
  int epoch_ = 0;
  int runtime_generation_ = 0;

  int next_id_ = 0;
  std::map<int, std::unique_ptr<network::SimpleURLLoader>> loaders_;
  base::WeakPtrFactory<CloudSession> weak_factory_{this};
};

}  // namespace cloud_chrome::cloud_tabs

#endif  // CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_SESSION_H_
