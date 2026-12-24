// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/local_agent/local_agent_service.h"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <deque>
#include <utility>

#include "base/base64url.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/path_service.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/bind_post_task.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/timer/timer.h"
#include "build/build_config.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_control_service.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_control_session.h"
#include "chrome/browser/cloud_chrome/cloud_browsing.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_control_backend.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_profile.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_url_policy.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "chrome/browser/cloud_chrome/spaces/space_window_switcher.h"
#include "chrome/browser/global_features.h"
#include "chrome/browser/lifetime/browser_shutdown.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/tab_list/constants.h"
#include "chrome/browser/tab_list/tab_list_interface.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/views/cloud_chrome/onboarding_window.h"  // nogncheck
#include "chrome/common/chrome_paths.h"
#include "chrome/common/pref_names.h"
#include "components/prefs/pref_registry_simple.h"
#include "components/prefs/pref_service.h"
#include "components/tabs/public/tab_interface.h"
#include "components/version_info/version_info.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "crypto/random.h"
#include "ui/base/base_window.h"
#include "ui/base/page_transition_types.h"
#include "url/gurl.h"

namespace cloud_chrome::local_agent {

namespace {

using agent_control::Phase;
using automation::NativePageRuntime;

constexpr size_t kMaxQueuedCommands = 8;
constexpr size_t kMaxTabs = 20;
constexpr size_t kMaxActiveTasks = 8;
constexpr size_t kMaxTaskNameCharacters = 80;
constexpr size_t kMaxHeldViews = 2;
constexpr int kMaxViewWaitMs = 25000;
constexpr base::TimeDelta kCreateSpaceTimeout = base::Seconds(30);
constexpr base::TimeDelta kLoadWait = base::Seconds(3);
constexpr base::TimeDelta kLoadPoll = base::Milliseconds(50);
// Past a command's deadline by this much, so that the runtime's own answer at
// the deadline comes first.
constexpr base::TimeDelta kDeadlineGrace = base::Milliseconds(500);
constexpr base::TimeDelta kLeaseDuration = base::Days(365);
constexpr char kPersonPrincipal[] = "local-person";

std::string RandomString(size_t bytes) {
  std::vector<uint8_t> data(bytes);
  crypto::RandBytes(data);
  return base::Base64UrlEncode(data, base::Base64UrlEncodePolicy::OMIT_PADDING);
}

std::string Principal(const std::string& session_id) {
  return "local-agent:" + session_id;
}

spaces::SpaceBrowserService* Spaces() {
  return g_browser_process->GetFeatures()->space_browser_service();
}

TabListInterface* TabsOf(BrowserWindowInterface* window) {
  return window ? TabListInterface::From(window) : nullptr;
}

std::vector<content::WebContents*> ContentsOf(BrowserWindowInterface* window) {
  std::vector<content::WebContents*> out;
  if (TabListInterface* tabs = TabsOf(window)) {
    for (tabs::TabInterface* tab : tabs->GetAllTabs()) {
      if (tab && tab->GetContents()) {
        out.push_back(tab->GetContents());
      }
    }
  }
  return out;
}

// A navigation the agent started in a tab: the first one the browser starts
// there after this is made. Followed until it commits or fails.
class AgentLoad final : public content::WebContentsObserver {
 public:
  AgentLoad(content::WebContents* contents, base::RepeatingClosure on_failed)
      : content::WebContentsObserver(contents),
        on_failed_(std::move(on_failed)) {}

  using content::WebContentsObserver::web_contents;
  bool started() const { return navigation_id_.has_value(); }
  bool pending() const { return !done_; }
  bool committed() const { return committed_; }
  // The navigation could not even be started.
  void Fail() {
    done_ = true;
    if (on_failed_) {
      on_failed_.Run();
    }
  }

  // content::WebContentsObserver:
  void DidStartNavigation(content::NavigationHandle* handle) override {
    if (!navigation_id_ && handle->IsInPrimaryMainFrame() &&
        !handle->IsRendererInitiated()) {
      navigation_id_ = handle->GetNavigationId();
    }
  }
  void DidFinishNavigation(content::NavigationHandle* handle) override {
    if (done_ || navigation_id_ != handle->GetNavigationId()) {
      return;
    }
    committed_ = handle->HasCommitted();
    if (committed_) {
      done_ = true;
    } else {
      Fail();
    }
  }

 private:
  const base::RepeatingClosure on_failed_;
  std::optional<int64_t> navigation_id_;
  bool done_ = false;
  bool committed_ = false;
};

// The window an agent Space opens next to: the Space on screen, or else any
// normal window.
BrowserWindowInterface* AnchorWindow() {
  BrowserWindowInterface* visible =
      Spaces()->window_switcher()->visible_space();
  if (visible && !visible->IsDeleteScheduled()) {
    return visible;
  }
  BrowserWindowInterface* found = nullptr;
  GlobalBrowserCollection::GetInstance()->ForEach(
      [&](BrowserWindowInterface* window) {
        if (window->GetType() == BrowserWindowInterface::TYPE_NORMAL &&
            !window->IsDeleteScheduled()) {
          found = window;
          return false;
        }
        return true;
      });
  return found;
}

const char* ReasonName(LocalAgentService::EndReason reason) {
  using Reason = LocalAgentService::EndReason;
  switch (reason) {
    case Reason::kNone:
      return "";
    case Reason::kStoppedByUser:
      return "stopped_by_user";
    case Reason::kSpaceClosed:
      return "space_closed";
    case Reason::kTaskFinished:
      return "task_finished";
    case Reason::kDisabled:
      return "disabled";
    case Reason::kSharingChanged:
      return "sharing_changed";
    case Reason::kBrowserQuit:
      return "browser_quit";
  }
}

const char* PhaseName(Phase phase) {
  switch (phase) {
    case Phase::kAgent:
      return "agent";
    case Phase::kPerson:
      return "person";
    case Phase::kHandedBack:
      return "handed_back";
    case Phase::kNone:
    case Phase::kTakeoverRequested:
    case Phase::kClickInFlight:
      return "none";
  }
}

}  // namespace

struct LocalAgentService::RunningCommand {
  Command command;
  uint64_t serial = 0;
  base::Time load_deadline;
  base::OneShotTimer timer;
};

struct LocalAgentService::Session {
  struct Task {
    std::string id;
    std::u16string name;
    std::string state = "active";
  };
  struct HeldView {
    int connection_id = 0;
    std::unique_ptr<base::OneShotTimer> timer;
  };

  std::string id;
  std::string token;
  std::u16string client_name;
  int stream_connection = 0;

  // Set while the Space is being made.
  uint64_t attempt = 0;
  int create_connection = 0;
  base::OneShotTimer create_timer;

  // The Space. `space_id` is empty until there is one.
  std::string space_id;
  std::string shared_profile;
  std::string channel_token;
  raw_ptr<BrowserWindowInterface> window = nullptr;
  // The key of the window in AgentControlService, kept after it is gone.
  raw_ptr<const void, DisableDanglingPtrDetection> window_key = nullptr;
  raw_ptr<Profile> profile = nullptr;
  std::unique_ptr<NativePageRuntime> runtime;
  uint64_t epoch = 0;
  uint64_t sequence = 0;
  Phase phase = Phase::kNone;
  base::Time updated_at;
  bool watched = false;

  std::vector<Task> tasks;
  int next_task = 1;

  // The tab the Space opened with, until a command takes it.
  std::string first_page;
  // The last navigation the agent started in each tab, by page id.
  std::map<std::string, std::unique_ptr<AgentLoad>> loads;

  std::unique_ptr<RunningCommand> running;
  std::deque<Command> queue;
  uint64_t serial = 0;
  ReceiptCache receipts;
  std::multimap<std::string, int> waiting;  // requestId to connection.
  std::vector<HeldView> held_views;

