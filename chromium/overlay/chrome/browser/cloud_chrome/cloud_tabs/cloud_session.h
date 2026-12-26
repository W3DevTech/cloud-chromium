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
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "chrome/browser/cloud_chrome/machines/credential_source.h"
#include "url/gurl.h"

namespace network {
class SharedURLLoaderFactory;
class SimpleURLLoader;
namespace mojom {
class NetworkContext;
}  // namespace mojom
}  // namespace network

namespace cloud_chrome::cloud_tabs {

// The profile a Space on an own computer belongs to.
struct MachineProfile {
  std::string id;
  std::string name;
  std::string color;  // #RRGGBB
};

// The connection to one computer that runs cloud tabs: it gets its credentials,
// opens the Space, and sends every worker request with the Space's current
// lease. Credentials stay here. CloudSessions owns them all.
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
    // An own computer was not asked to wait: too many requests waited there.
    bool not_held = false;

    // True for a command receipt with status "applied".
    bool applied() const;
    std::string error_code() const;
  };
  using ReplyCallback = base::OnceCallback<void(Reply)>;
  // `error` is empty once the session is ready.
  using ReadyCallback = base::OnceCallback<void(const std::string& error)>;

  // With a `profile` this is an own computer, where the Space is that
  // profile's; without, the hosted cloud and its default Space.
  CloudSession(std::unique_ptr<machines::CredentialSource> credentials,
               std::optional<MachineProfile> profile);
  CloudSession(const CloudSession&) = delete;
  CloudSession& operator=(const CloudSession&) = delete;
  ~CloudSession();

  void EnsureReady(ReadyCallback callback);

  // Makes the session ready if needed and sends the command. A request with no
  // answer is sent once more with the same body, so nothing happens twice. A
  // stale lease, a restarted worker, or a sandbox that sleeps or moved is
  // refreshed and retried once. An own computer's records of what it did last
  // only as long as the bearer, so after a lost answer no new body is sent to
  // it.
  void Send(Command command, ReplyCallback callback);

  // Closes a cloud page. A sandbox that is asleep is not woken for it: the page
  // is then closed the next time the session becomes ready.
  void ClosePage(const std::string& page_id);

  // Forgets the connection, as when the account changes.
  void Reset();
  // For good: whoever waits or asks later gets `reason`.
  void Close(const std::string& reason);
  const std::string& space_id() const { return space_id_; }
  // False while the worker has to be reached (again).
  bool ready() const { return ready_; }
  // Changes whenever the worker was reached anew.
  int connection() const { return connection_; }

  // The worker's viewer socket, ws(s)://.../viewer/ws. Empty until ready.
  GURL viewer_socket_url() const;
  // For a viewer socket of the browser process; null for the hosted cloud.
  network::mojom::NetworkContext* network_context();

 private:
  struct Pending;
  struct Loader;

  bool own_computer() const { return profile_.has_value(); }
  void Connect();
  void OnCredentials(machines::Credentials credentials);
  void OnProfile(int status, std::string body);
  // True when an own computer's refusal or silence was dealt with.
  bool ConnectRefused(int status, const std::string& body);
  void RequestSpaces(bool opened, bool took_over);
  void OnSpaces(bool opened, bool took_over, int status, std::string body);
  void OnRuntimeOpened(int status, std::string body);
  void FinishReady(const std::string& result);
  // Forgets connection number `connection`, unless a newer one replaced it.
  void Invalidate(int connection);

  void SendCloses();
  void OnClosed(const std::string& page_id, int connection, Reply reply);

  void SendReady(std::unique_ptr<Pending> pending, const std::string& error);
  void Transmit(std::unique_ptr<Pending> pending);
  void OnSent(std::unique_ptr<Pending> pending, int status, std::string body);
  // Sends it again once the session is ready.
  void Retry(std::unique_ptr<Pending> pending);
  void RetryReplaced();

  using HttpCallback = base::OnceCallback<void(int status, std::string body)>;
  void Fetch(const std::string& path,
             const std::string& bearer,
             std::optional<std::string> body,
             base::TimeDelta timeout,
             HttpCallback callback);
  // With the current bearer, for the requests that connect.
  void Fetch(const std::string& path,
             std::optional<std::string> body,
             base::TimeDelta timeout,
             HttpCallback callback);
  void OnFetched(int id, std::optional<std::string> body);

  const std::unique_ptr<machines::CredentialSource> credentials_;
  const std::optional<MachineProfile> profile_;

  bool ready_ = false;
  bool connecting_ = false;
  // Reset() ran while connecting: what is being connected to is not ours.
  bool abandoned_ = false;
  int connection_ = 0;  // Counts the times the session became ready.
  bool closed_ = false;
  std::string closed_reason_;
  // While connecting to an own computer.
  bool reauthorized_ = false;
  base::TimeTicks replaced_until_;
  base::OneShotTimer retry_timer_;
  // Commands that wait for the Space's browser to be back.
  std::vector<std::unique_ptr<Pending>> replaced_;
  base::OneShotTimer replaced_timer_;
  std::vector<ReadyCallback> waiting_;
  std::set<std::string> closing_;  // Cloud pages still to close.
  std::set<std::string> closes_sent_;  // Those of them waiting for an answer.

  GURL worker_origin_;
  std::string token_;
  std::string space_id_;
  int epoch_ = 0;
  int runtime_generation_ = 0;

  int next_id_ = 0;
  std::map<int, std::unique_ptr<Loader>> loaders_;
  base::WeakPtrFactory<CloudSession> weak_factory_{this};
};

}  // namespace cloud_chrome::cloud_tabs

#endif  // CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_SESSION_H_
