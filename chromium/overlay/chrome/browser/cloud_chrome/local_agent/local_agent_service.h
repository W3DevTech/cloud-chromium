// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_SERVICE_H_
#define CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_SERVICE_H_

#include <cstdint>
#include <deque>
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
#include "chrome/browser/cloud_chrome/local_agent/agent_sign_in.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_protocol.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_server.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_attributes_storage_observer.h"
#include "chrome/browser/ui/browser_window/public/browser_collection_observer.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/common/cloud_chrome/agent_actions.mojom-forward.h"
#include "components/prefs/pref_change_registrar.h"

class BrowserWindowInterface;
class GURL;
class PrefRegistrySimple;
class Profile;

namespace content {
class JavaScriptDialogManager;
class WebContents;
}

namespace tabs {
class TabInterface;
}

namespace cloud_chrome::local_agent {

struct ActionRequest;
struct DialogAnswer;

// Why an agent needs the person, while it does.
enum class NeedsPerson {
  kNone,
  // The agent asked them to take over (task.interrupt).
  kAsked,
  // A returning agent waits for them to press Hand back.
  kContinue,
};

// A Space an agent made, for as long as its window is open.
struct AgentSpaceState {
  AgentSpaceState();
  AgentSpaceState(const AgentSpaceState&);
  AgentSpaceState& operator=(const AgentSpaceState&);
  ~AgentSpaceState();

  std::string space_id;
  raw_ptr<BrowserWindowInterface> window = nullptr;
  // The agent's name for it. The person may have given the Space another one:
  // SpaceWindowSwitcher::GetName() has what is shown.
  std::u16string name;
  // The person's profile it is in. Empty: a temporary profile of its own.
  base::FilePath shared_profile;
  // An agent is connected to it, and that one is in control.
  bool connected = false;
  bool agent_controlled = false;
  // The person has had it on screen.
  bool visited = false;
  NeedsPerson needs = NeedsPerson::kNone;
  // What the agent said it needs, cleaned; only for kAsked. Untrusted.
  std::u16string reason;
};

// One line of the list of what agents did, shown in Settings. In memory only,
// with nothing typed, no full address and no secret.
struct AgentActivity {
  AgentActivity();
  AgentActivity(const AgentActivity&);
  AgentActivity& operator=(const AgentActivity&);
  ~AgentActivity();