  const AgentLoad* FindLoad(const std::string& page_id) const {
    const auto it = loads.find(page_id);
    return it == loads.end() ? nullptr : it->second.get();
  }
  bool LoadPending(const std::string& page_id) const {
    const AgentLoad* load = FindLoad(page_id);
    return load && load->pending();
  }
  Task* FindTask(const std::string& task_id) {
    for (Task& task : tasks) {
      if (task.id == task_id) {
        return &task;
      }
    }
    return nullptr;
  }
  size_t ActiveTasks() const {
    return std::count_if(tasks.begin(), tasks.end(), [](const Task& task) {
      return task.state == "active";
    });
  }
  // The newest task still going on.
  const Task* CurrentTask() const {
    for (auto it = tasks.rbegin(); it != tasks.rend(); ++it) {
      if (it->state == "active") {
        return &*it;
      }
    }
    return nullptr;
  }
  // Whether `phase` keeps the Space the agent's rather than the user's.
  bool AgentControlled() const {
    return !space_id.empty() &&
           (phase == Phase::kAgent || phase == Phase::kHandedBack);
  }
  base::DictValue TaskValue(const Task& task) const {
    base::DictValue value;
    value.Set("id", task.id);
    value.Set("spaceId", space_id);
    value.Set("createdBy", Principal(id));
    value.Set("state", task.state == "active" && phase == Phase::kPerson
                           ? "interrupted"
                           : task.state);
    value.Set("pages", base::DictValue());
    if (!task.name.empty()) {
      value.Set("name", base::UTF16ToUTF8(task.name));
    }
    return value;
  }
};

LocalAgentService::LocalAgentService() = default;

LocalAgentService::~LocalAgentService() {
  Shutdown();
}

// static
LocalAgentService* LocalAgentService::Get() {
  return g_browser_process && g_browser_process->GetFeatures()
             ? g_browser_process->GetFeatures()->local_agent_service()
             : nullptr;
}

// static
void LocalAgentService::RegisterLocalStatePrefs(PrefRegistrySimple* registry) {
  registry->RegisterBooleanPref(prefs::kCloudChromeLocalAgentEnabled, false);
  registry->RegisterStringPref(prefs::kCloudChromeLocalAgentSharedProfile,
                               std::string());
}

base::WeakPtr<LocalAgentService> LocalAgentService::GetWeakPtr() {
  return weak_factory_.GetWeakPtr();
}

void LocalAgentService::Start() {
  PrefService* local_state = g_browser_process->local_state();
  if (!local_state ||
      !local_state->FindPreference(prefs::kCloudChromeLocalAgentEnabled)) {
    return;
  }
  browser_observation_.Observe(GlobalBrowserCollection::GetInstance());
  prefs_.Init(local_state);
  prefs_.Add(prefs::kCloudChromeLocalAgentEnabled,
             base::BindRepeating(&LocalAgentService::OnEnabledChanged,
                                 base::Unretained(this)));
  prefs_.Add(prefs::kCloudChromeLocalAgentSharedProfile,
             base::BindRepeating(&LocalAgentService::OnSharedProfileChanged,
                                 base::Unretained(this)));
  OnEnabledChanged();
}

void LocalAgentService::Shutdown() {
  weak_factory_.InvalidateWeakPtrs();
  EndAll(EndReason::kBrowserQuit);
  StopServer();
  if (thread_) {
    // Stopping joins the thread, which this one must not wait for. The pool
    // does, and shutdown waits for it, so the socket is gone before exit.
    base::ThreadPool::PostTask(
        FROM_HERE,
        {base::MayBlock(), base::TaskShutdownBehavior::BLOCK_SHUTDOWN},
        base::BindOnce([](std::unique_ptr<base::Thread> thread) {},
                       std::move(thread_)));
  }
  prefs_.Reset();
  browser_observation_.Reset();
}

void LocalAgentService::OnEnabledChanged() {
  if (g_browser_process->local_state()->GetBoolean(
          prefs::kCloudChromeLocalAgentEnabled)) {
    if (status_ == Status::kOff) {
      StartServer();
    }
    return;
  }
  EndAll(EndReason::kDisabled);
  StopServer();
  SetStatus(Status::kOff, std::string());
}

void LocalAgentService::OnSharedProfileChanged() {
  const std::string chosen = g_browser_process->local_state()->GetString(
      prefs::kCloudChromeLocalAgentSharedProfile);
  std::vector<std::string> ending;
  for (const auto& [id, session] : sessions_) {
    if (!session->shared_profile.empty() && session->shared_profile != chosen) {
      ending.push_back(id);
    }
  }
  for (const std::string& id : ending) {
    End(id, EndReason::kSharingChanged);
  }
  changed_callbacks_.Notify();
}

void LocalAgentService::StartServer() {
  if (!thread_) {
    thread_ = std::make_unique<base::Thread>("CloudLocalAgent");
    if (!thread_->StartWithOptions(
            base::Thread::Options(base::MessagePumpType::IO, 0))) {
      thread_.reset();
      SetStatus(Status::kError, "Its thread could not start.");
      return;
    }
  }
  LocalAgentServer::Config config;
  config.environment = SocketPathEnvironment::FromSystem();
  config.allowed_uid = geteuid();
  config.browser_version = std::string(version_info::GetVersionNumber());
  base::PathService::Get(chrome::DIR_USER_DATA, &config.user_data_dir);
  ++generation_;
  LocalAgentServer::Events events;
  events.on_request = base::BindPostTaskToCurrentDefault(base::BindRepeating(
      &LocalAgentService::OnRequest, GetWeakPtr(), generation_));
  events.on_closed = base::BindPostTaskToCurrentDefault(base::BindRepeating(
      &LocalAgentService::OnConnectionClosed, GetWeakPtr(), generation_));
  SetStatus(Status::kStarting, std::string());
  server_ = base::SequenceBound<LocalAgentServer>(
      thread_->task_runner(), std::move(config), std::move(events));
  server_.AsyncCall(&LocalAgentServer::Start)
      .Then(base::BindOnce(&LocalAgentService::OnServerStarted, GetWeakPtr(),
                           generation_));
}

void LocalAgentService::StopServer() {
  ++generation_;
  server_.Reset();
  socket_path_ = base::FilePath();
}

void LocalAgentService::OnServerStarted(
    uint64_t generation,
    base::expected<base::FilePath, std::string> result) {
  if (generation != generation_) {
    return;
  }
  if (!result.has_value()) {
    server_.Reset();
    SetStatus(Status::kError, result.error());
    // The setting stays on; the next start tries again.
    return;
  }
  socket_path_ = *result;
  SetStatus(Status::kOn, std::string());
}

void LocalAgentService::SetStatus(Status status, std::string error) {
  status_ = status;
  error_ = std::move(error);
  changed_callbacks_.Notify();
}

base::CallbackListSubscription LocalAgentService::RegisterOnChanged(
    base::RepeatingClosure callback) {
  return changed_callbacks_.Add(std::move(callback));
}

void LocalAgentService::Respond(int connection_id,
                                int status,
                                std::string body) {
  if (server_) {
    server_.AsyncCall(&LocalAgentServer::Respond)
        .WithArgs(connection_id, status, std::move(body));
  }
}

void LocalAgentService::RespondError(int connection_id,
                                     int status,
                                     std::string_view code,
                                     std::string_view message) {
  Respond(connection_id, status, ErrorBody(code, message));
}

LocalAgentService::Session* LocalAgentService::Find(
    const std::string& session_id) {
  auto it = sessions_.find(session_id);
  return it == sessions_.end() ? nullptr : it->second.get();
}

LocalAgentService::Session* LocalAgentService::FindByToken(
    std::string_view token) {
  for (const auto& [id, session] : sessions_) {
    if (session->token == token) {
      return session.get();
    }
  }
  return nullptr;
}

void LocalAgentService::OnRequest(uint64_t generation,
                                  LocalAgentServer::Request request) {
  if (generation != generation_) {
    return;
  }
  const int connection = request.connection_id;
  if (request.route == LocalAgentServer::Route::kSession) {
    CreateSession(request);
    return;
  }
  Session* session = FindByToken(request.token);
  if (!session) {
    RespondError(connection, 401, "SESSION_ENDED", "The session has ended.");
    return;
  }
  if (request.route == LocalAgentServer::Route::kSpaces) {
    base::ListValue spaces;
    if (!session->space_id.empty()) {
      spaces.Append(SpaceInfo(*session));
    }
    Respond(connection, 200, base::WriteJson(spaces).value_or("[]"));
    return;
  }
  if (request.route == LocalAgentServer::Route::kCommands) {
    HandleCommand(*session, connection, request.body);
    return;
  }
  const std::optional<base::DictValue> body =
      base::JSONReader::ReadDict(request.body, base::JSON_PARSE_RFC);
  if (!body) {
    RespondError(connection, 400, "INVALID_ARGUMENT",
                 "The body must be a JSON object.");
    return;
  }
  if (request.route == LocalAgentServer::Route::kCreateSpace) {
    // No field at all: an agent cannot name a profile or anything else.
    if (!body->empty()) {
      RespondError(connection, 400, "INVALID_ARGUMENT", "The body must be {}.");
      return;
    }
    CreateSpace(*session, connection);
    return;
  }
  const std::string* space_id = body->FindString("spaceId");
  if (!space_id) {
    RespondError(connection, 400, "INVALID_ARGUMENT", "spaceId is missing.");
    return;
  }
  if (session->space_id.empty() || *space_id != session->space_id) {
    RespondError(connection, 403, "NOT_AUTHORIZED",
                 "That is not this session's Space.");
    return;
  }
  if (request.route == LocalAgentServer::Route::kRuntime) {
    const std::string* action = body->FindString("action");
    if (!action || *action != "open") {
      RespondError(connection, 400, "INVALID_ARGUMENT",
                   "The only action is open.");
      return;
    }
    Respond(connection, 200, ToJson(SpaceInfo(*session)));
    return;
  }
  HandleControlView(*session, connection, *body);
}

void LocalAgentService::OnConnectionClosed(uint64_t generation,
                                           int connection_id) {
  if (generation != generation_) {
    return;
  }
  for (const auto& [id, session] : sessions_) {
    if (session->stream_connection == connection_id) {
      // The client left: the session ends at once.
      session->stream_connection = 0;
      End(std::string(id), EndReason::kNone);
      return;
    }
    std::erase_if(session->held_views, [&](const Session::HeldView& held) {
      return held.connection_id == connection_id;
    });
  }
}

void LocalAgentService::CreateSession(
    const LocalAgentServer::Request& request) {
  auto parsed = ParseSessionRequest(request.body);
  if (!parsed.has_value()) {
    Respond(request.connection_id, parsed.error().status,
            ErrorBody(parsed.error()));
    return;
  }
  if (sessions_.size() >= kMaxSessions) {
    RespondError(request.connection_id, 429, "TOO_MANY",
                 "Too many agents are connected.");
    return;
  }
  auto session = std::make_unique<Session>();
  std::array<uint8_t, 4> random;
  crypto::RandBytes(random);
  session->id = "s-" + base::HexEncodeLower(random);
  session->token = RandomString(32);
  session->client_name = agent_control::SanitizeDisplayText(
      parsed->client_name, kMaxTaskNameCharacters);
  session->stream_connection = request.connection_id;
  const std::string first_line = ToJson(
      base::DictValue()
          .Set("type", "session")
          .Set("protocolVersion", kProtocolVersion)
          .Set("sessionId", session->id)
          .Set("token", session->token)
          .Set("browserId", [] {
            base::FilePath user_data_dir;
            base::PathService::Get(chrome::DIR_USER_DATA, &user_data_dir);
            return BrowserIdFor(user_data_dir);
          }()));
  const std::string id = session->id;
  sessions_.emplace(id, std::move(session));
  server_.AsyncCall(&LocalAgentServer::StartStream)
      .WithArgs(request.connection_id, first_line);
  changed_callbacks_.Notify();
}

void LocalAgentService::EndAll(EndReason reason) {
  while (!sessions_.empty()) {
    End(std::string(sessions_.begin()->first), reason);
  }
}

void LocalAgentService::End(const std::string& session_id, EndReason reason) {
  auto found = sessions_.find(session_id);
  if (found == sessions_.end()) {
    return;
  }
  // Out of the table first: nothing below may find it again.
  std::unique_ptr<Session> session = std::move(found->second);
  sessions_.erase(found);
  if (session->stream_connection && server_ && reason != EndReason::kNone) {
    server_.AsyncCall(&LocalAgentServer::EndStream)
        .WithArgs(session->stream_connection,
                  ToJson(base::DictValue()
                             .Set("type", "ended")
                             .Set("reason", ReasonName(reason))));
  }
  std::vector<int> unanswered;
  if (session->create_connection) {
    unanswered.push_back(session->create_connection);
  }
  for (const auto& [request_id, connection] : session->waiting) {
    unanswered.push_back(connection);
  }
  for (const Session::HeldView& held : session->held_views) {
    unanswered.push_back(held.connection_id);
  }
  for (int connection : unanswered) {
    RespondError(connection, 401, "SESSION_ENDED", "The session has ended.");
  }
  session->create_timer.Stop();
  session->running.reset();
  session->runtime.reset();
  StopAgentLoads(*session);
  session->profile = nullptr;
  session->window = nullptr;
  if (!session->space_id.empty() && Spaces()) {
    Spaces()->UnbindLocalAgentSpace(session->space_id);
    agent_control::AgentControlService* control = Spaces()->agent_control();
    if (agent_control::AgentControlSession* bar =
            control->GetSession(session->space_id)) {
      agent_control::ControlView view;
      view.space_id = session->space_id;
      view.sequence = session->sequence + 1;
      view.runtime_generation = 1;
      bar->ReceiveView(std::move(view), agent_control::ViewSource::kRequest);
    }
    if (session->window_key) {
      control->DetachWindow(session->window_key);
    }
    control->StopWatching(session->space_id);
  }
  changed_callbacks_.Notify();
}

void LocalAgentService::CreateSpace(Session& session, int connection_id) {
  if (!session.space_id.empty() || session.create_connection) {
    RespondError(connection_id, 409, "SPACE_EXISTS",
                 "This session already has a Space.");
    return;
  }
  if (onboarding_window::IsOpen()) {
    RespondError(connection_id, 409, "ONBOARDING_OPEN",
                 "The welcome guide is open.");
    return;
  }
  BrowserWindowInterface* anchor = AnchorWindow();
  if (!anchor) {
    RespondError(connection_id, 409, "NO_WINDOW", "No browser window is open.");
    return;
  }
  if (!IsSpaceLayoutEnabled(anchor->GetProfile())) {
    RespondError(connection_id, 409, "SPACES_OFF", "Spaces are turned off.");
    return;
  }
  session.create_connection = connection_id;
  session.attempt = ++next_attempt_;
  session.shared_profile = g_browser_process->local_state()->GetString(
      prefs::kCloudChromeLocalAgentSharedProfile);
  session.create_timer.Start(
      FROM_HERE, kCreateSpaceTimeout,
      base::BindOnce(
          [](LocalAgentService* service, const std::string& id) {
            if (Session* timed_out = service->Find(id)) {
              service->FailSpace(*timed_out, 500, "INTERNAL",
                                 "The Space did not open in time.");
            }
          },
          base::Unretained(this), session.id));
  const bool own_profile = session.shared_profile.empty();
  auto ready = base::BindOnce(&LocalAgentService::OnProfileReady, GetWeakPtr(),
                              session.id, session.attempt, own_profile);
  if (own_profile) {
    CreateAgentProfile(std::move(ready));
  } else {
    LoadSharedProfile(session.shared_profile, std::move(ready));
  }
}

void LocalAgentService::FailSpace(Session& session,
                                  int status,
                                  std::string_view code,
                                  std::string_view message) {
  RespondError(session.create_connection, status, code, message);
  session.create_connection = 0;
  session.attempt = 0;
  session.create_timer.Stop();
  session.shared_profile.clear();
}

void LocalAgentService::OnProfileReady(const std::string& session_id,
                                       uint64_t attempt,
                                       bool own_profile,
                                       Profile* profile) {
  Session* session = Find(session_id);
  if (!session || session->attempt != attempt) {
    // The session is gone. A profile made for it is not needed; the user's own
    // profile, shared with it, stays.
    if (profile && own_profile) {
      DeleteUnusedAgentProfile(profile);
    }
    return;
  }
  if (!profile) {
    if (own_profile) {
      FailSpace(*session, 500, "INTERNAL", "The profile could not be made.");
    } else {
      FailSpace(*session, 409, "SHARED_PROFILE_MISSING",
                "The profile chosen for agents cannot be loaded.");
    }
    return;
  }
  if (!IsSpaceLayoutEnabled(profile)) {
    if (own_profile) {
      DeleteUnusedAgentProfile(profile);
    }
    FailSpace(*session, 409, "SPACES_OFF", "Spaces are turned off.");
    return;
  }
  // Hidden until it is bound: the window is the agent's from its first frame.
  Spaces()->window_switcher()->CreateSpace(
      profile,
      base::BindOnce(&LocalAgentService::OnWindowCreated, GetWeakPtr(),
                     session_id, attempt, own_profile, profile->GetWeakPtr()),
      /*show=*/false);
}

void LocalAgentService::OnWindowCreated(const std::string& session_id,
                                        uint64_t attempt,
                                        bool own_profile,
                                        base::WeakPtr<Profile> profile,
                                        BrowserWindowInterface* window) {
  Session* session = Find(session_id);
  const bool wanted = session && session->attempt == attempt;
  if (!wanted || !window ||
      !Spaces()->BindLocalAgentSpaceForWindow(window, RandomString(32))) {
    if (window && window->GetWindow()) {
      window->GetWindow()->Close();
    } else if (own_profile && profile) {
      DeleteUnusedAgentProfile(profile.get());
    }
    if (wanted) {
      FailSpace(*session, 500, "INTERNAL", "The Space could not be opened.");
    }
    return;
  }
  session->create_timer.Stop();
  session->attempt = 0;
  session->window = window;
  session->window_key = window;
  session->profile = window->GetProfile();
  session->space_id = *Spaces()->GetSpaceForWindow(window);
  const auto binding = Spaces()->GetNativeSpaceBinding(session->space_id);
  session->channel_token = binding->channel_token;
  ResetRuntime(*session);
  const std::vector<content::WebContents*> tabs = ContentsOf(window);
  if (!tabs.empty()) {
    session->first_page =
        NativePageRuntime::PageIdFor(session->space_id, tabs.front());
  }

  agent_control::AgentControlService* control = Spaces()->agent_control();
  auto bar =
      std::make_unique<agent_control::AgentControlSession>(session->space_id);
  bar->SetBackend(
      std::make_unique<LocalAgentControlBackend>(GetWeakPtr(), session->id));
  control->AdoptSession(std::move(bar));
  control->AttachWindow(session->window_key, session->space_id);
  session->phase = Phase::kAgent;
  ++session->epoch;
  if (!ApplyLease(*session)) {
    // Without the lease the agent could do nothing and the person's input
    // would not be held back: no Space rather than one in that state.
    const int connection = std::exchange(session->create_connection, 0);
    session->phase = Phase::kNone;
    session->runtime.reset();
    session->profile = nullptr;
    session->window = nullptr;
    Spaces()->UnbindLocalAgentSpace(session->space_id);
    control->DetachWindow(session->window_key);
    session->window_key = nullptr;
    session->space_id.clear();
    session->shared_profile.clear();
    window->GetWindow()->Close();
    RespondError(connection, 500, "INTERNAL", "The Space could not be opened.");
    return;
  }
  Changed(*session);
  UpdateSpaceName(*session);

  // Shown this once. A full screen window is not swapped away; the Space then
  // waits in the sidebar.
  BrowserWindowInterface* anchor = AnchorWindow();
  if (!anchor || !anchor->GetWindow() || !anchor->GetWindow()->IsFullscreen()) {
    Spaces()->window_switcher()->SwitchTo(window);
  }
  const int connection = std::exchange(session->create_connection, 0);
  Respond(connection, 200, ToJson(SpaceInfo(*session)));
}

base::DictValue LocalAgentService::SpaceInfo(const Session& session) const {
  return base::DictValue()
      .Set("spaceId", session.space_id)
      .Set("runtimeState", "running")
      .Set("runtimeGeneration", 1)
      .Set("lease",
           base::DictValue()
               .Set("holder",
                    session.phase == Phase::kPerson ? "human" : "agent")
               .Set("epoch", static_cast<int>(session.epoch))
               .Set("runtimeGeneration", 1));
}

void LocalAgentService::OnBrowserClosed(BrowserWindowInterface* browser) {
  for (const auto& [id, session] : sessions_) {
    if (session->window != browser) {
      continue;
    }
    session->runtime.reset();
    session->window = nullptr;
    session->profile = nullptr;
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&LocalAgentService::End, GetWeakPtr(), id,
                                  browser_shutdown::IsTryingToQuit() ||
                                          browser_shutdown::HasShutdownStarted()
                                      ? EndReason::kBrowserQuit
                                      : EndReason::kSpaceClosed));
  }
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&LocalAgentService::CheckLastWindow, GetWeakPtr()));
}

