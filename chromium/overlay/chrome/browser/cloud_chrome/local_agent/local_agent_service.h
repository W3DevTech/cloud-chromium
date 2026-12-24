// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_SERVICE_H_
#define CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_SERVICE_H_

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/callback_list.h"
#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/threading/sequence_bound.h"
#include "base/threading/thread.h"
#include "base/time/time.h"
#include "base/types/expected.h"
#include "base/values.h"
#include "chrome/browser/cloud_chrome/automation/native_page_runtime.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_protocol.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_server.h"
#include "chrome/browser/ui/browser_window/public/browser_collection_observer.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "components/prefs/pref_change_registrar.h"

class BrowserWindowInterface;
class PrefRegistrySimple;
class Profile;

namespace content {
class WebContents;
}

namespace tabs {
class TabInterface;
}

namespace cloud_chrome::local_agent {

// The connection that lets programs of this user drive an agent Space in the
// running browser. Off by default. It owns the sessions (one per connected
// program), their Spaces and who is in control of them. UI thread.
class LocalAgentService final : public BrowserCollectionObserver {
 public:
  enum class Status { kOff, kStarting, kOn, kError };

  // Why a session ends, as sent in its last line. kNone: the client left.
  enum class EndReason {
    kNone,
    kStoppedByUser,
    kSpaceClosed,
    kTaskFinished,
    kDisabled,
    kSharingChanged,
    kBrowserQuit,
  };

  static constexpr size_t kMaxSessions = 4;

  LocalAgentService();
  LocalAgentService(const LocalAgentService&) = delete;
  LocalAgentService& operator=(const LocalAgentService&) = delete;
  ~LocalAgentService() override;

  static LocalAgentService* Get();
  static void RegisterLocalStatePrefs(PrefRegistrySimple* registry);

  // Follows the setting from now on.
  void Start();
  // Ends every session because the browser quits.
  void Shutdown();

  Status status() const { return status_; }
  const std::string& error() const { return error_; }
  const base::FilePath& socket_path() const { return socket_path_; }
  size_t connected_agents() const { return sessions_.size(); }
  // Runs when the status or the number of agents changes.
  [[nodiscard]] base::CallbackListSubscription RegisterOnChanged(
      base::RepeatingClosure callback);

  // The buttons of the agent control bar.
  void TakeOver(const std::string& session_id);
  void HandBack(const std::string& session_id);
  void Stop(const std::string& session_id);
  void SetWatched(const std::string& session_id, bool watched);

  // Page commands waiting behind a running one, over all sessions.
  size_t queued_commands_for_testing() const;
  // The windows of the agents' Spaces.
  std::vector<BrowserWindowInterface*> GetAgentWindowsForTesting() const;

 private:
  struct Session;
  struct RunningCommand;

  // BrowserCollectionObserver:
  void OnBrowserClosed(BrowserWindowInterface* browser) override;

  void OnEnabledChanged();
  void OnSharedProfileChanged();
  void StartServer();
  void StopServer();
  void OnServerStarted(uint64_t generation,
                       base::expected<base::FilePath, std::string> result);
  void SetStatus(Status status, std::string error);

  void Respond(int connection_id, int status, std::string body);
  void RespondError(int connection_id,
                    int status,
                    std::string_view code,
                    std::string_view message);
  void OnRequest(uint64_t generation, LocalAgentServer::Request request);
  void OnConnectionClosed(uint64_t generation, int connection_id);

  Session* Find(const std::string& session_id);
  Session* FindByToken(std::string_view token);
  void CreateSession(const LocalAgentServer::Request& request);
  void End(const std::string& session_id, EndReason reason);
  void EndAll(EndReason reason);

  // The agent's Space.
  void CreateSpace(Session& session, int connection_id);
  // `own_profile`: the profile was made for this attempt, so it is thrown away
  // when the attempt fails. Said by the caller, never guessed from the session,
  // which may be gone by now.
  void OnProfileReady(const std::string& session_id,
                      uint64_t attempt,
                      bool own_profile,
                      Profile* profile);
  void OnWindowCreated(const std::string& session_id,
                       uint64_t attempt,
                       bool own_profile,
                       base::WeakPtr<Profile> profile,
                       BrowserWindowInterface* window);
  void FailSpace(Session& session,
                 int status,
                 std::string_view code,
                 std::string_view message);
  base::DictValue SpaceInfo(const Session& session) const;
  void CheckLastWindow();

  // Who is in control, and what the bar and the client see of it.
  void SetPhase(Session& session, agent_control::Phase phase);
  // False when the lease registry did not take it.
  bool ApplyLease(Session& session);
  // The view changed: the bar and held requests learn about it.
  void Changed(Session& session);
  base::DictValue ControlViewBody(const Session& session) const;
  void HandleControlView(Session& session,
                         int connection_id,
                         const base::DictValue& body);
  void AnswerHeldView(const std::string& session_id, int connection_id);
  void UpdateSpaceName(Session& session);

  // Commands.
  void HandleCommand(Session& session,
                     int connection_id,
                     const std::string& body);
  void RunTaskCommand(const std::string& session_id, Command command);
  void RunNext(const std::string& session_id);
  void Run(Session& session, Command command);
  void WaitForLoad(const std::string& session_id, uint64_t serial);
  void RunInRuntime(Session& session);
  // The running command reached its deadline with no answer.
  void OnCommandTimedOut(const std::string& session_id, uint64_t serial);
  // A new runtime, which drops whatever the old one still waits for.
  void ResetRuntime(Session& session);
  // Stops the navigations the agent started that are still going on.
  void StopAgentLoads(Session& session);
  // Gives a tab whose opening led nowhere a blank page, so that it can be read.
  void LoadBlankIfNothingOpened(const std::string& session_id,
                                const std::string& page_id);
  void OnRuntimeResult(const std::string& session_id,
                       uint64_t serial,
                       automation::NativePageRuntime::Result result);
  // Ends the running command with `receipt` and starts the next one.
  void FinishRunning(Session& session, base::DictValue receipt);
  // Sends a command's answer to everyone who asked for it.
  void Reply(Session& session,
             const std::string& request_id,
             base::DictValue receipt);
  void CreatePage(Session& session, const Command& command);
  void ClosePage(Session& session, const Command& command);
  content::WebContents* FindPageContents(const Session& session,
                                         const std::string& page_id) const;
  // Whether pages.list shows the tab to the agent.
  bool IsListed(const Session& session,
                const std::string& page_id,
                content::WebContents* contents) const;
  // The page list without the tabs the agent may not see.
  base::ListValue FilterPages(Session& session, const base::ListValue& pages);

  base::WeakPtr<LocalAgentService> GetWeakPtr();

  PrefChangeRegistrar prefs_;
  std::unique_ptr<base::Thread> thread_;
  base::SequenceBound<LocalAgentServer> server_;
  // Tells answers of a closed server apart from those of the current one.
  uint64_t generation_ = 0;
  Status status_ = Status::kOff;
  std::string error_;
  base::FilePath socket_path_;
  std::map<std::string, std::unique_ptr<Session>> sessions_;
  uint64_t next_attempt_ = 0;
  base::RepeatingClosureList changed_callbacks_;
  base::ScopedObservation<GlobalBrowserCollection, BrowserCollectionObserver>
      browser_observation_{this};
  base::WeakPtrFactory<LocalAgentService> weak_factory_{this};
};

}  // namespace cloud_chrome::local_agent

#endif  // CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_SERVICE_H_