  base::Time time;
  std::u16string task;
  std::u16string profile;
  // The site's address up to its host; empty when there is none.
  std::u16string site;
  std::u16string what;
  // The same thing again, one after the other, is one line.
  int count = 1;
};

// The connection that lets programs of this user drive agent Spaces in the
// running browser. Off by default. It owns the sessions (one per named task of
// a connected program), the Spaces and who is in control of them. UI thread.
class LocalAgentService final : public BrowserCollectionObserver,
                                public ProfileAttributesStorageObserver {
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

  static constexpr size_t kMaxSessions = 8;
  // Agent-made Spaces open at once.
  static constexpr size_t kMaxAgentSpaces = 12;
  // Lines of "what agents did" kept; the oldest goes first.
  static constexpr size_t kMaxActivity = 500;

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

  std::optional<AgentSpaceState> GetAgentSpace(
      const std::string& space_id) const;
  // Connected agents that have a Space in the person's profile `path`.
  size_t AgentsInProfile(const base::FilePath& path) const;

  // Signing in: the references to what the person typed, and what the secure
  // card asks and answers.
  AgentSignIn& sign_in() { return sign_in_; }

  // A tab an agent holds asks with `alert`, `confirm` or `prompt`, and the
  // time for an answer ran out.
  void OnDialogOpened(content::WebContents* contents);
  void OnDialogTimedOut(content::WebContents* contents);

  // What agents did since the browser started, the oldest first.
  const std::deque<AgentActivity>& activity() const { return activity_; }
  void ClearActivity();
  void AddActivityForTesting(AgentActivity line) {
    AddActivity(std::move(line));
  }
  // Runs when that list changes.
  [[nodiscard]] base::CallbackListSubscription RegisterOnActivity(
      base::RepeatingClosure callback);

  // Page commands waiting behind a running one, over all sessions.
  size_t queued_commands_for_testing() const;
  // The windows of the agents' Spaces.
  std::vector<BrowserWindowInterface*> GetAgentWindowsForTesting() const;
  // Whether the window is kept drawing for an agent.
  bool IsDrawnForAgentForTesting(BrowserWindowInterface* window) const;

 private:
  struct Session;
  struct RunningCommand;
  struct AgentSpace;
  class ProfilePolicy;
  class TabsLeaving;

  // BrowserCollectionObserver:
  void OnBrowserCreated(BrowserWindowInterface* browser) override;
  void OnBrowserClosed(BrowserWindowInterface* browser) override;

  // ProfileAttributesStorageObserver:
  void OnProfileLocalAgentsAllowedChanged(
      const base::FilePath& profile_path) override;
  void OnProfileSigninRequiredChanged(
      const base::FilePath& profile_path) override;
  void OnProfileSupervisedUserIdChanged(
      const base::FilePath& profile_path) override;
  void OnProfileNameChanged(const base::FilePath& profile_path,
                            const std::u16string& old_profile_name) override;
  void OnProfileWasRemoved(const base::FilePath& profile_path,
                           const std::u16string& profile_name) override;

  void OnEnabledChanged();
  void OnPolicyChanged();
  // Turns on the switch of the profile chosen in the menu this replaces.
  void MigrateSharedProfile();
  // Follows the developer tools policy of a profile an agent has been in.
  void WatchProfilePolicy(Profile* profile);
  // A profile's availability may have changed.
  void CheckProfile(const base::FilePath& profile_path);
  // Ends the sessions in a profile agents may no longer use.
  void RevokeProfile(const base::FilePath& profile_path);

  // Follows which Space is on screen, once there is a switcher.
  void WatchSpaces();
  void OnSpacesChanged();
  // See SpaceBrowserService::IsAgentOnly().
  bool IsAgentOnly(BrowserWindowInterface* window) const;
  // Whether it is the window of an agent's Space, held or not.
  bool IsAgentSpaceWindow(BrowserWindowInterface* window) const;
  bool MayRevealSpace(BrowserWindowInterface* window) const;
  // The profile of a task that names none; unset: a new empty one.
  std::optional<base::FilePath> DefaultProfile() const;
  base::ListValue ProfileList() const;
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
  void CreateSpace(Session& session,
                   int connection_id,
                   const std::string& body);
  // Gives `window` to the session: a new Space, or `record`'s again. False
  // when that cannot be done; nothing is left behind then but the window.
  bool HoldSpace(Session& session,
                 BrowserWindowInterface* window,
                 AgentSpace* record);
  // Answers the create request of a session that holds its Space.
  void SpaceOpened(Session& session);
  AgentSpace* FindAgentSpace(const std::string& space_id);
  const AgentSpace* FindAgentSpace(const std::string& space_id) const;
  const Session* FindHolder(const std::string& space_id) const;
  Session* FindHolder(const std::string& space_id);
  AgentSpaceState StateOf(const AgentSpace& record) const;
  // Tells the browser's notices what `space_id` needs now. `handed_back`: the
  // person answered.
  void TellNeeds(const std::string& space_id, bool handed_back = false);
  void SetNeeds(Session& session, NeedsPerson needs, std::u16string reason);
  // The Space may not be used again before the person presses Hand back.
  void RequireHandBack(AgentSpace& record);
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
  // The tab left the agent's window: it is not the agent's to see again before
  // the next Hand back, also if the person brings it back.
  void Forget(const std::string& space_id, content::WebContents* contents);
  // The tab is the agent's to see from now on, and so are those it opens.
  void Know(Session& session, content::WebContents* contents);
  void OnPageOpened(const std::string& session_id,
                    base::WeakPtr<content::WebContents> opener,
                    content::WebContents* contents,
                    const GURL& url);
  bool HasReadablePage(const Session& session) const;
  std::u16string ProfileName(const base::FilePath& shared_profile) const;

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
  // An action on the page: click, fill, select, key or scroll.
  void RunAction(Session& session, ActionRequest request);
  void OnActionResult(const std::string& session_id,
                      uint64_t serial,
                      mojom::AgentActionResultPtr result);
  void FinishAction(const std::string& session_id,
                    uint64_t serial,
                    mojom::AgentActionResultPtr result);
  // login.fill, secret.ask and secret.fill.
  void RunSecret(Session& session, SecretRequest request);
  // page.dialog.
  void RunDialogAnswer(Session& session, const DialogAnswer& answer);
  // Ends the running command before its page answers: a dialog holds the page
  // up, or the page closed itself.
  void FinishInterrupted(const std::string& session_id, uint64_t serial);
  // What an action's answer says of what it set off.
  void AddSetOff(Session& session, base::DictValue& value);
  // The browser's dialog handling for a tab an agent holds, or null.
  content::JavaScriptDialogManager* DialogManagerFor(
      content::WebContents* contents);
  // A tab of an agent's Space is closing by way of the page: `by_script` when
  // its own window.close() asked, not the agent, the browser or the person.
  void OnTabClosing(content::WebContents* contents, bool by_script);
  // The session whose Space the tab is in.
  Session* FindSessionOfTab(content::WebContents* contents);
  // The tab whose dialog holds up `contents`: itself, or another one in the
  // same process.
  content::WebContents* FindBlockingDialog(
      const Session& session,
      content::WebContents* contents) const;
  // The `dialog` object for the tab's pending dialog.
  base::DictValue DialogValue(const Session& session,
                              content::WebContents* contents) const;
  // Adds a line to what agents did.
  void Record(const Session& session, const GURL& url, std::u16string what);
  void AddActivity(AgentActivity line);
  // Lists a command that reached the page, however it ended.
  // `completed`: the page answered that it was done.
  void RecordIfSent(const Session& session,
                    const RunningCommand& running,
                    bool completed);
  bool IsStillRunning(const std::string& session_id, uint64_t serial) const;
  void WillSendSecret(const std::string& session_id, uint64_t serial);
  void OnSecretDone(const std::string& session_id,
                    uint64_t serial,
                    AgentSignIn::Outcome outcome);
  void FinishSecret(const std::string& session_id,
                    uint64_t serial,
                    AgentSignIn::Outcome outcome);
  // secret.get, which waits for the person without holding up the page.
  void HandleSecretStatus(Session& session,
                          int connection_id,
                          const Command& command);
  // Answers the waiting secret.get of `connection_id`, or all of them that
  // have something to say.
  void AnswerHeldAsk(const std::string& session_id, int connection_id);
  void OnAsksChanged();
  // Something a tab of an agent's Space tried that the browser refused.
  // `main_navigation`: it was where the tab itself was going. `address`: what
  // it wanted to open, when that is a page an agent may open.
  void OnAgentRefused(content::WebContents* contents,
                      std::string_view reason,
                      bool main_navigation,
                      const GURL& address);
  // Puts what is known of a tab into what an answer says of it, once.
  void DescribePage(Session& session,
                    const std::string& page_id,
                    content::WebContents* contents,
                    base::DictValue& page);
  // A tab is in an agent's Space, or has left it.
  void OnTabInserted(const std::string& space_id,
                     content::WebContents* contents);
  // Stops what runs in the Space's tabs and gives up the hold on them.
  // `stop_loads` also stops pages that are still on their way.
  void ReleaseTabs(Session& session, bool stop_loads);
  void HideSecrets(const content::WebContents* contents,
                   const Session& session,
                   base::DictValue& value) const;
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
  std::deque<AgentActivity> activity_;
  base::RepeatingClosureList activity_callbacks_;
  AgentSignIn sign_in_;
  base::CallbackListSubscription asks_subscription_;
  std::unique_ptr<base::Thread> thread_;
  base::SequenceBound<LocalAgentServer> server_;
  // Tells answers of a closed server apart from those of the current one.
  uint64_t generation_ = 0;
  Status status_ = Status::kOff;
  std::string error_;
  base::FilePath socket_path_;
  std::map<std::string, std::unique_ptr<Session>> sessions_;
  // Of the loaded profiles agents have been in, by path.
  std::map<base::FilePath, std::unique_ptr<ProfilePolicy>> profile_policies_;
  // By space id. In memory only: nothing matches after a restart.
  std::map<std::string, std::unique_ptr<AgentSpace>> agent_spaces_;
  // The profiles of the person's Spaces, the one last on screen first.
  std::vector<base::FilePath> used_profiles_;
  base::CallbackListSubscription spaces_subscription_;
  base::ScopedObservation<ProfileAttributesStorage,
                          ProfileAttributesStorageObserver>
      profiles_observation_{this};
  uint64_t next_attempt_ = 0;
  base::RepeatingClosureList changed_callbacks_;
  base::ScopedObservation<GlobalBrowserCollection, BrowserCollectionObserver>
      browser_observation_{this};
  base::WeakPtrFactory<LocalAgentService> weak_factory_{this};
};

}  // namespace cloud_chrome::local_agent

#endif  // CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_SERVICE_H_