void LocalAgentService::CheckLastWindow() {
  std::vector<std::string> ids;
  std::vector<std::string> space_ids;
  for (const auto& [id, session] : sessions_) {
    if (session->AgentControlled() && session->window) {
      ids.push_back(id);
      space_ids.push_back(session->space_id);
    }
  }
  if (ids.empty()) {
    return;
  }
  bool user_window_left = false;
  std::vector<BrowserWindowInterface*> agent_windows;
  GlobalBrowserCollection::GetInstance()->ForEach(
      [&](BrowserWindowInterface* window) {
        if (window->IsDeleteScheduled()) {
          return true;
        }
        const std::optional<std::string> space =
            Spaces()->GetSpaceForWindow(window);
        if (space && std::ranges::contains(space_ids, *space)) {
          agent_windows.push_back(window);
        } else {
          user_window_left = true;
        }
        return true;
      });
  if (user_window_left) {
    return;
  }
  // Only agents' Spaces are left: they go too, and the browser quits as it
  // does when the last window of the user's closes.
  for (const std::string& id : ids) {
#if BUILDFLAG(IS_MAC)
    End(id, EndReason::kSpaceClosed);
#else
    End(id, EndReason::kBrowserQuit);
#endif
  }
  for (BrowserWindowInterface* window : agent_windows) {
    if (window->GetWindow()) {
      window->GetWindow()->Close();
    }
  }
}

bool LocalAgentService::ApplyLease(Session& session) {
  const bool person = session.phase == Phase::kPerson;
  return Spaces()->control_leases()->ApplyAuthoritativeLease(
      {.space_id = session.space_id,
       .holder = person ? spaces::SpaceControlLeaseRegistry::Holder::kHuman
                        : spaces::SpaceControlLeaseRegistry::Holder::kAgent,
       .principal_id = person ? kPersonPrincipal : Principal(session.id),
       .epoch = session.epoch,
       .expires_at = base::Time::Now() + kLeaseDuration,
       .runtime_generation = 1}) ==
         spaces::SpaceControlLeaseRegistry::ApplyResult::kApplied;
}

void LocalAgentService::SetPhase(Session& session, Phase phase) {
  const bool new_lease = session.phase == Phase::kNone ||
                         phase == Phase::kPerson ||
                         session.phase == Phase::kPerson;
  session.phase = phase;
  if (new_lease) {
    ++session.epoch;
    ApplyLease(session);
  }
  Changed(session);
}

void LocalAgentService::Changed(Session& session) {
  ++session.sequence;
  session.updated_at = base::Time::Now();
  if (agent_control::AgentControlSession* bar =
          Spaces()->agent_control()->GetSession(session.space_id)) {
    agent_control::ControlView view;
    view.space_id = session.space_id;
    view.phase = session.phase;
    view.sequence = session.sequence;
    view.lease_epoch = session.epoch;
    view.runtime_generation = 1;
    if (const Session::Task* task = session.CurrentTask()) {
      view.task_name = task->name;
    }
    view.snapshot_required = session.phase == Phase::kHandedBack;
    bar->ReceiveView(std::move(view), agent_control::ViewSource::kRequest);
  }
  std::vector<Session::HeldView> held;
  held.swap(session.held_views);
  for (const Session::HeldView& view : held) {
    Respond(view.connection_id, 200, ToJson(ControlViewBody(session)));
  }
}

base::DictValue LocalAgentService::ControlViewBody(
    const Session& session) const {
  base::ListValue paused;
  if (session.phase == Phase::kPerson) {
    for (const Session::Task& task : session.tasks) {
      if (task.state == "active") {
        paused.Append(task.id);
      }
    }
  }
  base::DictValue view;
  view.Set("spaceId", session.space_id);
  view.Set("phase", PhaseName(session.phase));
  view.Set("sequence", static_cast<double>(session.sequence));
  view.Set("leaseEpoch", static_cast<int>(session.epoch));
  view.Set("runtimeGeneration", 1);
  view.Set("agentPrincipalId", Principal(session.id));
  if (const Session::Task* task = session.CurrentTask()) {
    view.Set("taskId", task->id);
    if (!task->name.empty()) {
      view.Set("taskName", base::UTF16ToUTF8(task->name));
    }
  }
  view.Set("inFlight", 0);
  view.Set("clickWasInFlight", false);
  view.Set("snapshotRequired", session.phase == Phase::kHandedBack);
  view.Set("pausedTaskIds", std::move(paused));
  view.Set(
      "updatedAtMs",
      static_cast<double>(session.updated_at.InMillisecondsSinceUnixEpoch()));
  return base::DictValue()
      .Set("controlView", std::move(view))
      .Set("watched", session.watched);
}

void LocalAgentService::HandleControlView(Session& session,
                                          int connection_id,
                                          const base::DictValue& body) {
  const std::optional<double> since = body.FindDouble("sinceSequence");
  const std::optional<double> wait = body.FindDouble("waitMs");
  if ((body.Find("sinceSequence") && !since) ||
      (body.Find("waitMs") && !wait)) {
    RespondError(connection_id, 400, "INVALID_ARGUMENT",
                 "sinceSequence and waitMs are numbers.");
    return;
  }
  const bool unchanged =
      since && *since == static_cast<double>(session.sequence);
  if (!unchanged || !wait || *wait <= 0 ||
      session.held_views.size() >= kMaxHeldViews) {
    Respond(connection_id, 200, ToJson(ControlViewBody(session)));
    return;
  }
  auto timer = std::make_unique<base::OneShotTimer>();
  timer->Start(
      FROM_HERE, base::Milliseconds(std::min(*wait, double{kMaxViewWaitMs})),
      base::BindOnce(&LocalAgentService::AnswerHeldView, base::Unretained(this),
                     session.id, connection_id));
  session.held_views.push_back({connection_id, std::move(timer)});
}

void LocalAgentService::AnswerHeldView(const std::string& session_id,
                                       int connection_id) {
  Session* session = Find(session_id);
  if (!session) {
    return;
  }
  Respond(connection_id, 200, ToJson(ControlViewBody(*session)));
  std::erase_if(session->held_views, [&](const Session::HeldView& held) {
    return held.connection_id == connection_id;
  });
}

void LocalAgentService::UpdateSpaceName(Session& session) {
  if (!session.window) {
    return;
  }
  const Session::Task* task = session.CurrentTask();
  const std::u16string& name =
      task && !task->name.empty() ? task->name : session.client_name;
  Spaces()->window_switcher()->SetName(session.window, u"Agent: " + name);
}

void LocalAgentService::TakeOver(const std::string& session_id) {
  Session* session = Find(session_id);
  if (!session || session->space_id.empty()) {
    return;
  }
  if (session->phase != Phase::kPerson) {
    std::unique_ptr<RunningCommand> running = std::move(session->running);
    if (running && session->runtime) {
      ResetRuntime(*session);
    }
    // Nothing the agent started may change the page under the person.
    StopAgentLoads(*session);
    SetPhase(*session, Phase::kPerson);
    if (running) {
      const std::string& request_id = running->command.request_id;
      Reply(*session, request_id,
            RefusalReceipt(request_id, Refusal::kPersonInControl,
                           session->epoch));
      RunNext(session_id);
    }
  }
  if (agent_control::AgentControlSession* bar =
          Spaces()->agent_control()->GetSession(session->space_id)) {
    bar->OnRequestFinished(agent_control::RequestKind::kTakeover, u"");
  }
}

void LocalAgentService::HandBack(const std::string& session_id) {
  Session* session = Find(session_id);
  if (!session || session->space_id.empty()) {
    return;
  }
  if (session->phase == Phase::kPerson) {
    // The agent has to look before it acts, unless there is nothing it could
    // look at: then it goes on at once, or it could never go on.
    const std::vector<content::WebContents*> tabs = ContentsOf(session->window);
    const bool readable =
        std::ranges::any_of(tabs, [&](content::WebContents* contents) {
          return IsListed(
              *session,
              NativePageRuntime::PageIdFor(session->space_id, contents),
              contents);
        });
    SetPhase(*session, readable ? Phase::kHandedBack : Phase::kAgent);
  }
  if (agent_control::AgentControlSession* bar =
          Spaces()->agent_control()->GetSession(session->space_id)) {
    bar->OnRequestFinished(agent_control::RequestKind::kHandBack, u"");
  }
}

void LocalAgentService::Stop(const std::string& session_id) {
  End(session_id, EndReason::kStoppedByUser);
}

void LocalAgentService::SetWatched(const std::string& session_id,
                                   bool watched) {
  if (Session* session = Find(session_id)) {
    session->watched = watched;
  }
}

size_t LocalAgentService::queued_commands_for_testing() const {
  size_t queued = 0;
  for (const auto& [id, session] : sessions_) {
    queued += session->queue.size();
  }
  return queued;
}

std::vector<BrowserWindowInterface*>
LocalAgentService::GetAgentWindowsForTesting() const {
  std::vector<BrowserWindowInterface*> windows;
  for (const auto& [id, session] : sessions_) {
    if (session->window) {
      windows.push_back(session->window);
    }
  }
  return windows;
}

void LocalAgentService::HandleCommand(Session& session,
                                      int connection_id,
                                      const std::string& body) {
  auto parsed = ParseCommand(body);
  if (!parsed.has_value()) {
    Respond(connection_id, parsed.error().status, ErrorBody(parsed.error()));
    return;
  }
  Command command = std::move(*parsed);
  if (session.space_id.empty() || command.space_id != session.space_id) {
    RespondError(connection_id, 403, "NOT_AUTHORIZED",
                 "That is not this session's Space.");
    return;
  }
  const std::string request_id = command.request_id;
  if (ReceiptCache::Entry* entry = session.receipts.Find(request_id)) {
    if (entry->body != body) {
      Respond(connection_id, 200,
              ToJson(FailedReceipt(request_id, "INVALID_ARGUMENT")));
    } else if (entry->receipt.empty()) {
      session.waiting.emplace(request_id, connection_id);
    } else {
      Respond(connection_id, 200, entry->receipt);
    }
    return;
  }
  // Task commands do not wait behind page commands: a takeover asked for
  // during a wait must happen now.
  const bool task_command = command.method.starts_with("task.");
  if (!task_command && session.running &&
      session.queue.size() >= kMaxQueuedCommands) {
    RespondError(connection_id, 429, "TOO_MANY",
                 "Too many commands are waiting.");
    return;
  }
  session.receipts.Add(request_id, body);
  session.waiting.emplace(request_id, connection_id);
  if (task_command) {
    RunTaskCommand(session.id, std::move(command));
  } else {
    session.queue.push_back(std::move(command));
    RunNext(session.id);
  }
}

void LocalAgentService::Reply(Session& session,
                              const std::string& request_id,
                              base::DictValue receipt) {
  const std::string body = ToJson(receipt);
  session.receipts.Finish(request_id, body);
  const auto [first, last] = session.waiting.equal_range(request_id);
  for (auto it = first; it != last; ++it) {
    Respond(it->second, 200, body);
  }
  session.waiting.erase(first, last);
}

void LocalAgentService::RunTaskCommand(const std::string& session_id,
                                       Command command) {
  Session* session = Find(session_id);
  if (!session) {
    return;
  }
  const std::string id = command.request_id;
  const std::string method = command.method;
  auto fail = [&](std::string_view code) {
    Reply(*session, id, FailedReceipt(id, code));
  };
  if (command.expected_runtime_generation != 1) {
    fail("RUNTIME_REPLACED");
    return;
  }
  if (method == "task.resume") {
    // Only the person can hand control back.
    fail("NOT_AUTHORIZED");
    return;
  }
  switch (
      Admit(method, session->phase, command.expected_epoch, session->epoch)) {
    case Admission::kPersonInControl:
      Reply(*session, id,
            RefusalReceipt(id, Refusal::kPersonInControl, session->epoch));
      return;
    case Admission::kSnapshotRequired:
      Reply(*session, id,
            RefusalReceipt(id, Refusal::kSnapshotRequired, session->epoch));
      return;
    case Admission::kStaleEpoch:
      fail("LEASE_STALE");
      return;
    case Admission::kAllow:
      break;
  }
  if (method == "task.list") {
    base::ListValue tasks;
    for (const Session::Task& task : session->tasks) {
      tasks.Append(session->TaskValue(task));
    }
    Reply(*session, id,
          AppliedReceipt(id, base::DictValue().Set("tasks", std::move(tasks))));
    return;
  }
  if (method == "task.create") {
    if (session->ActiveTasks() >= kMaxActiveTasks) {
      // Not run, so it is not remembered either.
      const auto [first, last] = session->waiting.equal_range(id);
      for (auto it = first; it != last; ++it) {
        RespondError(it->second, 429, "TOO_MANY", "Too many tasks.");
      }
      session->waiting.erase(first, last);
      session->receipts.Remove(id);
      return;
    }
    Session::Task task;
    // Never the id of an earlier session's task, which the client may still
    // name.
    task.id = base::StrCat({"task-", std::string_view(session->id).substr(2),
                            "-", base::NumberToString(session->next_task++)});
    if (const std::string* name = command.params.FindString("name")) {
      task.name =
          agent_control::SanitizeDisplayText(*name, kMaxTaskNameCharacters);
    }
    session->tasks.push_back(task);
    UpdateSpaceName(*session);
    Changed(*session);
    Reply(*session, id,
          AppliedReceipt(
              id, base::DictValue().Set("task", session->TaskValue(task))));
    return;
  }
  Session::Task* task = session->FindTask(command.task_id);
  if (!task || (method != "task.get" && method != "task.interrupt" &&
                method != "task.finish" && method != "task.cancel")) {
    fail("INVALID_ARGUMENT");
    return;
  }
  const std::string task_id = task->id;
  if (method == "task.interrupt") {
    TakeOver(session_id);
    session = Find(session_id);
    task = session->FindTask(task_id);
  } else if (method != "task.get" && task->state == "active") {
    task->state = method == "task.finish" ? "finished" : "cancelled";
    Changed(*session);
  }
  base::DictValue result;
  result.Set("task", session->TaskValue(*task));
  const bool ends = method == "task.finish" || method == "task.cancel";
  if (ends) {
    base::ListValue retained;
    for (content::WebContents* contents : ContentsOf(session->window)) {
      const std::string page_id =
          NativePageRuntime::PageIdFor(session->space_id, contents);
      if (page_id != session->first_page) {
        retained.Append(page_id);
      }
    }
    result.Set("closedPageIds", base::ListValue());
    result.Set("retainedTaskPageIds", std::move(retained));
  }
  Reply(*session, id, AppliedReceipt(id, std::move(result)));
  if (ends && !session->ActiveTasks()) {
    End(session_id, EndReason::kTaskFinished);
  }
}

void LocalAgentService::RunNext(const std::string& session_id) {
  Session* session = Find(session_id);
  while (session && !session->running && !session->queue.empty()) {
    Command command = std::move(session->queue.front());
    session->queue.pop_front();
    Run(*session, std::move(command));
    session = Find(session_id);
  }
}

void LocalAgentService::Run(Session& session, Command command) {
  const std::string id = command.request_id;
  auto fail = [&](std::string_view code) {
    Reply(session, id, FailedReceipt(id, code));
  };
  const double now = base::Time::Now().InMillisecondsFSinceUnixEpoch();
  if (command.deadline_ms <= now) {
    fail("DEADLINE_EXCEEDED");
    return;
  }
  if (command.deadline_ms - now > kMaxCommandDuration.InMillisecondsF()) {
    fail("INVALID_ARGUMENT");
    return;
  }
  if (command.expected_runtime_generation != 1) {
    fail("RUNTIME_REPLACED");
    return;
  }
  switch (Admit(command.method, session.phase, command.expected_epoch,
                session.epoch)) {
    case Admission::kPersonInControl:
      Reply(session, id,
            RefusalReceipt(id, Refusal::kPersonInControl, session.epoch));
      return;
    case Admission::kSnapshotRequired:
      Reply(session, id,
            RefusalReceipt(id, Refusal::kSnapshotRequired, session.epoch));
      return;
    case Admission::kStaleEpoch:
      fail("LEASE_STALE");
      return;
    case Admission::kAllow:
      break;
  }
  if (!session.window || !session.runtime) {
    fail("RUNTIME_REPLACED");
    return;
  }
  const std::string& method = command.method;
  if (method == "page.element_snapshot") {
    base::DictValue receipt = FailedReceipt(id, "INVALID_ARGUMENT");
    receipt.Set("failure",
                base::DictValue().Set("reason", "unsupported_runtime"));
    Reply(session, id, std::move(receipt));
    return;
  }
  if (method == "pages.create" || method == "page.goto") {
    const std::string* url = command.params.FindString("url");
    if (!url || !IsAllowedAgentUrl(GURL(*url))) {
      fail("INVALID_ARGUMENT");
      return;
    }
    if (method == "pages.create") {
      CreatePage(session, command);
      return;
    }
  } else if (method == "page.close") {
    ClosePage(session, command);
    return;
  } else if (method != "pages.list" && method != "page.snapshot" &&
             method != "page.wait_for") {
    fail("INVALID_ARGUMENT");
    return;
  }
  content::WebContents* contents = nullptr;
  if (method != "pages.list") {
    contents = FindPageContents(session, command.page_id);
    if (!contents) {
      fail("REF_STALE");
      return;
    }
  }
  session.running = std::make_unique<RunningCommand>();
  session.running->command = std::move(command);
  session.running->serial = ++session.serial;
  session.running->load_deadline = base::Time::Now() + kLoadWait;
  // A renderer that shows a dialog or loops may never answer: the other
  // commands must not wait for it.
  session.running->timer.Start(
      FROM_HERE,
      base::Milliseconds(session.running->command.deadline_ms - now) +
          kDeadlineGrace,
      base::BindOnce(&LocalAgentService::OnCommandTimedOut, GetWeakPtr(),
                     session.id, session.running->serial));
  const std::string& running_method = session.running->command.method;
  // page.goto returns at commit, so a look waits for the load to settle.
  if (running_method == "page.snapshot" ||
      (running_method == "page.wait_for" &&
       session.LoadPending(session.running->command.page_id))) {
    WaitForLoad(session.id, session.running->serial);
  } else {
    RunInRuntime(session);
  }
}

void LocalAgentService::WaitForLoad(const std::string& session_id,
                                    uint64_t serial) {
  Session* session = Find(session_id);
  if (!session || !session->running || session->running->serial != serial) {
    return;
  }
  content::WebContents* contents =
      FindPageContents(*session, session->running->command.page_id);
  if (contents &&
      (contents->IsLoading() ||
       session->LoadPending(session->running->command.page_id)) &&
      base::Time::Now() < session->running->load_deadline) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE,
        base::BindOnce(&LocalAgentService::WaitForLoad, GetWeakPtr(),
                       session_id, serial),
        kLoadPoll);
    return;
  }
  RunInRuntime(*session);
}

void LocalAgentService::RunInRuntime(Session& session) {
  const Command& command = session.running->command;
  const std::string id = command.request_id;
  if (command.method == "page.snapshot" || command.method == "page.wait_for") {
    content::WebContents* contents = FindPageContents(session, command.page_id);
    if (!contents) {
      FinishRunning(session, FailedReceipt(id, "REF_STALE"));
      return;
    }
    // The person may have opened anything here while in control.
    if (!IsAllowedAgentUrl(contents->GetLastCommittedURL())) {
      // A tab the agent just opened has nothing to read yet.
      const AgentLoad* load = session.FindLoad(command.page_id);
      FinishRunning(session,
                    FailedReceipt(id, load && !load->committed()
                                          ? "DEADLINE_EXCEEDED"
                                          : "INVALID_ARGUMENT"));
      return;
    }
  }
  if (!session.runtime) {
    FinishRunning(session, FailedReceipt(id, "RUNTIME_REPLACED"));
    return;
  }
  base::DictValue envelope = command.envelope.Clone();
  if (command.method == "page.snapshot") {
    // There are no refs here for a newer document to make wrong, and a page
    // that changes its address while it loads must still be readable.
    envelope.Remove("expectedDocumentGeneration");
  } else if (command.method == "page.goto") {
    if (content::WebContents* contents =
            FindPageContents(session, command.page_id)) {
      session.loads[command.page_id] =
          std::make_unique<AgentLoad>(contents, base::RepeatingClosure());
    }
  }
  // The runtime may answer at once, which ends this command.
  session.runtime->Execute(
      session.profile, Principal(session.id), std::move(envelope),
      base::BindOnce(&LocalAgentService::OnRuntimeResult, GetWeakPtr(),
                     session.id, session.running->serial));
}

void LocalAgentService::OnRuntimeResult(const std::string& session_id,
                                        uint64_t serial,
                                        NativePageRuntime::Result result) {
  Session* session = Find(session_id);
  if (!session || !session->running || session->running->serial != serial) {
    return;
  }
  const Command& command = session->running->command;
  const std::string id = command.request_id;
  const std::string method = command.method;
  if (method == "page.goto") {
    // Refused before it navigated: there is nothing to follow.
    const AgentLoad* load = session->FindLoad(command.page_id);
    if (load && !load->started()) {
      session->loads.erase(command.page_id);
    }
  }
  if (!result.has_value()) {
    FinishRunning(*session, FailedReceipt(id, result.error().code));
    return;
  }
  base::DictValue* payload = result->FindDict("result");
  if (!payload) {
    FinishRunning(*session, FailedReceipt(id, "OUTCOME_UNKNOWN"));
    return;
  }
  base::DictValue value = std::move(*payload);
  if (method == "pages.list") {
    const base::ListValue* pages = value.FindList("pages");
    base::ListValue listed =
        pages ? FilterPages(*session, *pages) : base::ListValue();
    if (listed.empty() && session->phase == Phase::kHandedBack) {
      // There is nothing left to look at, so no look can be asked for.
      SetPhase(*session, Phase::kAgent);
    }
    value = base::DictValue().Set("pages", std::move(listed));
  } else if (method == "page.goto") {
    const std::string* url = value.FindString("url");
    if (!url || !IsAllowedAgentUrl(GURL(*url))) {
      FinishRunning(*session, FailedReceipt(id, "INVALID_ARGUMENT"));
      return;
    }
  } else {
    // Again after the look: the tab may have moved while it was taken.
    content::WebContents* contents =
        FindPageContents(*session, command.page_id);
    const std::string* url = value.FindStringByDottedPath("page.url");
    if (!contents || !url ||
        !IsAllowedAgentUrl(contents->GetLastCommittedURL()) ||
        !IsAllowedAgentUrl(GURL(*url))) {
      FinishRunning(*session, FailedReceipt(id, "INVALID_ARGUMENT"));
      return;
    }
    if (method == "page.snapshot") {
      base::DictValue* snapshot = value.FindDict("snapshot");
      if (!snapshot) {
        FinishRunning(*session, FailedReceipt(id, "OUTCOME_UNKNOWN"));
        return;
      }
      base::ListValue nodes = NodesInReadingOrder(*snapshot);
      bool truncated = snapshot->FindBool("truncated").value_or(false);
      // Very long texts can still make the answer too large to send.
      size_t bytes = 0;
      size_t kept = 0;
      for (; kept < nodes.size(); ++kept) {
        bytes += ToJson(nodes[kept].GetDict()).size() + 1;
        if (bytes > LocalAgentServer::kMaxResponseBytes - 64 * 1024) {
          break;
        }
      }
      while (nodes.size() > kept) {
        nodes.erase(nodes.end() - 1);
        truncated = true;
      }
      value.Set("snapshot", base::DictValue()
                                .Set("truncated", truncated)
                                .Set("nodes", std::move(nodes)));
    }
  }
  base::DictValue receipt = AppliedReceipt(id, std::move(value));
  const bool looked =
      method == "page.snapshot" && session->phase == Phase::kHandedBack;
  if (looked) {
    // The agent has seen what the person left.
    SetPhase(*session, Phase::kAgent);
  }
  FinishRunning(*session, std::move(receipt));
}

void LocalAgentService::FinishRunning(Session& session,
                                      base::DictValue receipt) {
  const std::string session_id = session.id;
  const std::unique_ptr<RunningCommand> running = std::move(session.running);
  const std::string& method = running->command.method;
  Reply(session, running->command.request_id, std::move(receipt));
  // Looks are safe to run again, and their answers can be megabytes: they are
  // not kept.
  if (method == "pages.list" || method == "page.snapshot" ||
      method == "page.wait_for") {
    session.receipts.Remove(running->command.request_id);
  }
  // Later, so that a command that answered at once has left the stack.
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&LocalAgentService::RunNext, GetWeakPtr(), session_id));
}

void LocalAgentService::OnCommandTimedOut(const std::string& session_id,
                                          uint64_t serial) {
  Session* session = Find(session_id);
  if (!session || !session->running || session->running->serial != serial) {
    return;
  }
  const std::string id = session->running->command.request_id;
  if (session->runtime) {
    ResetRuntime(*session);
  }
  FinishRunning(*session, FailedReceipt(id, "DEADLINE_EXCEEDED"));
}

void LocalAgentService::ResetRuntime(Session& session) {
  const auto binding = Spaces()->GetNativeSpaceBinding(session.space_id);
  session.runtime = std::make_unique<NativePageRuntime>(
      Spaces()->GetWeakPtr(), session.space_id, session.space_id,
      session.channel_token, binding->profile_ref, 1,
      NativePageRuntime::Options{.truncate_large_snapshots = true,
                                 .match_text_substring = true});
}

void LocalAgentService::StopAgentLoads(Session& session) {
  // Taken out first: stopping reports the navigation as failed, which must
  // not lead to anything more.
  std::vector<base::WeakPtr<content::WebContents>> loading;
  for (const auto& [page_id, load] : session.loads) {
    if (load->pending() && load->web_contents()) {
      loading.push_back(load->web_contents()->GetWeakPtr());
    }
  }
  session.loads.clear();
  for (const base::WeakPtr<content::WebContents>& contents : loading) {
    if (contents) {
      contents->Stop();
    }
  }
}

void LocalAgentService::LoadBlankIfNothingOpened(const std::string& session_id,
                                                 const std::string& page_id) {
  Session* session = Find(session_id);
  // Not when the agent has sent the tab elsewhere in the meantime. The tab may
  // still report that it is loading: the failed navigation is only just over.
  if (!session || !session->FindLoad(page_id) || session->LoadPending(page_id)) {
    return;
  }
  content::WebContents* contents = FindPageContents(*session, page_id);
  if (contents && !IsAllowedAgentUrl(contents->GetLastCommittedURL())) {
    contents->GetController().LoadURL(GURL("about:blank"), content::Referrer(),
                                      ui::PAGE_TRANSITION_TYPED, std::string());
  }
}

content::WebContents* LocalAgentService::FindPageContents(
    const Session& session,
    const std::string& page_id) const {
  // Only tabs of the agent's own window, whatever else the profile has open.
  for (content::WebContents* contents : ContentsOf(session.window)) {
    if (NativePageRuntime::PageIdFor(session.space_id, contents) == page_id) {
      return contents;
    }
  }
  return nullptr;
}

bool LocalAgentService::IsListed(const Session& session,
                                 const std::string& page_id,
                                 content::WebContents* contents) const {
  const GURL url = contents->GetLastCommittedURL();
  if (page_id == session.first_page &&
      (!IsAllowedAgentUrl(url) || url.spec() == "about:blank")) {
    return false;  // The untouched first tab.
  }
  // A tab the agent opened is its page from the start, whatever the tab still
  // shows from before.
  const AgentLoad* load = session.FindLoad(page_id);
  return IsAllowedAgentUrl(url) || (load && !load->committed());
}

base::ListValue LocalAgentService::FilterPages(Session& session,
                                               const base::ListValue& pages) {
  base::ListValue out;
  for (const base::Value& value : pages) {
    const base::DictValue* page = value.GetIfDict();
    const std::string* page_id = page ? page->FindString("pageId") : nullptr;
    content::WebContents* contents =
        page_id ? FindPageContents(session, *page_id) : nullptr;
    if (!contents || !IsListed(session, *page_id, contents)) {
      continue;
    }
    base::DictValue item = page->Clone();
    if (session.LoadPending(*page_id)) {
      item.Set("loading", true);
    }
    if (!IsAllowedAgentUrl(contents->GetLastCommittedURL())) {
      item.Set("url", "about:blank");
      item.Set("title", "");
    }
    out.Append(std::move(item));
  }
  return out;
}

void LocalAgentService::CreatePage(Session& session, const Command& command) {
  const std::string id = command.request_id;
  const GURL url(*command.params.FindString("url"));
  TabListInterface* tabs = TabsOf(session.window);
  content::WebContents* contents =
      FindPageContents(session, session.first_page);
  if (contents) {
    session.first_page.clear();
    // The new tab page it opened with is not the agent's page.
    contents->Stop();
  } else {
    if (!tabs || static_cast<size_t>(tabs->GetTabCount()) >= kMaxTabs) {
      // The limit of the Space's tabs, which the client hears as HTTP 429.
      const auto [first, last] = session.waiting.equal_range(id);
      for (auto it = first; it != last; ++it) {
        RespondError(it->second, 429, "TOO_MANY", "Too many tabs are open.");
      }
      session.waiting.erase(first, last);
      session.receipts.Remove(id);
      return;
    }
    // A new tab in the agent's window; the window is not shown or raised.
    tabs::TabInterface* tab = tabs->OpenTab(
        GURL("about:blank"), tab_list::kNoTabIndex, /*foreground=*/true);
    contents = tab ? tab->GetContents() : nullptr;
  }
  if (!contents) {
    Reply(session, id, FailedReceipt(id, "OUTCOME_UNKNOWN"));
    return;
  }
  const std::string page_id =
      NativePageRuntime::PageIdFor(session.space_id, contents);
  auto load = std::make_unique<AgentLoad>(
      contents,
      // Posted: a navigation must not be started while one is being reported.
      base::BindPostTaskToCurrentDefault(
          base::BindRepeating(&LocalAgentService::LoadBlankIfNothingOpened,
                              GetWeakPtr(), session.id, page_id)));
  AgentLoad* loading = load.get();
  session.loads[page_id] = std::move(load);
  if (!contents->GetController().LoadURL(url, content::Referrer(),
                                         ui::PAGE_TRANSITION_TYPED,
                                         std::string())) {
    loading->Fail();
  }
  base::DictValue page;
  page.Set("pageId", page_id);
  page.Set("spaceId", session.space_id);
  page.Set("runtimeGeneration", 1);
  page.Set("documentGeneration", 1);
  page.Set("url", "about:blank");
  page.Set("title", "");
  page.Set("active", false);
  page.Set("lifecycleState", "open");
  Reply(session, id,
        AppliedReceipt(id, base::DictValue().Set("page", std::move(page))));
}

void LocalAgentService::ClosePage(Session& session, const Command& command) {
  const std::string id = command.request_id;
  content::WebContents* contents = FindPageContents(session, command.page_id);
  TabListInterface* tabs = TabsOf(session.window);
  if (!contents || !tabs) {
    Reply(session, id, FailedReceipt(id, "REF_STALE"));
    return;
  }
  tabs::TabHandle handle;
  for (tabs::TabInterface* tab : tabs->GetAllTabs()) {
    if (tab && tab->GetContents() == contents) {
      handle = tab->GetHandle();
    }
  }
  if (tabs->GetTabCount() == 1) {
    // Closing the only tab would close the Space. Leave an untouched one.
    tabs::TabInterface* blank = tabs->OpenTab(
        GURL("about:blank"), tab_list::kNoTabIndex, /*foreground=*/true);
    if (blank && blank->GetContents()) {
      session.first_page =
          NativePageRuntime::PageIdFor(session.space_id, blank->GetContents());
    }
  }
  session.loads.erase(command.page_id);
  Reply(session, id, AppliedReceipt(id, base::DictValue()));
  tabs->CloseTab(handle);
}

}  // namespace cloud_chrome::local_agent
