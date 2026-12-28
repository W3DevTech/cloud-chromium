// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/local_agent/local_agent_service.h"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <deque>
#include <set>
#include <utility>

#include "base/base64url.h"
#include "base/containers/fixed_flat_map.h"
#include "base/environment.h"
#include "base/functional/bind.h"
#include "base/i18n/case_conversion.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/path_service.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/bind_post_task.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/third_party/icu/icu_utf.h"
#include "base/timer/timer.h"
#include "build/build_config.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_control_service.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_control_session.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_notices.h"
#include "chrome/browser/cloud_chrome/cloud_browsing.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_helper.h"
#include "chrome/browser/cloud_chrome/local_agent/agent_dialogs.h"
#include "chrome/browser/cloud_chrome/local_agent/agent_page.h"
#include "chrome/browser/cloud_chrome/local_agent/agent_secrets.h"
#include "chrome/browser/cloud_chrome/local_agent/agent_space_watcher.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_control_backend.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_profile.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_url_policy.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "chrome/browser/cloud_chrome/spaces/space_window_switcher.h"
#include "chrome/browser/global_features.h"
#include "chrome/browser/lifetime/browser_shutdown.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/profiles/profile_observer.h"
#include "chrome/browser/tab_list/constants.h"
#include "chrome/browser/tab_list/tab_list_interface.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/create_browser_window.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/tabs/tab_strip_model_observer.h"
#include "chrome/browser/ui/views/cloud_chrome/onboarding_window.h"  // nogncheck
#include "chrome/common/chrome_paths.h"
#include "chrome/common/pref_names.h"
#include "components/javascript_dialogs/tab_modal_dialog_manager.h"
#include "components/prefs/pref_registry_simple.h"
#include "components/prefs/pref_service.h"
#include "components/tabs/public/tab_interface.h"
#include "components/url_formatter/elide_url.h"
#include "components/version_info/version_info.h"
#include "components/performance_manager/public/decorators/page_live_state_decorator.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_process_host.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "crypto/hash.h"
#include "crypto/random.h"
#include "crypto/sha2.h"
#include "ui/base/base_window.h"
#include "ui/base/page_transition_types.h"
#include "url/gurl.h"

namespace cloud_chrome::local_agent {

namespace {

using agent_control::Phase;
using automation::NativePageRuntime;

constexpr base::TimeDelta kActionSettle = base::Milliseconds(100);
// How long a Space goes on drawing after its agent has left, to finish what was
// started.
constexpr base::TimeDelta kPageRunsOn = base::Seconds(5);
constexpr size_t kMaxQueuedCommands = 8;
constexpr size_t kMaxTabs = spaces::SpaceBrowserService::kMaxAgentTabs;
// The longest one action on a page may take.
constexpr base::TimeDelta kMaxActionDuration = base::Seconds(20);
// How long a tab that closed itself waits for the frame's own answer.
constexpr base::TimeDelta kClosedSettle = base::Milliseconds(300);
// Of a dialog's text: what is looked through for secrets, and what is sent.
constexpr size_t kDialogTextRead = 10000;
constexpr size_t kDialogTextSent = 2000;
constexpr size_t kMaxActiveTasks = 8;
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

// Null while the browser is being torn down, as when it could not start.
spaces::SpaceBrowserService* Spaces() {
  GlobalFeatures* features =
      g_browser_process ? g_browser_process->GetFeatures() : nullptr;
  return features ? features->space_browser_service() : nullptr;
}

std::u16string CutDialogText(const std::u16string& text, size_t length) {
  if (text.size() <= length) {
    return text;
  }
  // Not between the two halves of one character.
  return text.substr(0, CBU16_IS_LEAD(text[length - 1]) ? length - 1 : length);
}

int ProcessOf(content::WebContents* contents) {
  return contents->GetPrimaryMainFrame()
      ->GetProcess()
      ->GetID()
      .GetUnsafeValue();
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

// Says which tabs or windows a tab of the agent's opens: those are the agent's
// too.
class PageOpenWatcher final : public content::WebContentsObserver {
 public:
  using Opened =
      base::RepeatingCallback<void(base::WeakPtr<content::WebContents> opener,
                                   content::WebContents*,
                                   const GURL&)>;

  PageOpenWatcher(content::WebContents* contents, Opened opened)
      : content::WebContentsObserver(contents), opened_(std::move(opened)) {}

  // content::WebContentsObserver:
  void DidOpenRequestedURL(content::WebContents* new_contents,
                           content::RenderFrameHost* source_render_frame_host,
                           const GURL& url,
                           const content::Referrer& referrer,
                           WindowOpenDisposition disposition,
                           ui::PageTransition transition,
                           bool started_from_context_menu,
                           bool renderer_initiated) override {
    if (new_contents && new_contents != web_contents()) {
      opened_.Run(web_contents()->GetWeakPtr(), new_contents, url);
    }
  }

 private:
  const Opened opened_;
};

// Something a new tab was refused before it was known to be the agent's: the
// first load can be decided before the tab is in its window. Kept on the tab
// until it is (Know()).
class EarlyRefusal final : public content::WebContentsUserData<EarlyRefusal> {
 public:
  std::string reason;
  std::string url;

 private:
  friend class content::WebContentsUserData<EarlyRefusal>;
  explicit EarlyRefusal(content::WebContents* contents)
      : content::WebContentsUserData<EarlyRefusal>(*contents) {}

  WEB_CONTENTS_USER_DATA_KEY_DECL();
};

WEB_CONTENTS_USER_DATA_KEY_IMPL(EarlyRefusal);

// A name a page gave, inside the browser's own words in the list: in
// quotation marks that it cannot close, and in its own direction.
std::u16string QuotedForActivity(std::u16string name) {
  base::ReplaceChars(name, u"\"\u201c\u201d", u"'", &name);
  return base::StrCat({u"\"\u2068", name, u"\u2069\""});
}

std::string ProfileNotAvailable(const std::u16string& label) {
  return base::StrCat({"No profile called \"", base::UTF16ToUTF8(label),
                       "\" is available to agents."});
}

// The window an agent Space opens next to: the Space on screen, or else any
// normal window.
BrowserWindowInterface* AnchorWindow() {
  BrowserWindowInterface* visible =
      Spaces()->window_switcher()->visible_space();
  if (visible && !visible->IsDeleteScheduled()) {
    return visible;
  }
  // Not one of the windows that no one has looked at.
  BrowserWindowInterface* found = nullptr;
  GlobalBrowserCollection::GetInstance()->ForEach(
      [&](BrowserWindowInterface* window) {
        if (window->GetType() == BrowserWindowInterface::TYPE_NORMAL &&
            !window->IsDeleteScheduled() &&
            !spaces::SpaceBrowserService::IsAgentOnlyWindow(window)) {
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

// A key of `page.element_press`, as the list of what agents did says it.
std::u16string KeyInWords(const std::string& key) {
  static constexpr auto kWords =
      base::MakeFixedFlatMap<std::string_view, std::u16string_view>(
          {{"ArrowDown", u"Down arrow"},
           {"ArrowLeft", u"Left arrow"},
           {"ArrowRight", u"Right arrow"},
           {"ArrowUp", u"Up arrow"},
           {"PageDown", u"Page Down"},
           {"PageUp", u"Page Up"}});
  const auto found = kWords.find(key);
  return found == kWords.end() ? base::UTF8ToUTF16(key)
                               : std::u16string(found->second);
}

}  // namespace

// DeveloperToolsAvailability is kept in the profile itself and can change
// while an agent works there.
class LocalAgentService::ProfilePolicy final : public ProfileObserver {
 public:
  ProfilePolicy(LocalAgentService* service, Profile* profile)
      : service_(service), path_(profile->GetPath()) {
    observation_.Observe(profile);
    registrar_.Init(profile->GetPrefs());
    registrar_.Add(prefs::kDevToolsAvailability,
                   base::BindRepeating(&LocalAgentService::CheckProfile,
                                       base::Unretained(service), path_));
  }

  // ProfileObserver:
  void OnProfileWillBeDestroyed(Profile* profile) override {
    // Deletes this.
    service_->profile_policies_.erase(base::FilePath(path_));
  }

 private:
  const raw_ptr<LocalAgentService> service_;
  const base::FilePath path_;
  PrefChangeRegistrar registrar_;
  base::ScopedObservation<Profile, ProfileObserver> observation_{this};
};

// Says which tabs leave an agent's window.
class LocalAgentService::TabsLeaving final : public TabStripModelObserver {
 public:
  TabsLeaving(LocalAgentService* service,
              std::string space_id,
              TabStripModel* model)
      : service_(service), space_id_(std::move(space_id)) {
    model->AddObserver(this);
  }

  // TabStripModelObserver:
  void OnTabStripModelChanged(
      TabStripModel* tab_strip_model,
      const TabStripModelChange& change,
      const TabStripSelectionChange& selection) override {
    if (change.type() == TabStripModelChange::kInserted) {
      for (const auto& added : change.GetInsert()->contents) {
        service_->OnTabInserted(space_id_, added.contents);
      }
    } else if (change.type() == TabStripModelChange::kReplaced) {
      service_->OnTabInserted(space_id_, change.GetReplace()->new_contents);
    } else if (change.type() == TabStripModelChange::kRemoved) {
      for (const auto& removed : change.GetRemove()->contents) {
        service_->Forget(space_id_, removed.contents);
      }
    }
  }

 private:
  const raw_ptr<LocalAgentService> service_;
  const std::string space_id_;
};

struct LocalAgentService::RunningCommand {
  Command command;
  uint64_t serial = 0;
  base::Time load_deadline;
  base::OneShotTimer timer;
  // An action: the tab acted on, whether the page may have had input, and what
  // the browser refused meanwhile.
  base::WeakPtr<content::WebContents> acted_on;
  bool input_sent = false;
  std::string refused;
  std::string refused_url;
  // What it set off: the tab whose dialog came up, the first tab the page
  // opened, and whether its own tab closed itself.
  base::WeakPtr<content::WebContents> dialog_on;
  std::string opened;
  bool closed = false;
  // For the list of what agents did: where the input went, and what it was.
  // `tried` says it of a command that was stopped, or whose outcome is not
  // known: the list never says done of what may not have been.
  GURL url;
  // Of that page, as the hide list names it (also where `url` has no host).
  std::string site;
  std::u16string did;
  std::u16string tried;
  bool cut_short = false;
};

struct LocalAgentService::AgentSpace {
  std::string space_id;
  raw_ptr<BrowserWindowInterface> window = nullptr;
  std::u16string name_key;
  std::u16string name;
  // Empty: its own temporary profile.
  base::FilePath shared_profile;
  // What the last session left: the tabs it could see, and where its lease and
  // view counters stood.
  std::set<std::string> known_pages;
  std::map<std::string, std::string> openers;
  std::string first_page;
  uint64_t epoch = 0;
  uint64_t sequence = 0;
  // The next agent sees nothing until the person presses Hand back.
  bool needs_hand_back = false;
  // The person has had it on screen.
  bool visited = false;
  // Only while no session holds it and the person has not used it.
  std::unique_ptr<AgentSpaceWatcher> watcher;
  // Stops the drawing a while after the agent has left.
  base::OneShotTimer park_timer;
  // For as long as the Space is there.
  std::unique_ptr<TabsLeaving> leaving;
};

// A task may outlive individual commands, wait on a login, or yield control.
// Track membership for the whole lease, independently of extension settings.
namespace {
class TaskProtection final : public TabStripModelObserver {
 public:
  explicit TaskProtection(TabStripModel* model) {
    model->AddObserver(this);
    for (int i = 0; i < model->count(); ++i) {
      Protect(model->GetWebContentsAt(i));
    }
  }

  ~TaskProtection() override {
    for (auto& [key, contents] : pages_) {
      if (contents) {
        performance_manager::PageLiveStateDecorator::SetHasAgentTask(
            contents.get(), false);
      }
    }
  }

  void OnTabStripModelChanged(
      TabStripModel* model,
      const TabStripModelChange& change,
      const TabStripSelectionChange& selection) override {
    if (change.type() == TabStripModelChange::kInserted) {
      for (const auto& tab : change.GetInsert()->contents) {
        Protect(tab.contents);
      }
    } else if (change.type() == TabStripModelChange::kRemoved) {
      for (const auto& tab : change.GetRemove()->contents) {
        Release(tab.contents);
      }
    } else if (change.type() == TabStripModelChange::kReplaced) {
      Release(change.GetReplace()->old_contents);
      Protect(change.GetReplace()->new_contents);
    }
  }

 private:
  void Protect(content::WebContents* contents) {
    pages_[contents] = contents->GetWeakPtr();
    performance_manager::PageLiveStateDecorator::SetHasAgentTask(contents, true);
  }

  void Release(content::WebContents* contents) {
    pages_.erase(contents);
    performance_manager::PageLiveStateDecorator::SetHasAgentTask(contents, false);
  }

  std::map<content::WebContents*, base::WeakPtr<content::WebContents>> pages_;
};
}  // namespace

struct LocalAgentService::Session {
  std::unique_ptr<TaskProtection> protection;
  struct Task {
    std::string id;
    std::u16string name;
    std::string state = "active";
  };
  struct HeldView {
    int connection_id = 0;
    std::unique_ptr<base::OneShotTimer> timer;
  };
  // A secret.get that waits.
  struct HeldAsk {
    int connection_id = 0;
    std::string request_id;
    std::string ask_id;
    std::unique_ptr<base::OneShotTimer> timer;
  };

  std::string id;
  std::string token;
  // The program's id, which its references belong to.
  std::string program;
  std::u16string client_name;
  int stream_connection = 0;

  // The task's name, reserved from the moment the Space is asked for.
  std::u16string name;
  std::u16string name_key;
  // The person's profile. Empty: a temporary one of the agent's own.
  base::FilePath shared_profile;
  // What an error says the profile is called.
  std::u16string profile_label;
  // "agent", "browser" or "space".
  std::string chosen_by;
  bool continued = false;

  // Set while the Space is being made.
  uint64_t attempt = 0;
  int create_connection = 0;
  base::OneShotTimer create_timer;

  // The Space. `space_id` is empty until there is one.
  std::string space_id;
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
  // The tabs of the Space that the agent may see: those it opened, those they
  // opened, and all that were there when the person pressed Hand back.
  std::set<std::string> known_pages;
  // Of the tabs a page opened: the page id of that page.
  std::map<std::string, std::string> openers;
  std::map<std::string, std::unique_ptr<PageOpenWatcher>> open_watchers;
  NeedsPerson needs = NeedsPerson::kNone;
  std::u16string reason;
  // What the bar says the agent signed in to last.
  std::u16string account_note;
  // The last navigation the agent started in each tab, by page id.
  std::map<std::string, std::unique_ptr<AgentLoad>> loads;

  std::unique_ptr<RunningCommand> running;
  std::deque<Command> queue;
  uint64_t serial = 0;
  ReceiptCache receipts;
  // What a tab was refused while no action on it was running, by page id:
  // the reason and the address. The next answer about the tab says it.
  std::map<std::string, std::pair<std::string, std::string>> refusals;
  std::multimap<std::string, int> waiting;  // requestId to connection.
  std::vector<HeldView> held_views;
  std::vector<HeldAsk> held_asks;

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

AgentActivity::AgentActivity() = default;
AgentActivity::AgentActivity(const AgentActivity&) = default;
AgentActivity& AgentActivity::operator=(const AgentActivity&) = default;
AgentActivity::~AgentActivity() = default;

AgentSpaceState::AgentSpaceState() = default;
AgentSpaceState::AgentSpaceState(const AgentSpaceState&) = default;
AgentSpaceState& AgentSpaceState::operator=(const AgentSpaceState&) = default;
AgentSpaceState::~AgentSpaceState() = default;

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
  asks_subscription_ = sign_in_.RegisterOnChanged(base::BindRepeating(
      &LocalAgentService::OnAsksChanged, base::Unretained(this)));
  browser_observation_.Observe(GlobalBrowserCollection::GetInstance());
  if (ProfileManager* manager = g_browser_process->profile_manager()) {
    MigrateSharedProfile();
    profiles_observation_.Observe(&manager->GetProfileAttributesStorage());
  }
  if (Spaces()) {
    Spaces()->SetAgentOnlyCallback(base::BindRepeating(
        &LocalAgentService::IsAgentOnly, base::Unretained(this)));
    Spaces()->SetAgentSpaceCallback(base::BindRepeating(
        &LocalAgentService::IsAgentSpaceWindow, base::Unretained(this)));
    Spaces()->SetAgentRefusedCallback(base::BindRepeating(
        &LocalAgentService::OnAgentRefused, base::Unretained(this)));
    Spaces()->SetAgentDialogsCallback(base::BindRepeating(
        &LocalAgentService::DialogManagerFor, base::Unretained(this)));
    Spaces()->SetAgentTabClosingCallback(base::BindRepeating(
        &LocalAgentService::OnTabClosing, base::Unretained(this)));
  }
  prefs_.Init(local_state);
  prefs_.Add(prefs::kCloudChromeLocalAgentEnabled,
             base::BindRepeating(&LocalAgentService::OnEnabledChanged,
                                 base::Unretained(this)));
  if (local_state->FindPreference(prefs::kDevToolsRemoteDebuggingAllowed)) {
    prefs_.Add(prefs::kDevToolsRemoteDebuggingAllowed,
               base::BindRepeating(&LocalAgentService::OnPolicyChanged,
                                   base::Unretained(this)));
  }
  OnEnabledChanged();
}

void LocalAgentService::Shutdown() {
  weak_factory_.InvalidateWeakPtrs();
  EndAll(EndReason::kBrowserQuit);
  sign_in_.DropAll();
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
  profiles_observation_.Reset();
  agent_spaces_.clear();
  profile_policies_.clear();
  if (Spaces()) {
    Spaces()->SetAgentOnlyCallback(base::NullCallback());
    Spaces()->SetAgentSpaceCallback(base::NullCallback());
    Spaces()->SetAgentRefusedCallback(base::NullCallback());
    Spaces()->SetAgentDialogsCallback(base::NullCallback());
    Spaces()->SetAgentTabClosingCallback(base::NullCallback());
    if (spaces_subscription_) {
      Spaces()->window_switcher()->SetAutoRevealCallback(base::NullCallback());
    }
  }
  spaces_subscription_ = {};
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
  for (const auto& [space_id, record] : agent_spaces_) {
    RequireHandBack(*record);
  }
  StopServer();
  SetStatus(Status::kOff, std::string());
}

void LocalAgentService::OnPolicyChanged() {
  std::set<base::FilePath> profiles;
  for (const auto& [space_id, record] : agent_spaces_) {
    profiles.insert(record->shared_profile);
  }
  for (const auto& [id, session] : sessions_) {
    profiles.insert(session->shared_profile);
  }
  for (const base::FilePath& path : profiles) {
    if (!path.empty()) {
      CheckProfile(path);
    }
  }
}

void LocalAgentService::MigrateSharedProfile() {
  // What the person confirmed in the menu this replaces was reading. It turns
  // no switch on, since the switch now lets an agent act.
  g_browser_process->local_state()->ClearPref(
      prefs::kCloudChromeLocalAgentSharedProfile);
}

void LocalAgentService::OnProfileWasRemoved(const base::FilePath& profile_path,
                                            const std::u16string&) {
  sign_in_.DropProfile(profile_path);
  SecretHideList::Get().Erase(profile_path.BaseName().AsUTF8Unsafe());
}

void LocalAgentService::OnProfileLocalAgentsAllowedChanged(
    const base::FilePath& profile_path) {
  CheckProfile(profile_path);
}

void LocalAgentService::OnProfileSigninRequiredChanged(
    const base::FilePath& profile_path) {
  CheckProfile(profile_path);
}

void LocalAgentService::OnProfileSupervisedUserIdChanged(
    const base::FilePath& profile_path) {
  CheckProfile(profile_path);
}

void LocalAgentService::OnProfileNameChanged(
    const base::FilePath& profile_path,
    const std::u16string& old_profile_name) {
  for (const auto& [id, session] : sessions_) {
    if (session->shared_profile == profile_path && !session->space_id.empty()) {
      Changed(*session);
    }
  }
  if (Spaces()) {
    Spaces()->agent_notices()->Refresh();
  }
}

void LocalAgentService::WatchProfilePolicy(Profile* profile) {
  std::unique_ptr<ProfilePolicy>& watched =
      profile_policies_[profile->GetPath()];
  if (!watched) {
    watched = std::make_unique<ProfilePolicy>(this, profile);
  }
}

void LocalAgentService::Forget(const std::string& space_id,
                               content::WebContents* contents) {
  if (AgentPage* page = contents ? AgentPage::FromWebContents(contents)
                                 : nullptr) {
    page->SetCollecting(false);
  }
  const std::string page_id =
      NativePageRuntime::PageIdFor(space_id, contents);
  if (AgentSpace* record = FindAgentSpace(space_id)) {
    record->known_pages.erase(page_id);
    record->openers.erase(page_id);
  }
  if (Session* session = FindHolder(space_id)) {
    session->known_pages.erase(page_id);
    session->openers.erase(page_id);
    session->open_watchers.erase(page_id);
    session->loads.erase(page_id);
  }
}

void LocalAgentService::CheckProfile(const base::FilePath& profile_path) {
  if (!IsAvailable(profile_path)) {
    RevokeProfile(profile_path);
  }
  changed_callbacks_.Notify();
}

void LocalAgentService::RevokeProfile(const base::FilePath& profile_path) {
  sign_in_.DropProfile(profile_path);
  for (const auto& [space_id, record] : agent_spaces_) {
    if (record->shared_profile == profile_path) {
      RequireHandBack(*record);
    }
  }
  std::vector<std::string> ids;
  for (const auto& [id, session] : sessions_) {
    if (session->shared_profile == profile_path) {
      ids.push_back(id);
    }
  }
  for (const std::string& id : ids) {
    Session* session = Find(id);
    if (session && session->attempt) {
      FailSpace(*session, 409, "PROFILE_NOT_AVAILABLE",
                ProfileNotAvailable(session->profile_label));
    } else if (session && !session->space_id.empty()) {
      End(id, EndReason::kSharingChanged);
    }
  }
}

void LocalAgentService::WatchSpaces() {
  if (spaces_subscription_ || !Spaces()) {
    return;
  }
  spaces::SpaceWindowSwitcher* switcher = Spaces()->window_switcher();
  spaces_subscription_ = switcher->RegisterOnChanged(base::BindRepeating(
      &LocalAgentService::OnSpacesChanged, base::Unretained(this)));
  switcher->SetAutoRevealCallback(base::BindRepeating(
      &LocalAgentService::MayRevealSpace, base::Unretained(this)));
  OnSpacesChanged();
}

void LocalAgentService::OnSpacesChanged() {
  BrowserWindowInterface* visible =
      Spaces()->window_switcher()->visible_space();
  if (!visible || visible->IsDeleteScheduled()) {
    return;
  }
  const std::optional<std::string> space_id =
      Spaces()->GetSpaceForWindow(visible);
  if (AgentSpace* record = space_id ? FindAgentSpace(*space_id) : nullptr) {
    if (record->window == visible) {
      record->visited = true;
      const Session* holder = FindHolder(record->space_id);
      if (!holder || !holder->AgentControlled()) {
        Spaces()->window_switcher()->SetAgentDrawing(visible, false);
      }
    }
    return;
  }
  if (spaces::SpaceBrowserService::WasOpenedHiddenWindow(visible)) {
    return;
  }
  const base::FilePath path = visible->GetProfile()->GetPath();
  std::erase(used_profiles_, path);
  used_profiles_.insert(used_profiles_.begin(), path);
}

bool LocalAgentService::IsAgentOnly(BrowserWindowInterface* window) const {
  const std::optional<std::string> space_id =
      Spaces()->GetSpaceForWindow(window);
  const AgentSpace* record = space_id ? FindAgentSpace(*space_id) : nullptr;
  if (!record) {
    // One being made for an agent, not yet its Space.
    return spaces::SpaceBrowserService::WasOpenedHiddenWindow(window);
  }
  const Session* holder = FindHolder(record->space_id);
  return (holder && holder->AgentControlled()) || !record->visited;
}

bool LocalAgentService::IsAgentSpaceWindow(
    BrowserWindowInterface* window) const {
  const std::optional<std::string> space_id =
      Spaces()->GetSpaceForWindow(window);
  const AgentSpace* record = space_id ? FindAgentSpace(*space_id) : nullptr;
  return record && record->window == window;
}

bool LocalAgentService::MayRevealSpace(BrowserWindowInterface* window) const {
  return !IsAgentOnly(window);
}

std::optional<base::FilePath> LocalAgentService::DefaultProfile() const {
  const std::vector<AvailableProfile> available = ListAvailableProfiles();
  if (available.empty()) {
    return std::nullopt;
  }
  if (available.size() == 1) {
    return available.front().path;
  }
  auto offered = [&](const base::FilePath& path) {
    return std::ranges::contains(available, path, &AvailableProfile::path);
  };
  // The one the person used last: by the Spaces they had on screen, then by
  // what the browser keeps.
  for (const base::FilePath& path : used_profiles_) {
    if (offered(path)) {
      return path;
    }
  }
  ProfileManager* manager = g_browser_process->profile_manager();
  if (offered(manager->GetLastUsedProfileDir())) {
    return manager->GetLastUsedProfileDir();
  }
  base::FilePath latest = available.front().path;
  base::Time latest_time;
  for (const AvailableProfile& profile : available) {
    const ProfileAttributesEntry* entry =
        manager->GetProfileAttributesStorage().GetProfileAttributesWithPath(
            profile.path);
    if (entry && entry->GetActiveTime() > latest_time) {
      latest_time = entry->GetActiveTime();
      latest = profile.path;
    }
  }
  return latest;
}

base::ListValue LocalAgentService::ProfileList() const {
  const std::optional<base::FilePath> chosen = DefaultProfile();
  base::ListValue list;
  for (const AvailableProfile& profile : ListAvailableProfiles()) {
    list.Append(base::DictValue()
                    .Set("id", profile.id)
                    .Set("name", base::UTF16ToUTF8(profile.name))
                    .Set("isDefault", chosen == profile.path));
  }
  return list;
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
  if (request.route == LocalAgentServer::Route::kProfiles) {
    WatchSpaces();
    Respond(connection, 200,
            ToJson(base::DictValue().Set("profiles", ProfileList())));
    return;
  }
  if (request.route == LocalAgentServer::Route::kMobile) {
    // The local companion holds a separate random capability. Only its
    // digest is passed to the browser. Agent session tokens never qualify.
    const auto digest =
        base::Environment::Create()->GetVar("CLOUDCHROMIUM_MOBILE_SHA256");
    if (!digest || request.token.size() != 64 ||
        *digest != base::HexEncodeLower(crypto::hash::Sha256(request.token))) {
      RespondError(connection, 403, "NOT_AUTHORIZED", "Unavailable.");
      return;
    }
    const auto body =
        base::JSONReader::ReadDict(request.body, base::JSON_PARSE_RFC);
    const auto* op = body ? body->FindString("op") : nullptr;
    const auto* id = body ? body->FindString("id") : nullptr;
    if (op && *op == "status") {
      base::ListValue agents;
      for (const auto& [key, current] : sessions_) {
        agents.Append(base::DictValue()
                          .Set("id", key)
                          .Set("task", base::UTF16ToUTF8(current->name))
                          .Set("client", base::UTF16ToUTF8(current->client_name)));
      }
      base::ListValue asks;
      for (const SecretAsk* ask : sign_in_.OpenAsks()) {
        if (ask->kind == SecretAsk::Kind::kUnlock) {
          asks.Append(base::DictValue()
                          .Set("id", ask->id)
                          .Set("site", base::UTF16ToUTF8(ask->site))
                          .Set("profile", base::UTF16ToUTF8(ask->profile_name))
                          .Set("task", base::UTF16ToUTF8(ask->task_name)));
        }
      }
      Respond(connection, 200,
              ToJson(base::DictValue()
                         .Set("agents", std::move(agents))
                         .Set("asks", std::move(asks))));
      return;
    }
    if (op && id && *op == "stop" && Find(*id)) {
      Stop(*id);
      Respond(connection, 200, "{}");
      return;
    }
    if (op && id && (*op == "allow" || *op == "deny")) {
      for (const SecretAsk* ask : sign_in_.OpenAsks()) {
        if (ask->id == *id && ask->kind == SecretAsk::Kind::kUnlock) {
          if (*op == "allow") {
            sign_in_.Unlock(*id);
          } else {
            sign_in_.Decline(*id);
          }
          // Unlock can still require local authentication. Never report a fill.
          Respond(connection, 200, "{}");
          return;
        }
      }
    }
    RespondError(connection, 400, "INVALID_ARGUMENT", "No current request.");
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
  if (request.route == LocalAgentServer::Route::kCreateSpace) {
    CreateSpace(*session, connection, request.body);
    return;
  }
  const std::optional<base::DictValue> body =
      base::JSONReader::ReadDict(request.body, base::JSON_PARSE_RFC);
  if (!body) {
    RespondError(connection, 400, "INVALID_ARGUMENT",
                 "The body must be a JSON object.");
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
    std::erase_if(session->held_asks, [&](const Session::HeldAsk& held) {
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
  session->client_name = agent_control::SanitizeDisplayText(parsed->client_name, 80);
  session->program = parsed->program_id.empty() ? RandomString(16)
                                                : parsed->program_id;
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
  session->protection.reset();
  const bool needed_person = session->needs != NeedsPerson::kNone;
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
  for (const Session::HeldAsk& held : session->held_asks) {
    unanswered.push_back(held.connection_id);
  }
  for (int connection : unanswered) {
    RespondError(connection, 401, "SESSION_ENDED", "The session has ended.");
  }
  session->create_timer.Stop();
  // A filled field that was not sent does not stay behind.
  if (session->window) {
    for (content::WebContents* contents : ContentsOf(session->window)) {
      if (AgentPage* page = AgentPage::FromWebContents(contents)) {
        page->ClearFilledSecrets();
      }
    }
  }
  sign_in_.OnSessionEnded(session->id, session->program,
                          session->shared_profile,
                          reason == EndReason::kStoppedByUser);
  if (reason == EndReason::kSharingChanged &&
      !session->shared_profile.empty()) {
    sign_in_.DropProfile(session->shared_profile);
  } else if (reason == EndReason::kDisabled) {
    sign_in_.DropAll();
  }
  // An agent that leaves by itself may have sent something last. Its answer
  // must still come, or the page would look as if it was never sent.
  ReleaseTabs(*session, /*stop_loads=*/reason != EndReason::kTaskFinished &&
                            reason != EndReason::kNone);
  // The list goes with the browser.
  if (session->running && reason != EndReason::kBrowserQuit) {
    RecordIfSent(*session, *session->running, /*completed=*/false);
  }
  session->running.reset();
  session->runtime.reset();
  StopAgentLoads(*session);
  session->open_watchers.clear();
  // What the next agent of this name finds. The window may be gone, and the
  // record with it.
  if (AgentSpace* record = FindAgentSpace(session->space_id)) {
    record->epoch = session->epoch;
    record->sequence = session->sequence + 1;
    record->first_page = session->first_page;
    record->known_pages = session->known_pages;
    record->openers = session->openers;
    if (reason == EndReason::kStoppedByUser || reason == EndReason::kDisabled ||
        reason == EndReason::kSharingChanged ||
        session->phase == Phase::kPerson) {
      RequireHandBack(*record);
    } else if (!record->needs_hand_back) {
      // After the loads were stopped, so that they do not count.
      record->watcher = std::make_unique<AgentSpaceWatcher>(
          record->window,
          base::BindOnce(
              [](LocalAgentService* service, const std::string& space_id) {
                // Not destroyed here: the watcher is what calls.
                if (AgentSpace* used = service->FindAgentSpace(space_id)) {
                  used->needs_hand_back = true;
                }
              },
              base::Unretained(this), session->space_id));
    }
  }
  if (AgentSpace* record = FindAgentSpace(session->space_id);
      record && record->window) {
    record->park_timer.Start(
        FROM_HERE, kPageRunsOn,
        base::BindOnce(
            [](LocalAgentService* service, const std::string& space_id) {
              AgentSpace* left = service->FindAgentSpace(space_id);
              if (left && left->window && Spaces()) {
                Spaces()->window_switcher()->SetAgentDrawing(left->window,
                                                             false);
              }
            },
            base::Unretained(this), session->space_id));
  }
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
  if (needed_person) {
    // The session is gone, so this clears it.
    TellNeeds(session->space_id);
  }
  changed_callbacks_.Notify();
}

void LocalAgentService::CreateSpace(Session& session,
                                    int connection_id,
                                    const std::string& body) {
  const auto request = ParseCreateRequest(body);
  if (!request.has_value()) {
    Respond(connection_id, request.error().status, ErrorBody(request.error()));
    return;
  }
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
  WatchSpaces();

  // The order of these checks matters: an agent learns nothing about the
  // profile another one works in.
  const TaskName& name = request->name;
  for (const auto& [id, other] : sessions_) {
    if (other->name_key == name.key) {
      RespondError(connection_id, 409, "NAME_IN_USE",
                   "Another agent is working under this name. Use another "
                   "name, or wait until it has finished.");
      return;
    }
  }
  // Only a Space an agent made is ever matched.
  AgentSpace* record = nullptr;
  for (const auto& [space_id, candidate] : agent_spaces_) {
    if (candidate->name_key == name.key && candidate->window &&
        !candidate->window->IsDeleteScheduled()) {
      record = candidate.get();
    }
  }
  if (record && !record->shared_profile.empty() &&
      !IsAvailable(record->shared_profile)) {
    RespondError(connection_id, 409, "NAME_NOT_AVAILABLE",
                 "This name belongs to an open Space that agents can no longer "
                 "use. Use another name.");
    return;
  }
  const std::vector<AvailableProfile> available = ListAvailableProfiles();
  const AvailableProfile* requested = nullptr;
  std::u16string requested_label;
  if (request->profile) {
    requested_label = agent_control::SanitizeDisplayText(*request->profile,
                                                         kMaxNameCharacters);
    for (const AvailableProfile& profile : available) {
      if (profile.id == *request->profile) {
        requested = &profile;
      }
    }
    int named = 0;
    const auto wanted = ParseName(*request->profile);
    if (!requested && wanted.has_value()) {
      for (const AvailableProfile& profile : available) {
        if (base::i18n::FoldCase(profile.name) == wanted->key) {
          requested = &profile;
          ++named;
        }
      }
    }
    if (named > 1) {
      RespondError(connection_id, 409, "PROFILE_AMBIGUOUS",
                   "More than one available profile has this name. Use its "
                   "id.");
      return;
    }
    if (!requested) {
      // The same answer whether there is no such profile or it is off.
      RespondError(connection_id, 409, "PROFILE_NOT_AVAILABLE",
                   ProfileNotAvailable(requested_label));
      return;
    }
  }

  if (record) {
    if ((requested && requested->path != record->shared_profile) ||
        (request->empty_profile && !record->shared_profile.empty())) {
      RespondError(connection_id, 409, "NAME_IN_OTHER_PROFILE",
                   "This name is already open in another profile. Leave the "
                   "profile out to go on there, or use another name.");
      return;
    }
    if (!IsSpaceLayoutEnabled(record->window->GetProfile())) {
      RespondError(connection_id, 409, "SPACES_OFF", "Spaces are turned off.");
      return;
    }
    session.create_connection = connection_id;
    session.name = record->name;
    session.name_key = record->name_key;
    session.shared_profile = record->shared_profile;
    session.chosen_by = "space";
    session.continued = true;
    if (!HoldSpace(session, record->window, record)) {
      FailSpace(session, 409, "NAME_NOT_AVAILABLE",
                "This name belongs to an open Space that agents can no longer "
                "use. Use another name.");
      return;
    }
    SpaceOpened(session);
    return;
  }

  size_t open = agent_spaces_.size();
  for (const auto& [id, other] : sessions_) {
    open += other->attempt ? 1 : 0;
  }
  if (open >= kMaxAgentSpaces) {
    RespondError(connection_id, 409, "TOO_MANY_SPACES",
                 "Too many agent Spaces are open. Ask the user to close some.");
    return;
  }
  session.create_connection = connection_id;
  session.attempt = ++next_attempt_;
  session.name = name.shown;
  session.name_key = name.key;
  session.continued = false;
  session.shared_profile.clear();
  session.chosen_by = "browser";
  if (requested) {
    session.shared_profile = requested->path;
    session.profile_label = requested_label;
    session.chosen_by = "agent";
  } else if (request->empty_profile) {
    session.chosen_by = "agent";
  } else if (const std::optional<base::FilePath> chosen = DefaultProfile()) {
    session.shared_profile = *chosen;
    session.profile_label = ProfileName(*chosen);
  }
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
  // The name is free again.
  session.name.clear();
  session.name_key.clear();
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
  const std::string unavailable = ProfileNotAvailable(session->profile_label);
  if (!profile) {
    if (own_profile) {
      FailSpace(*session, 500, "INTERNAL", "The profile could not be made.");
    } else {
      // Never another profile instead, nor an empty one.
      FailSpace(*session, 409, "PROFILE_NOT_AVAILABLE", unavailable);
    }
    return;
  }
  // The person may have closed their last window while the profile loaded:
  // an agent's Space would then be all there is, with nothing to show it.
  if (!AnchorWindow()) {
    if (own_profile) {
      DeleteUnusedAgentProfile(profile);
    }
    FailSpace(*session, 409, "NO_WINDOW", "No browser window is open.");
    return;
  }
  if (!own_profile) {
    WatchProfilePolicy(profile);
    if (IsForbiddenByProfilePolicy(profile)) {
      // Known only now that it is loaded. Its switch goes off, so that it is
      // not named again; that fails this request.
      if (ProfileAttributesEntry* entry =
              g_browser_process->profile_manager()
                  ->GetProfileAttributesStorage()
                  .GetProfileAttributesWithPath(profile->GetPath())) {
        entry->SetLocalAgentsAllowed(false);
      }
      session = Find(session_id);
      if (session && session->attempt == attempt) {
        FailSpace(*session, 409, "PROFILE_NOT_AVAILABLE", unavailable);
      }
      return;
    }
    if (!IsAvailable(session->shared_profile)) {
      FailSpace(*session, 409, "PROFILE_NOT_AVAILABLE", unavailable);
      return;
    }
  }
  const bool spaces_off = !IsSpaceLayoutEnabled(profile);
  if (spaces_off || GetBrowserWindowCreationStatusForProfile(*profile) !=
                        BrowserWindowInterface::CreationStatus::kOk) {
    if (own_profile) {
      DeleteUnusedAgentProfile(profile);
    }
    if (spaces_off) {
      FailSpace(*session, 409, "SPACES_OFF", "Spaces are turned off.");
    } else if (own_profile) {
      FailSpace(*session, 500, "INTERNAL", "The Space could not be opened.");
    } else {
      FailSpace(*session, 409, "PROFILE_NOT_AVAILABLE", unavailable);
    }
    return;
  }
  // Never shown: the person switches to it when they want to. Its pages get the
  // size the person would see.
  spaces::SpaceWindowSwitcher::CreateOptions options;
  options.for_agent = true;
  if (BrowserWindowInterface* anchor = AnchorWindow();
      anchor && anchor->GetWindow()) {
    options.bounds = anchor->GetWindow()->IsFullscreen()
                         ? anchor->GetWindow()->GetRestoredBounds()
                         : anchor->GetWindow()->GetBounds();
  }
  Spaces()->window_switcher()->CreateSpace(
      profile,
      base::BindOnce(&LocalAgentService::OnWindowCreated, GetWeakPtr(),
                     session_id, attempt, own_profile, profile->GetWeakPtr()),
      options);
}

void LocalAgentService::OnWindowCreated(const std::string& session_id,
                                        uint64_t attempt,
                                        bool own_profile,
                                        base::WeakPtr<Profile> profile,
                                        BrowserWindowInterface* window) {
  Session* session = Find(session_id);
  const bool wanted = session && session->attempt == attempt;
  const bool allowed =
      wanted && (own_profile || IsAvailable(session->shared_profile));
  // As in OnProfileReady(). The new window does not count: it is the agent's.
  const bool alone = wanted && !AnchorWindow();
  if (!allowed || alone || !window ||
      !HoldSpace(*session, window, nullptr)) {
    if (window && window->GetWindow()) {
      window->GetWindow()->Close();
    } else if (own_profile && profile) {
      DeleteUnusedAgentProfile(profile.get());
    }
    if (wanted && !allowed) {
      FailSpace(*session, 409, "PROFILE_NOT_AVAILABLE",
                ProfileNotAvailable(session->profile_label));
    } else if (alone) {
      FailSpace(*session, 409, "NO_WINDOW", "No browser window is open.");
    } else if (wanted) {
      FailSpace(*session, 500, "INTERNAL", "The Space could not be opened.");
    }
    return;
  }
  SpaceOpened(*session);
}

bool LocalAgentService::HoldSpace(Session& session,
                                  BrowserWindowInterface* window,
                                  AgentSpace* record) {
  // A window that has a Space of its own keeps its id, so page ids stay valid.
  if (!Spaces()->BindLocalAgentSpaceForWindow(window, RandomString(32))) {
    return false;
  }
  session.window = window;
  session.window_key = window;
  session.profile = window->GetProfile();
  session.space_id = *Spaces()->GetSpaceForWindow(window);
  const auto binding = Spaces()->GetNativeSpaceBinding(session.space_id);
  session.channel_token = binding->channel_token;
  ResetRuntime(session);
  const std::vector<content::WebContents*> tabs = ContentsOf(window);
  if (record) {
    session.first_page = record->first_page;
    session.known_pages = record->known_pages;
    session.openers = record->openers;
    // Higher than what the last session left, which the lease registry and the
    // bar would refuse as old.
    session.epoch = record->epoch;
    session.sequence = record->sequence;
  } else if (!tabs.empty()) {
    session.first_page =
        NativePageRuntime::PageIdFor(session.space_id, tabs.front());
    session.known_pages = {session.first_page};
  }
  for (content::WebContents* contents : tabs) {
    if (session.known_pages.contains(
            NativePageRuntime::PageIdFor(session.space_id, contents))) {
      Know(session, contents);
    }
  }

  agent_control::AgentControlService* control = Spaces()->agent_control();
  auto bar =
      std::make_unique<agent_control::AgentControlSession>(session.space_id);
  bar->SetBackend(
      std::make_unique<LocalAgentControlBackend>(GetWeakPtr(), session.id));
  control->AdoptSession(std::move(bar));
  control->AttachWindow(session.window_key, session.space_id);
  if (record && record->needs_hand_back) {
    session.phase = Phase::kPerson;
    session.needs = NeedsPerson::kContinue;
  } else if (record && HasReadablePage(session)) {
    // It has to look before it acts.
    session.phase = Phase::kHandedBack;
  } else {
    session.phase = Phase::kAgent;
  }
  ++session.epoch;
  if (!ApplyLease(session)) {
    // Without the lease the agent could do nothing and the person's input
    // would not be held back: no session rather than one in that state.
    session.phase = Phase::kNone;
    session.needs = NeedsPerson::kNone;
    session.runtime.reset();
    session.open_watchers.clear();
    session.known_pages.clear();
    session.first_page.clear();
    session.profile = nullptr;
    session.window = nullptr;
    Spaces()->UnbindLocalAgentSpace(session.space_id);
    control->DetachWindow(session.window_key);
    control->StopWatching(session.space_id);
    session.window_key = nullptr;
    session.space_id.clear();
    return false;
  }
  session.protection = std::make_unique<TaskProtection>(window->GetTabStripModel());
  if (record) {
    record->watcher.reset();
    record->park_timer.Stop();
  } else {
    auto made = std::make_unique<AgentSpace>();
    made->space_id = session.space_id;
    made->window = window;
    made->name = session.name;
    made->name_key = session.name_key;
    made->shared_profile = session.shared_profile;
    made->first_page = session.first_page;
    made->known_pages = session.known_pages;
    made->leaving = std::make_unique<TabsLeaving>(this, session.space_id,
                                                  window->GetTabStripModel());
    agent_spaces_[session.space_id] = std::move(made);
    for (content::WebContents* contents : tabs) {
      OnTabInserted(session.space_id, contents);
    }
    // The name is the Space's from here on; the person may change it.
    Spaces()->window_switcher()->SetName(window, session.name);
  }
  Spaces()->window_switcher()->SetAgentDrawing(window,
                                               session.phase != Phase::kPerson);
  Changed(session);
  return true;
}

void LocalAgentService::SpaceOpened(Session& session) {
  session.create_timer.Stop();
  session.attempt = 0;
  const int connection = std::exchange(session.create_connection, 0);
  Respond(connection, 200, ToJson(SpaceInfo(session)));
  if (session.needs != NeedsPerson::kNone) {
    TellNeeds(session.space_id);
  } else if (const std::optional<AgentSpaceState> state =
                 GetAgentSpace(session.space_id)) {
    Spaces()->agent_notices()->AgentStarted(
        {.space_id = state->space_id,
         .window = state->window,
         .shared_profile = state->shared_profile,
         .continued = session.continued});
  }
  changed_callbacks_.Notify();
}

base::DictValue LocalAgentService::SpaceInfo(const Session& session) const {
  base::DictValue profile;
  profile.Set("kind", session.shared_profile.empty() ? "empty" : "shared");
  base::ListValue available;
  for (const AvailableProfile& offered : ListAvailableProfiles()) {
    if (offered.path == session.shared_profile) {
      profile.Set("id", offered.id);
      profile.Set("name", base::UTF16ToUTF8(offered.name));
    }
    available.Append(base::DictValue()
                         .Set("id", offered.id)
                         .Set("name", base::UTF16ToUTF8(offered.name)));
  }
  return base::DictValue()
      .Set("spaceId", session.space_id)
      .Set("runtimeState", "running")
      .Set("runtimeGeneration", 1)
      .Set("lease",
           base::DictValue()
               .Set("holder",
                    session.phase == Phase::kPerson ? "human" : "agent")
               .Set("epoch", static_cast<int>(session.epoch))
               .Set("runtimeGeneration", 1))
      .Set("name", base::UTF16ToUTF8(session.name))
      .Set("continued", session.continued)
      .Set("waitingForPerson", session.needs == NeedsPerson::kContinue)
      .Set("profile", std::move(profile))
      .Set("profileChosenBy", session.chosen_by)
      .Set("availableProfiles", std::move(available));
}

LocalAgentService::AgentSpace* LocalAgentService::FindAgentSpace(
    const std::string& space_id) {
  const auto it = agent_spaces_.find(space_id);
  return it == agent_spaces_.end() ? nullptr : it->second.get();
}

const LocalAgentService::AgentSpace* LocalAgentService::FindAgentSpace(
    const std::string& space_id) const {
  const auto it = agent_spaces_.find(space_id);
  return it == agent_spaces_.end() ? nullptr : it->second.get();
}

const LocalAgentService::Session* LocalAgentService::FindHolder(
    const std::string& space_id) const {
  for (const auto& [id, session] : sessions_) {
    if (session->space_id == space_id) {
      return session.get();
    }
  }
  return nullptr;
}

LocalAgentService::Session* LocalAgentService::FindHolder(
    const std::string& space_id) {
  return const_cast<Session*>(std::as_const(*this).FindHolder(space_id));
}

AgentSpaceState LocalAgentService::StateOf(const AgentSpace& record) const {
  AgentSpaceState state;
  state.space_id = record.space_id;
  state.window = record.window;
  state.name = record.name;
  state.shared_profile = record.shared_profile;
  state.visited = record.visited;
  if (const Session* holder = FindHolder(record.space_id)) {
    state.connected = true;
    state.agent_controlled = holder->AgentControlled();
    state.needs = holder->needs;
    state.reason = holder->reason;
  }
  return state;
}

std::optional<AgentSpaceState> LocalAgentService::GetAgentSpace(
    const std::string& space_id) const {
  const AgentSpace* record = FindAgentSpace(space_id);
  return record ? std::optional<AgentSpaceState>(StateOf(*record))
                : std::nullopt;
}

size_t LocalAgentService::AgentsInProfile(const base::FilePath& path) const {
  return std::ranges::count_if(sessions_, [&](const auto& entry) {
    return entry.second->shared_profile == path &&
           !entry.second->space_id.empty();
  });
}

void LocalAgentService::TellNeeds(const std::string& space_id,
                                  bool handed_back) {
  const std::optional<AgentSpaceState> state = GetAgentSpace(space_id);
  if (!state || !Spaces()) {
    return;
  }
  agent_control::AgentNotices* notices = Spaces()->agent_notices();
  if (state->needs == NeedsPerson::kNone) {
    notices->ClearNeedsPerson(space_id, handed_back);
    return;
  }
  agent_control::PersonNeed need;
  need.space_id = space_id;
  need.window = state->window;
  need.shared_profile = state->shared_profile;
  need.reason = state->reason;
  need.kind = state->needs == NeedsPerson::kAsked
                  ? agent_control::PersonNeed::Kind::kAsked
                  : agent_control::PersonNeed::Kind::kContinue;
  notices->SetNeedsPerson(std::move(need));
}

void LocalAgentService::SetNeeds(Session& session,
                                 NeedsPerson needs,
                                 std::u16string reason) {
  if (session.needs == needs && session.reason == reason) {
    return;
  }
  session.needs = needs;
  session.reason = std::move(reason);
  // Only Hand back ends a need while its session lives.
  TellNeeds(session.space_id, needs == NeedsPerson::kNone);
}

void LocalAgentService::RequireHandBack(AgentSpace& record) {
  record.needs_hand_back = true;
  record.watcher.reset();
}

void LocalAgentService::OnBrowserCreated(BrowserWindowInterface* browser) {
  // Later: whoever made the window has set up Spaces for it by then.
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&LocalAgentService::WatchSpaces, GetWeakPtr()));
}

void LocalAgentService::OnBrowserClosed(BrowserWindowInterface* browser) {
  std::vector<std::string> closed;
  for (const auto& [space_id, record] : agent_spaces_) {
    if (record->window == browser) {
      closed.push_back(space_id);
    }
  }
  for (const std::string& space_id : closed) {
    agent_spaces_.erase(space_id);
    if (Spaces()) {
      Spaces()->agent_notices()->SpaceClosed(space_id);
    }
  }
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
  if (agent_spaces_.empty()) {
    return;
  }
  bool user_window_left = false;
  std::vector<BrowserWindowInterface*> agent_windows;
  GlobalBrowserCollection::GetInstance()->ForEach(
      [&](BrowserWindowInterface* window) {
        if (window->IsDeleteScheduled()) {
          return true;
        }
        if (IsAgentOnly(window)) {
          agent_windows.push_back(window);
        } else {
          user_window_left = true;
        }
        return true;
      });
  if (user_window_left || agent_windows.empty()) {
    return;
  }
  // Only agents' Spaces are left: they go too, and the browser quits as it
  // does when the last window of the user's closes.
  std::vector<std::string> ids;
  for (const auto& [id, session] : sessions_) {
    if (std::ranges::contains(agent_windows, session->window.get())) {
      ids.push_back(id);
    }
  }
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
    view.profile = ProfileName(session.shared_profile);
    view.account_note = session.account_note;
    if (session.needs == NeedsPerson::kContinue) {
      view.person_note =
          u"An agent wants to continue here. Press Hand back to allow it.";
    } else if (session.needs == NeedsPerson::kAsked) {
      // Quoted and after fixed words: the reason is the agent's, not ours.
      view.person_note =
          session.reason.empty()
              ? std::u16string(u"The agent asked you to take over")
              : base::StrCat(
                    {u"The agent says: \"\u2068", session.reason, u"\u2069\""});
    }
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
  if (session.needs != NeedsPerson::kNone) {
    view.Set("waitingForPerson",
             session.needs == NeedsPerson::kAsked ? "asked" : "continue");
  }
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

std::u16string LocalAgentService::ProfileName(
    const base::FilePath& shared_profile) const {
  if (shared_profile.empty()) {
    return u"Empty profile";
  }
  const ProfileAttributesEntry* entry =
      g_browser_process->profile_manager()
          ->GetProfileAttributesStorage()
          .GetProfileAttributesWithPath(shared_profile);
  return entry ? agent_control::SanitizeDisplayText(
                     base::UTF16ToUTF8(entry->GetName()), kMaxNameCharacters)
               : std::u16string();
}

void LocalAgentService::OnTabInserted(const std::string& space_id,
                                      content::WebContents* contents) {
  // Whoever holds the Space: a password the person types in a tab of an
  // agent's Space is never to be read by an agent.
  if (const AgentSpace* record = FindAgentSpace(space_id)) {
    AgentPage::Attach(contents,
                      record->shared_profile.BaseName().AsUTF8Unsafe());
  }
}

bool LocalAgentService::IsDrawnForAgentForTesting(
    BrowserWindowInterface* window) const {
  return Spaces()->window_switcher()->IsAgentDrawing(window);
}

void LocalAgentService::Know(Session& session, content::WebContents* contents) {
  const std::string page_id =
      NativePageRuntime::PageIdFor(session.space_id, contents);
  session.known_pages.insert(page_id);
  AgentPage::Attach(contents,
                    session.shared_profile.BaseName().AsUTF8Unsafe());
  if (const EarlyRefusal* early = EarlyRefusal::FromWebContents(contents)) {
    session.refusals[page_id] = {early->reason, early->url};
    contents->RemoveUserData(EarlyRefusal::UserDataKey());
  }
  if (!session.open_watchers.contains(page_id)) {
    session.open_watchers[page_id] = std::make_unique<PageOpenWatcher>(
        contents, base::BindRepeating(&LocalAgentService::OnPageOpened,
                                      GetWeakPtr(), session.id));
  }
}

void LocalAgentService::OnPageOpened(const std::string& session_id,
                                     base::WeakPtr<content::WebContents> opener,
                                     content::WebContents* contents,
                                     const GURL& url) {
  Session* session = Find(session_id);
  if (!session || session->space_id.empty()) {
    return;
  }
  Know(*session, contents);
  const std::string page_id =
      NativePageRuntime::PageIdFor(session->space_id, contents);
  if (opener) {
    session->openers[page_id] =
        NativePageRuntime::PageIdFor(session->space_id, opener.get());
  }
  // What the person opens while in control is not the agent's doing.
  if (!session->AgentControlled()) {
    return;
  }
  RunningCommand* running = session->running.get();
  if (running && opener && running->acted_on.get() == opener.get() &&
      running->opened.empty()) {
    running->opened = page_id;
  }
  Record(*session, url, u"opened a new tab");
}

bool LocalAgentService::HasReadablePage(const Session& session) const {
  return std::ranges::any_of(
      ContentsOf(session.window), [&](content::WebContents* contents) {
        return IsListed(
            session,
            NativePageRuntime::PageIdFor(session.space_id, contents), contents);
      });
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
    sign_in_.OnTakeOver(session_id);
    ReleaseTabs(*session, /*stop_loads=*/true);
    StopAgentLoads(*session);
    Spaces()->window_switcher()->SetAgentDrawing(session->window, false);
    SetPhase(*session, Phase::kPerson);
    if (running) {
      RecordIfSent(*session, *running, /*completed=*/false);
      const std::string& request_id = running->command.request_id;
      // Input that may have reached the page must not be sent again.
      Reply(*session, request_id,
            running->input_sent
                ? FailedReceipt(request_id, "OUTCOME_UNKNOWN")
                : RefusalReceipt(request_id, Refusal::kPersonInControl,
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
    // Whatever is in the Space now is what the person gives the agent.
    for (content::WebContents* contents : ContentsOf(session->window)) {
      Know(*session, contents);
      // A first tab the person has used is theirs to keep: the agent's next
      // page opens beside it.
      const GURL url = contents->GetLastCommittedURL();
      if (NativePageRuntime::PageIdFor(session->space_id, contents) ==
              session->first_page &&
          IsAllowedAgentUrl(url) && url.spec() != "about:blank") {
        session->first_page.clear();
      }
    }
    if (AgentSpace* record = FindAgentSpace(session->space_id)) {
      record->needs_hand_back = false;
    }
    SetNeeds(*session, NeedsPerson::kNone, std::u16string());
    // A password typed while in control is asked for before the first look.
    // A dialog the person left open is closed with "no", as at Take over: the
    // agent could neither look at its page nor answer it.
    for (content::WebContents* contents : ContentsOf(session->window)) {
      if (auto* dialogs =
              javascript_dialogs::TabModalDialogManager::FromWebContents(
                  contents)) {
        dialogs->CancelDialogs(contents, /*reset_state=*/false);
      }
      if (AgentPage* page = AgentPage::FromWebContents(contents)) {
        page->TakeTypedSecrets(base::DoNothing());
      }
    }
    Spaces()->window_switcher()->SetAgentDrawing(session->window, true);
    // The agent has to look before it acts, unless there is nothing it could
    // look at: then it goes on at once, or it could never go on.
    SetPhase(*session,
             HasReadablePage(*session) ? Phase::kHandedBack : Phase::kAgent);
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
  if (command.method == "secret.get") {
    HandleSecretStatus(session, connection_id, command);
    return;
  }
  const std::string request_id = command.request_id;
  // A text to type may be a password: a digest is enough to know a repeat by.
  const std::string kept =
      command.method == "page.element_fill" || command.method == "page.dialog"
          ? crypto::SHA256HashString(body)
          : body;
  if (ReceiptCache::Entry* entry = session.receipts.Find(request_id)) {
    if (entry->body != kept) {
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
  session.receipts.Add(request_id, kept);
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
    // The task and its Space have one name.
    const std::string* given = command.params.FindString("name");
    const auto parsed = ParseName(given ? std::string_view(*given) : "");
    if (!parsed.has_value() || parsed->key != session->name_key) {
      fail("INVALID_ARGUMENT");
      return;
    }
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
    task.name = parsed->shown;
    session->tasks.push_back(task);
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
    const base::Value* reason = command.params.Find("reason");
    if (reason && (!reason->is_string() ||
                   reason->GetString().size() > kMaxReasonBytes)) {
      fail("INVALID_ARGUMENT");
      return;
    }
    Record(*session, GURL(), u"asked for your help");
    // Set before the takeover, so that the bar and the held views say why.
    session->needs = NeedsPerson::kAsked;
    session->reason =
        reason ? agent_control::SanitizeDisplayText(reason->GetString(),
                                                    kMaxReasonCharacters)
               : std::u16string();
    TakeOver(session_id);
    session = Find(session_id);
    TellNeeds(session->space_id);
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
      if (page_id != session->first_page &&
          session->known_pages.contains(page_id)) {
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
  // A tab on an own computer is not an agent's: there is no way to it yet.
  if (method != "pages.list" && method != "pages.create") {
    content::WebContents* target = FindPageContents(session, command.page_id);
    if (target && cloud_tabs::CloudTabHelper::RunsOnOwnComputer(target)) {
      Reply(session, id, BrowserRefusalReceipt(id, "on_another_computer"));
      return;
    }
  }
  if (method == "page.element_snapshot") {
    base::DictValue receipt = FailedReceipt(id, "INVALID_ARGUMENT");
    receipt.Set("failure",
                base::DictValue().Set("reason", "unsupported_runtime"));
    Reply(session, id, std::move(receipt));
    return;
  }
  std::optional<ActionRequest> action;
  std::optional<SecretRequest> secret;
  std::optional<DialogAnswer> answer;
  if (method == "pages.create" || method == "page.goto") {
    const std::string* url = command.params.FindString("url");
    if (url && IsOutOfReachUrl(GURL(*url))) {
      Reply(session, id, BrowserRefusalReceipt(id, "not_for_agents"));
      return;
    }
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
  } else if (IsActionMethod(method)) {
    action = ParseAction(command);
    // Checked again here, next to the input, though a switch that goes off
    // ends the session.
    if (!action || (!session.shared_profile.empty() &&
                    !IsAvailable(session.shared_profile))) {
      fail("INVALID_ARGUMENT");
      return;
    }
  } else if (method == "page.dialog") {
    answer = ParseDialogAnswer(command);
    if (!answer || (!session.shared_profile.empty() &&
                    !IsAvailable(session.shared_profile))) {
      fail("INVALID_ARGUMENT");
      return;
    }
  } else if (IsSecretMethod(method)) {
    secret = ParseSecretRequest(command);
    // Checked again here, next to the secret.
    if (!secret || (!session.shared_profile.empty() &&
                    !IsAvailable(session.shared_profile))) {
      fail("INVALID_ARGUMENT");
      return;
    }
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
  if (contents && !answer) {
    // Nothing gets through to a page that waits for an answer.
    if (content::WebContents* asking = FindBlockingDialog(session, contents)) {
      base::DictValue receipt = BrowserRefusalReceipt(id, "dialog_open");
      receipt.FindDict("failure")->Set("dialog", DialogValue(session, asking));
      Reply(session, id, std::move(receipt));
      return;
    }
  }
  session.running = std::make_unique<RunningCommand>();
  session.running->command = std::move(command);
  session.running->serial = ++session.serial;
  session.running->load_deadline = base::Time::Now() + kLoadWait;
  // A renderer that shows a dialog or loops may never answer: the other
  // commands must not wait for it.
  base::TimeDelta allowed =
      base::Milliseconds(session.running->command.deadline_ms - now);
  if (action) {
    allowed = std::min(allowed, kMaxActionDuration);
  }
  session.running->timer.Start(
      FROM_HERE, allowed + kDeadlineGrace,
      base::BindOnce(&LocalAgentService::OnCommandTimedOut, GetWeakPtr(),
                     session.id, session.running->serial));
  if (action) {
    RunAction(session, std::move(*action));
    return;
  }
  if (secret) {
    RunSecret(session, std::move(*secret));
    return;
  }
  if (answer) {
    RunDialogAnswer(session, *answer);
    return;
  }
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
    // The person may have moved the tab while this command waited.
    if (cloud_tabs::CloudTabHelper::RunsOnOwnComputer(contents)) {
      FinishRunning(session,
                    BrowserRefusalReceipt(id, "on_another_computer"));
      return;
    }
    // The person may have opened anything here while in control.
    if (IsOutOfReachUrl(contents->GetLastCommittedURL())) {
      FinishRunning(session, BrowserRefusalReceipt(id, "not_for_agents"));
      return;
    }
    if (!IsAllowedAgentUrl(contents->GetLastCommittedURL())) {
      // A tab the agent just opened has nothing to read yet.
      const AgentLoad* load = session.FindLoad(command.page_id);
      const bool coming =
          (load && !load->committed()) ||
          (contents->GetLastCommittedURL().is_empty() && contents->IsLoading());
      FinishRunning(session, FailedReceipt(id, coming ? "DEADLINE_EXCEEDED"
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
      const std::string* url = command.params.FindString("url");
      Record(session, GURL(url ? *url : std::string()), u"opened a page");
      sign_in_.OnLeftByAgent(contents);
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
  // More passwords than can be hidden: the page is not read at all.
  if (method == "page.snapshot" || method == "page.wait_for") {
    content::WebContents* contents =
        FindPageContents(*session, command.page_id);
    if (contents &&
        SecretHideList::Get().IsFull(
            session->shared_profile.BaseName().AsUTF8Unsafe(),
            SecretHideList::SiteOfPage(contents))) {
      FinishRunning(*session,
                    BrowserRefusalReceipt(id, "too_many_passwords"));
      return;
    }
  }
  // A redirect to a page no agent gets to, or a site that asks with the
  // browser's own sign-in box or for a certificate, whatever the runtime made
  // of it.
  const std::string refused = session->running->refused;
  if (method == "page.goto" &&
      (refused == "not_for_agents" || refused == "http_sign_in" ||
       refused == "client_certificate")) {
    FinishRunning(*session, BrowserRefusalReceipt(id, refused));
    return;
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
  if (method == "page.snapshot") {
    content::WebContents* contents =
        FindPageContents(*session, command.page_id);
    AgentPage* agent =
        contents ? AgentPage::FromWebContents(contents) : nullptr;
    if (agent) {
      sign_in_.OnLook(session->program, session->shared_profile, contents,
                      agent->last_look_had_password_field());
    }
  }
  if (method != "pages.list") {
    content::WebContents* contents =
        FindPageContents(*session, command.page_id);
    base::DictValue* page = value.FindDict("page");
    if (contents && page && method != "page.goto") {
      DescribePage(*session, command.page_id, contents, *page);
    }
    HideSecrets(contents, *session, value);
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
  const std::string* status = receipt.FindString("status");
  RecordIfSent(session, *running,
               status && *status == "applied" && !running->cut_short);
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
  content::WebContents* acted_on = session->running->acted_on.get();
  if (acted_on) {
    if (AgentPage* page = AgentPage::FromWebContents(acted_on)) {
      page->Cancel();
    }
    Spaces()->window_switcher()->SetAgentActing(session->window, false);
  }
  FinishRunning(*session,
                FailedReceipt(id, session->running->input_sent
                                      ? "OUTCOME_UNKNOWN"
                                      : "DEADLINE_EXCEEDED"));
}

void LocalAgentService::ResetRuntime(Session& session) {
  const auto binding = Spaces()->GetNativeSpaceBinding(session.space_id);
  // Looks go through our own renderer class, which gives refs and leaves
  // password fields out.
  auto look = base::BindRepeating(
      [](const std::string& profile, content::WebContents* contents,
         size_t max_nodes,
         automation::SnapshotBuilder::Callback callback) {
        AgentPage::Attach(contents, profile)
            ->Look(max_nodes, std::move(callback));
      },
      session.shared_profile.BaseName().AsUTF8Unsafe());
  session.runtime = std::make_unique<NativePageRuntime>(
      Spaces()->GetWeakPtr(), session.space_id, session.space_id,
      session.channel_token, binding->profile_ref, 1,
      NativePageRuntime::Options{.truncate_large_snapshots = true,
                                 .match_text_substring = true,
                                 .take_snapshot = std::move(look)});
}

void LocalAgentService::RunAction(Session& session, ActionRequest request) {
  const std::string session_id = session.id;
  const std::string id = session.running->command.request_id;
  content::WebContents* contents =
      FindPageContents(session, session.running->command.page_id);
  if (!contents) {
    FinishRunning(session, FailedReceipt(id, "REF_STALE"));
    return;
  }
  const GURL url = contents->GetLastCommittedURL();
  if (cloud_tabs::CloudTabHelper::RunsOnOwnComputer(contents)) {
    FinishRunning(session, BrowserRefusalReceipt(id, "on_another_computer"));
    return;
  }
  if (IsOutOfReachUrl(url)) {
    FinishRunning(session, BrowserRefusalReceipt(id, "not_for_agents"));
    return;
  }
  if (!IsAllowedAgentUrl(url)) {
    FinishRunning(session, FailedReceipt(id, "INVALID_ARGUMENT"));
    return;
  }
  AgentPage* page = AgentPage::Attach(
      contents, session.shared_profile.BaseName().AsUTF8Unsafe());
  if (!page->IsOfThisDocument(request.document_generation)) {
    FinishRunning(session, FailedReceipt(id, "REF_STALE"));
    return;
  }
  content::RenderFrameHost* frame = contents->GetPrimaryMainFrame();
  if (!request.ref.empty()) {
    std::string token;
    frame = ParseElementRef(request.ref, &token, &request.action->node_id)
                ? page->FrameOfDocument(token)
                : nullptr;
    if (!frame) {
      FinishRunning(session, FailedReceipt(id, "REF_STALE"));
      return;
    }
  } else if (request.action->kind == mojom::AgentActionKind::kPress) {
    if (content::RenderFrameHost* focused = contents->GetFocusedFrame()) {
      // Keys go only into frames the agent can read.
      if (!std::ranges::contains(page->Frames(), focused)) {
        FinishRunning(session, BrowserRefusalReceipt(id, "focus_moved"));
        return;
      }
      frame = focused;
    }
  }
  // The words for the list, from the look the ref is from. A page may put a
  // secret into them.
  base::DictValue words;
  words.Set("name", page->NameOf(request.ref));
  HideSecrets(contents, session, words);
  const std::u16string name =
      agent_control::SanitizeDisplayText(*words.FindString("name"), 60);
  const std::u16string shown = QuotedForActivity(name);
  // What it did, and what it tried to do if it does not get to its answer.
  auto say = [&](std::u16string_view done, std::u16string_view attempt,
                 std::u16string_view what) {
    session.running->did = base::StrCat({done, what});
    session.running->tried = base::StrCat({u"tried to ", attempt, what});
  };
  switch (request.action->kind) {
    case mojom::AgentActionKind::kClick:
      say(u"pressed ", u"press ",
          name.empty() ? u"something on the page" : shown);
      break;
    case mojom::AgentActionKind::kFill:
      say(u"filled in ", u"fill in ", name.empty() ? u"a field" : shown);
      break;
    case mojom::AgentActionKind::kSelect:
      say(u"chose an option in ", u"choose an option in ",
          name.empty() ? u"a list" : shown);
      break;
    case mojom::AgentActionKind::kPress:
      say(u"pressed ", u"press ",
          base::StrCat(
              {u"the ", KeyInWords(request.action->value), u" key"}));
      break;
    case mojom::AgentActionKind::kScroll:
      break;
  }
  session.running->url = url;
  session.running->site = SecretHideList::SiteOfPage(contents);
  page->SetHeld(true);
  Spaces()->window_switcher()->SetAgentActing(session.window, true);
  session.running->acted_on = contents->GetWeakPtr();
  // What was refused before this is old news, but for a dialog that nobody
  // answered in time.
  const auto before = session.refusals.find(session.running->command.page_id);
  if (before != session.refusals.end()) {
    if (before->second.first == "dialog_timeout") {
      session.running->refused = before->second.first;
    }
    session.refusals.erase(before);
  }
  // From here on the page may have had input, whatever comes of the answer.
  session.running->input_sent = true;
  page->Act(frame, std::move(request.action),
            base::BindOnce(&LocalAgentService::OnActionResult, GetWeakPtr(),
                           session_id, session.running->serial));
}

void LocalAgentService::OnActionResult(const std::string& session_id,
                                       uint64_t serial,
                                       mojom::AgentActionResultPtr result) {
  // A moment for what the input set off: a refused window or file chooser, the
  // start of a navigation.
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE,
      base::BindOnce(&LocalAgentService::FinishAction, GetWeakPtr(), session_id,
                     serial, std::move(result)),
      kActionSettle);
}

void LocalAgentService::FinishAction(const std::string& session_id,
                                     uint64_t serial,
                                     mojom::AgentActionResultPtr result) {
  Session* session = Find(session_id);
  if (!session || !session->running || session->running->serial != serial) {
    return;
  }
  const std::string id = session->running->command.request_id;
  const std::string method = session->running->command.method;
  Spaces()->window_switcher()->SetAgentActing(session->window, false);
  if (session->running->closed) {
    FinishInterrupted(session_id, serial);
    return;
  }
  if (!result || result->cancelled) {
    FinishRunning(*session, FailedReceipt(id, "OUTCOME_UNKNOWN"));
    return;
  }
  if (!result->failure.empty()) {
    const bool option = result->failure == "option_disabled";
    base::DictValue receipt = BrowserRefusalReceipt(
        id, option ? std::string("disabled") : result->failure);
    base::DictValue* failure = receipt.FindDict("failure");
    if (option) {
      const base::DictValue& params = session->running->command.params;
      const std::string* wanted = params.FindString("label");
      wanted = wanted ? wanted : params.FindString("value");
      failure->Set("option",
                   wanted ? *wanted
                          : base::NumberToString(
                                params.FindInt("index").value_or(0)));
    }
    // Something reached the page first: it is not the same as nothing done.
    if (result->input_sent) {
      failure->Set("inputSent", true);
      if (result->total) {
        failure->Set("typed", static_cast<int>(result->typed));
        failure->Set("of", static_cast<int>(result->total));
      }
    }
    session->running->input_sent = result->input_sent;
    FinishRunning(*session, std::move(receipt));
    return;
  }
  base::DictValue value;
  if (method == "page.element_fill") {
    value.Set("verified", result->verified);
    value.Set("found", true);
    value.Set("length", static_cast<int>(result->length));
    if (result->actual) {
      value.Set("actual", *result->actual);
    }
  } else if (method == "page.scroll") {
    value.Set("scrolled", result->scrolled);
  }
  content::WebContents* contents = session->running->acted_on.get();
  if (contents && (method == "page.element_click" ||
                   method == "page.element_press" || method == "page.dialog")) {
    sign_in_.OnInput(contents);
  }
  HideSecrets(contents, *session, value);
  AddSetOff(*session, value);
  FinishRunning(*session, AppliedReceipt(id, std::move(value)));
}

void LocalAgentService::AddSetOff(Session& session, base::DictValue& value) {
  const RunningCommand& running = *session.running;
  if (!running.refused.empty()) {
    value.Set("refused", running.refused);
    if (!running.refused_url.empty()) {
      // By the site the input went to: the tab may have closed itself.
      base::DictValue address;
      address.Set("refusedUrl", running.refused_url);
      SecretHideList::Get().HideIn(
          session.shared_profile.BaseName().AsUTF8Unsafe(),
          running.site, address);
      value.Set("refusedUrl", std::move(*address.FindString("refusedUrl")));
    }
  }
  if (!running.opened.empty() && FindPageContents(session, running.opened)) {
    value.Set("opened", base::DictValue().Set("pageId", running.opened));
  }
  content::WebContents* asking = running.dialog_on.get();
  const AgentDialogs* dialogs =
      asking ? AgentDialogs::FromWebContents(asking) : nullptr;
  if (dialogs && dialogs->pending()) {
    value.Set("dialog", DialogValue(session, asking));
  }
  content::WebContents* contents = running.acted_on.get();
  AgentPage* page = contents ? AgentPage::FromWebContents(contents) : nullptr;
  if (page && page->navigating()) {
    value.Set("navigating", true);
  }
}

void LocalAgentService::FinishInterrupted(const std::string& session_id,
                                          uint64_t serial) {
  Session* session = Find(session_id);
  if (!session || !session->running || session->running->serial != serial) {
    return;
  }
  RunningCommand& running = *session->running;
  const std::string id = running.command.request_id;
  const std::string method = running.command.method;
  content::WebContents* asking = running.dialog_on.get();
  const AgentDialogs* dialogs =
      asking ? AgentDialogs::FromWebContents(asking) : nullptr;
  if (!running.closed && (!dialogs || !dialogs->pending())) {
    // Answered already: the command finishes by itself.
    return;
  }
  Spaces()->window_switcher()->SetAgentActing(session->window, false);
  // A fill that was interrupted may have stopped half way.
  running.cut_short = method == "page.element_fill";
  if (method == "page.snapshot" || method == "page.wait_for") {
    ResetRuntime(*session);
  } else if (content::WebContents* contents = running.acted_on.get()) {
    if (AgentPage* page = AgentPage::FromWebContents(contents)) {
      page->Cancel();
    }
    if (method == "page.element_click" || method == "page.element_press") {
      sign_in_.OnInput(contents);
    }
  }
  // Also login.fill and secret.fill, when the tab they were in closed itself.
  if (IsActionMethod(method) || method == "page.dialog" ||
      (running.closed && running.input_sent)) {
    base::DictValue value;
    if (running.closed) {
      value.Set("closed", true);
    }
    AddSetOff(*session, value);
    FinishRunning(*session, AppliedReceipt(id, std::move(value)));
    return;
  }
  if (running.closed) {
    FinishRunning(*session, FailedReceipt(id, "REF_STALE"));
    return;
  }
  base::DictValue receipt = BrowserRefusalReceipt(id, "dialog_open");
  base::DictValue* failure = receipt.FindDict("failure");
  failure->Set("dialog", DialogValue(*session, asking));
  if (running.input_sent) {
    failure->Set("inputSent", true);
  }
  FinishRunning(*session, std::move(receipt));
}

void LocalAgentService::RunDialogAnswer(Session& session,
                                        const DialogAnswer& answer) {
  const std::string session_id = session.id;
  const std::string id = session.running->command.request_id;
  content::WebContents* contents =
      FindPageContents(session, session.running->command.page_id);
  AgentDialogs* dialogs =
      contents ? AgentDialogs::FromWebContents(contents) : nullptr;
  if (!dialogs || !dialogs->pending() ||
      dialogs->pending()->id != answer.dialog_id) {
    FinishRunning(session, BrowserRefusalReceipt(id, "no_dialog"));
    return;
  }
  Spaces()->window_switcher()->SetAgentActing(session.window, true);
  session.running->acted_on = contents->GetWeakPtr();
  session.running->input_sent = true;
  session.running->url = contents->GetLastCommittedURL();
  session.running->site = SecretHideList::SiteOfPage(contents);
  // Not the page's text, which may repeat what was typed.
  const std::string& kind = dialogs->pending()->kind;
  session.running->did =
      kind == "alert"     ? u"closed a message from the page"
      : !answer.accept    ? u"answered Cancel to a question from the page"
      : kind == "confirm" ? u"answered OK to a question from the page"
                          : u"answered a question from the page";
  session.refusals.erase(session.running->command.page_id);
  const uint64_t serial = session.running->serial;
  std::u16string text;
  if (answer.text) {
    text = base::UTF8ToUTF16(*answer.text);
  }
  dialogs->Answer(answer.accept, answer.text ? &text : nullptr);
  // As after an action: what the page does with the answer.
  OnActionResult(session_id, serial, mojom::AgentActionResult::New());
}

content::JavaScriptDialogManager* LocalAgentService::DialogManagerFor(
    content::WebContents* contents) {
  if (AgentDialogs* dialogs = AgentDialogs::FromWebContents(contents);
      dialogs && dialogs->pending()) {
    return dialogs;
  }
  const Session* session = FindSessionOfTab(contents);
  if (!session || !session->AgentControlled()) {
    return nullptr;
  }
  AgentDialogs::CreateForWebContents(contents);
  return AgentDialogs::FromWebContents(contents);
}

LocalAgentService::Session* LocalAgentService::FindSessionOfTab(
    content::WebContents* contents) {
  const tabs::TabInterface* tab =
      tabs::TabInterface::MaybeGetFromContents(contents);
  if (!tab) {
    return nullptr;
  }
  for (const auto& [id, session] : sessions_) {
    if (tab->GetBrowserWindowInterface() == session->window) {
      return session.get();
    }
  }
  return nullptr;
}

content::WebContents* LocalAgentService::FindBlockingDialog(
    const Session& session,
    content::WebContents* contents) const {
  const AgentDialogs* own = AgentDialogs::FromWebContents(contents);
  if (own && own->pending()) {
    return contents;
  }
  for (content::WebContents* other : ContentsOf(session.window)) {
    const AgentDialogs* dialogs = AgentDialogs::FromWebContents(other);
    if (dialogs && dialogs->pending() &&
        dialogs->pending()->process_id == ProcessOf(contents)) {
      return other;
    }
  }
  return nullptr;
}

base::DictValue LocalAgentService::DialogValue(
    const Session& session,
    content::WebContents* contents) const {
  const AgentDialogs* dialogs = AgentDialogs::FromWebContents(contents);
  const AgentDialogs::Dialog* dialog = dialogs ? dialogs->pending() : nullptr;
  if (!dialog) {
    return base::DictValue();
  }
  // Hidden before the cut, so that no half of a secret is left at the end.
  base::DictValue text;
  text.Set("message",
           base::UTF16ToUTF8(CutDialogText(dialog->message, kDialogTextRead)));
  if (dialog->kind == "prompt") {
    text.Set("defaultValue", base::UTF16ToUTF8(CutDialogText(
                                 dialog->default_prompt, kDialogTextRead)));
  }
  HideSecrets(contents, session, text);
  // And what is listed for the site of the frame that asked.
  SecretHideList::Get().HideIn(
      session.shared_profile.BaseName().AsUTF8Unsafe(), dialog->site, text);
  base::DictValue value;
  value.Set("dialogId", dialog->id);
  value.Set("pageId", NativePageRuntime::PageIdFor(session.space_id, contents));
  value.Set("kind", dialog->kind);
  for (const auto [key, hidden] : text) {
    value.Set(key,
              base::UTF16ToUTF8(CutDialogText(
                  base::UTF8ToUTF16(hidden.GetString()), kDialogTextSent)));
  }
  return value;
}

void LocalAgentService::OnDialogOpened(content::WebContents* contents) {
  Session* session = FindSessionOfTab(contents);
  if (!session || !session->running) {
    return;
  }
  RunningCommand& running = *session->running;
  running.dialog_on = contents->GetWeakPtr();
  const std::string& method = running.command.method;
  // secret.ask only opens the browser's own card; a load answers as usual.
  if (!IsActionMethod(method) && method != "login.fill" &&
      method != "secret.fill" && method != "page.snapshot" &&
      method != "page.wait_for") {
    return;
  }
  content::WebContents* page =
      FindPageContents(*session, running.command.page_id);
  if (!page || FindBlockingDialog(*session, page) != contents) {
    return;
  }
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE,
      base::BindOnce(&LocalAgentService::FinishInterrupted, GetWeakPtr(),
                     session->id, running.serial),
      kActionSettle);
}

void LocalAgentService::OnDialogTimedOut(content::WebContents* contents) {
  if (Session* session = FindSessionOfTab(contents)) {
    session->refusals[NativePageRuntime::PageIdFor(
        session->space_id, contents)] = {"dialog_timeout", std::string()};
  }
}

void LocalAgentService::OnTabClosing(content::WebContents* contents,
                                     bool by_script) {
  Session* session = FindSessionOfTab(contents);
  if (!session || !session->AgentControlled()) {
    return;
  }
  RunningCommand* running = session->running.get();
  if (running && running->acted_on.get() == contents) {
    running->closed = true;
    const std::string& method = running->command.method;
    if (method == "page.element_click" || method == "page.element_press") {
      sign_in_.OnInput(contents);
    }
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE,
        base::BindOnce(&LocalAgentService::FinishInterrupted, GetWeakPtr(),
                       session->id, running->serial),
        kClosedSettle);
  }
  // A sign-in pop-up closes itself when it is done. A tab the agent, the
  // browser or the person closes says nothing about the password sent in it,
  // and the count of tries stays.
  if (by_script) {
    sign_in_.OnClosedItself(contents);
  } else {
    sign_in_.OnLeftByAgent(contents);
  }
  TabListInterface* tabs = TabsOf(session->window);
  if (tabs && tabs->GetTabCount() == 1) {
    // Closing the only tab would close the Space. Leave an untouched one.
    tabs::TabInterface* blank = tabs->OpenTab(
        GURL("about:blank"), tab_list::kNoTabIndex, /*foreground=*/true);
    if (blank && blank->GetContents()) {
      Know(*session, blank->GetContents());
      session->first_page =
          NativePageRuntime::PageIdFor(session->space_id, blank->GetContents());
    }
  }
}

void LocalAgentService::Record(const Session& session,
                               const GURL& url,
                               std::u16string what) {
  if (what.empty()) {
    return;
  }
  AgentActivity line;
  line.time = base::Time::Now();
  line.task = session.name;
  line.profile = ProfileName(session.shared_profile);
  if (url.SchemeIsHTTPOrHTTPS()) {
    line.site = url_formatter::FormatOriginForSecurityDisplay(
        url::Origin::Create(url),
        url_formatter::SchemeDisplay::OMIT_CRYPTOGRAPHIC);
  }
  line.what = std::move(what);
  AddActivity(std::move(line));
}

void LocalAgentService::AddActivity(AgentActivity line) {
  if (!activity_.empty() && activity_.back().task == line.task &&
      activity_.back().profile == line.profile &&
      activity_.back().site == line.site &&
      activity_.back().what == line.what) {
    activity_.back().time = line.time;
    ++activity_.back().count;
  } else {
    activity_.push_back(std::move(line));
    if (activity_.size() > kMaxActivity) {
      activity_.pop_front();
    }
  }
  activity_callbacks_.Notify();
}

void LocalAgentService::RecordIfSent(const Session& session,
                                     const RunningCommand& running,
                                     bool completed) {
  if (running.input_sent) {
    Record(session, running.url,
           completed || running.tried.empty() ? running.did : running.tried);
  }
}

void LocalAgentService::ClearActivity() {
  activity_.clear();
  activity_callbacks_.Notify();
}

base::CallbackListSubscription LocalAgentService::RegisterOnActivity(
    base::RepeatingClosure callback) {
  return activity_callbacks_.Add(std::move(callback));
}

void LocalAgentService::RunSecret(Session& session, SecretRequest request) {
  const std::string session_id = session.id;
  const std::string id = session.running->command.request_id;
  content::WebContents* contents =
      FindPageContents(session, session.running->command.page_id);
  if (!contents) {
    FinishRunning(session, FailedReceipt(id, "REF_STALE"));
    return;
  }
  const GURL url = contents->GetLastCommittedURL();
  if (cloud_tabs::CloudTabHelper::RunsOnOwnComputer(contents)) {
    FinishRunning(session, BrowserRefusalReceipt(id, "on_another_computer"));
    return;
  }
  if (IsOutOfReachUrl(url)) {
    FinishRunning(session, BrowserRefusalReceipt(id, "not_for_agents"));
    return;
  }
  if (!IsAllowedAgentUrl(url)) {
    FinishRunning(session, FailedReceipt(id, "INVALID_ARGUMENT"));
    return;
  }
  AgentPage* page = AgentPage::Attach(
      contents, session.shared_profile.BaseName().AsUTF8Unsafe());
  bool stale = !page->IsOfThisDocument(request.document_generation);
  for (SecretField& field : request.fields) {
    std::string token;
    stale |= !ParseElementRef(field.ref, &token, &field.node) ||
             !page->FrameOfDocument(token) ||
             (!request.document_token.empty() &&
              request.document_token != token);
    request.document_token = token;
  }
  if (stale) {
    FinishRunning(session, FailedReceipt(id, "REF_STALE"));
    return;
  }
  page->SetHeld(true);
  Spaces()->window_switcher()->SetAgentActing(session.window, true);
  session.running->acted_on = contents->GetWeakPtr();
  session.running->url = url;
  session.running->site = SecretHideList::SiteOfPage(contents);
  session.refusals.erase(session.running->command.page_id);
  const uint64_t serial = session.running->serial;

  AgentSignIn::Context context;
  context.session_id = session_id;
  context.program = session.program;
  context.space_id = session.space_id;
  if (const Session::Task* task = session.CurrentTask()) {
    context.task_id = task->id;
  }
  context.task_name = session.name;
  context.client_name = session.client_name;
  context.shared_profile = session.shared_profile;
  if (!session.shared_profile.empty()) {
    context.profile_name = ProfileName(session.shared_profile);
  }
  context.contents = contents->GetWeakPtr();
  context.still_running =
      base::BindRepeating(&LocalAgentService::IsStillRunning,
                          base::Unretained(this), session_id, serial);
  context.will_input = base::BindRepeating(&LocalAgentService::WillSendSecret,
                                           GetWeakPtr(), session_id, serial);
  auto done = base::BindOnce(&LocalAgentService::OnSecretDone, GetWeakPtr(),
                             session_id, serial);
  const std::string method = session.running->command.method;
  if (method != "secret.ask") {
    // What the list says if the command does not get to its answer.
    const bool password =
        std::ranges::any_of(request.fields, [](const SecretField& field) {
          return field.kind == mojom::AgentSecretKind::kPassword;
        });
    const bool code =
        std::ranges::any_of(request.fields, [](const SecretField& field) {
          return field.kind == mojom::AgentSecretKind::kCode;
        });
    session.running->did = password ? u"tried to fill in a password"
                           : code   ? u"tried to fill in a code"
                                    : u"tried to fill in a user name";
  }
  // The site refused it: the bar no longer says anything about it.
  if (method == "secret.ask" && request.refused &&
      !session.account_note.empty()) {
    session.account_note.clear();
    Changed(session);
  }
  if (method == "login.fill") {
    sign_in_.SignIn(std::move(context), std::move(request), std::move(done));
  } else if (method == "secret.ask") {
    sign_in_.Ask(std::move(context), std::move(request), std::move(done));
  } else {
    sign_in_.Fill(std::move(context), std::move(request), std::move(done));
  }
}

bool LocalAgentService::IsStillRunning(const std::string& session_id,
                                       uint64_t serial) const {
  const auto found = sessions_.find(session_id);
  if (found == sessions_.end()) {
    return false;
  }
  const Session& session = *found->second;
  return session.running && session.running->serial == serial &&
         session.phase == Phase::kAgent &&
         (session.shared_profile.empty() ||
          IsAvailable(session.shared_profile));
}

void LocalAgentService::WillSendSecret(const std::string& session_id,
                                       uint64_t serial) {
  Session* session = Find(session_id);
  if (session && session->running && session->running->serial == serial) {
    session->running->input_sent = true;
  }
}

void LocalAgentService::OnSecretDone(const std::string& session_id,
                                     uint64_t serial,
                                     AgentSignIn::Outcome outcome) {
  // As after an action: a moment for a form that sends itself.
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE,
      base::BindOnce(&LocalAgentService::FinishSecret, GetWeakPtr(),
                     session_id, serial, std::move(outcome)),
      outcome.input_sent ? kActionSettle : base::TimeDelta());
}

void LocalAgentService::FinishSecret(const std::string& session_id,
                                     uint64_t serial,
                                     AgentSignIn::Outcome outcome) {
  Session* session = Find(session_id);
  if (!session || !session->running || session->running->serial != serial) {
    return;
  }
  const std::string id = session->running->command.request_id;
  content::WebContents* contents = session->running->acted_on.get();
  Spaces()->window_switcher()->SetAgentActing(session->window, false);
  if (session->running->closed) {
    FinishInterrupted(session_id, serial);
    return;
  }
  const std::string method = session->running->command.method;
  // After a sign-in the bar says as whom, where.
  if (const base::ListValue* filled = outcome.result.FindList("fields");
      filled && contents && std::ranges::contains(*filled, base::Value("password"))) {
    session->account_note = base::StrCat(
        {u"filled in the password for \u2068",
         url_formatter::FormatOriginForSecurityDisplay(
             contents->GetPrimaryMainFrame()->GetLastCommittedOrigin(),
             url_formatter::SchemeDisplay::OMIT_CRYPTOGRAPHIC),
         u"\u2069"});
    if (const std::string* username = outcome.result.FindString("username")) {
      base::StrAppend(&session->account_note,
                      {u" as ", agent_control::SanitizeDisplayText(*username, 80)});
    }
    Changed(*session);
  }
  if (!outcome.failure.empty()) {
    // The frame went away after the page had the value: it may have worked.
    if (outcome.input_sent && outcome.failure == "gone") {
      FinishRunning(*session, FailedReceipt(id, "OUTCOME_UNKNOWN"));
      return;
    }
    base::DictValue receipt = BrowserRefusalReceipt(id, outcome.failure);
    if (outcome.input_sent) {
      receipt.FindDict("failure")->Set("inputSent", true);
    }
    FinishRunning(*session, std::move(receipt));
    return;
  }
  const base::ListValue* filled = outcome.result.FindList("fields");
  const std::string* status = outcome.result.FindString("status");
  const bool password =
      filled && std::ranges::contains(*filled, base::Value("password"));
  const bool code =
      filled && std::ranges::contains(*filled, base::Value("code"));
  std::u16string did;
  if (status && *status == "waiting") {
    const std::string* kind =
        session->running->command.params.FindString("kind");
    did = kind && *kind == "code" ? u"asked you for a code"
                                  : u"asked you for a password";
  } else if (method == "login.fill" && password) {
    const std::string* username = outcome.result.FindString("username");
    const std::string* saved_for = outcome.result.FindString("savedFor");
    // Filled, as the bar says: a fill does not show that it signed in.
    did = u"filled in the password";
    if (username) {
      base::StrAppend(&did,
                      {u" for ", QuotedForActivity(
                                     agent_control::SanitizeDisplayText(
                                         *username, 80))});
    }
    if (saved_for) {
      base::StrAppend(&did,
                      {u" (saved for ", base::UTF8ToUTF16(*saved_for), u")"});
    }
  } else if (status &&
             (*status == "choose_account" || *status == "no_saved_login")) {
    // Told of the accounts, or that there is none.
    did = u"looked for saved logins";
  } else if (password) {
    did = u"filled in a password";
  } else if (code) {
    did = u"filled in a code";
  } else if (filled) {
    did = u"filled in a user name";
  }
  if (outcome.input_sent) {
    if (!session->client_name.empty()) {
      base::StrAppend(&did, {u" · Client ", QuotedForActivity(session->client_name)});
    }
    session->running->did = std::move(did);
  } else {
    // Nothing reached the page, but the person should know of it.
    Record(*session, session->running->url, std::move(did));
  }
  if (outcome.input_sent) {
    AddSetOff(*session, outcome.result);
  }
  FinishRunning(*session, AppliedReceipt(id, std::move(outcome.result)));
}

void LocalAgentService::HandleSecretStatus(Session& session,
                                           int connection_id,
                                           const Command& command) {
  const std::string& id = command.request_id;
  auto answer = [&](base::DictValue receipt) {
    Respond(connection_id, 200, ToJson(receipt));
  };
  const std::optional<SecretStatusRequest> request = ParseSecretStatus(command);
  const double left =
      command.deadline_ms -
      base::Time::Now().InMillisecondsFSinceUnixEpoch();
  if (left <= 0) {
    answer(FailedReceipt(id, "DEADLINE_EXCEEDED"));
    return;
  }
  if (!request || command.expected_runtime_generation != 1 ||
      left > kMaxCommandDuration.InMillisecondsF()) {
    answer(FailedReceipt(id, "INVALID_ARGUMENT"));
    return;
  }
  if (session.held_asks.size() >= kMaxQueuedCommands) {
    RespondError(connection_id, 429, "TOO_MANY",
                 "Too many commands are waiting.");
    return;
  }
  if (request->withdraw) {
    sign_in_.Withdraw(session.program, request->ask_id);
  }
  Session::HeldAsk held;
  held.connection_id = connection_id;
  held.request_id = id;
  held.ask_id = request->ask_id;
  held.timer = std::make_unique<base::OneShotTimer>();
  // With no wait, answered on the next turn.
  held.timer->Start(
      FROM_HERE, std::min(request->wait, base::Milliseconds(left)),
      base::BindOnce(&LocalAgentService::AnswerHeldAsk, GetWeakPtr(),
                     session.id, connection_id));
  session.held_asks.push_back(std::move(held));
  // At once when there is already something to say.
  OnAsksChanged();
}

void LocalAgentService::AnswerHeldAsk(const std::string& session_id,
                                      int connection_id) {
  Session* session = Find(session_id);
  if (!session) {
    return;
  }
  const auto it = std::ranges::find(session->held_asks, connection_id,
                                    &Session::HeldAsk::connection_id);
  if (it == session->held_asks.end()) {
    return;
  }
  const std::optional<AgentSignIn::Outcome> outcome =
      sign_in_.Status(session->program, it->ask_id);
  base::DictValue receipt =
      !outcome ? BrowserRefusalReceipt(it->request_id, "secret_gone")
      : !outcome->failure.empty()
          ? BrowserRefusalReceipt(it->request_id, outcome->failure)
          : AppliedReceipt(it->request_id, outcome->result.Clone());
  session->held_asks.erase(it);
  Respond(connection_id, 200, ToJson(receipt));
}

void LocalAgentService::OnAsksChanged() {
  std::vector<std::pair<std::string, int>> ready;
  for (const auto& [session_id, session] : sessions_) {
    for (const Session::HeldAsk& held : session->held_asks) {
      const std::optional<AgentSignIn::Outcome> outcome =
          sign_in_.Status(session->program, held.ask_id);
      const std::string* status =
          outcome ? outcome->result.FindString("status") : nullptr;
      if (!status || *status != "waiting") {
        ready.emplace_back(session_id, held.connection_id);
      }
    }
  }
  for (const auto& [session_id, connection_id] : ready) {
    AnswerHeldAsk(session_id, connection_id);
  }
}

void LocalAgentService::OnAgentRefused(content::WebContents* contents,
                                       std::string_view reason,
                                       bool main_navigation,
                                       const GURL& address) {
  const tabs::TabInterface* tab =
      tabs::TabInterface::MaybeGetFromContents(contents);
  const std::string url =
      IsAllowedAgentUrl(address) && address.SchemeIsHTTPOrHTTPS()
          ? address.spec()
          : std::string();
  // A tab not yet in its window: the first load of a new one.
  bool early = !tab;
  for (const auto& [id, session] : sessions_) {
    if (!tab || tab->GetBrowserWindowInterface() != session->window) {
      continue;
    }
    const std::string page_id =
        NativePageRuntime::PageIdFor(session->space_id, contents);
    RunningCommand* running = session->running.get();
    // Only what the tab the command is about did is the command's doing.
    if (running && running->acted_on.get() == contents) {
      running->refused = reason;
      running->refused_url = url;
    } else if (running && running->command.method == "page.goto" &&
               running->command.page_id == page_id && main_navigation) {
      running->refused = reason;
    } else if (!session->known_pages.contains(page_id)) {
      early = true;
    } else if (main_navigation || reason != "http_sign_in") {
      // A page's own subresource asking for a password is not worth saying.
      session->refusals[page_id] = {std::string(reason), url};
    }
  }
  if (early && (main_navigation || reason != "http_sign_in")) {
    EarlyRefusal::CreateForWebContents(contents);
    EarlyRefusal* refusal = EarlyRefusal::FromWebContents(contents);
    refusal->reason = reason;
    refusal->url = url;
  }
}

void LocalAgentService::DescribePage(Session& session,
                                     const std::string& page_id,
                                     content::WebContents* contents,
                                     base::DictValue& page) {
  AgentPage* agent = AgentPage::FromWebContents(contents);
  // What is shown is the page before the one on its way.
  if (session.LoadPending(page_id) || (agent && agent->navigating())) {
    page.Set("loading", true);
  }
  if (const auto opener = session.openers.find(page_id);
      opener != session.openers.end()) {
    page.Set("openerPageId", opener->second);
  }
  const AgentDialogs* dialogs = AgentDialogs::FromWebContents(contents);
  if (dialogs && dialogs->pending()) {
    page.Set("dialog", DialogValue(session, contents));
  }
  const auto it = session.refusals.find(page_id);
  if (it == session.refusals.end()) {
    return;
  }
  page.Set("refused", it->second.first);
  if (!it->second.second.empty()) {
    page.Set("refusedUrl", it->second.second);
  }
  session.refusals.erase(it);
}

void LocalAgentService::ReleaseTabs(Session& session, bool stop_loads) {
  if (!session.window) {
    return;
  }
  for (content::WebContents* contents : ContentsOf(session.window)) {
    AgentPage* page = AgentPage::FromWebContents(contents);
    if (!page) {
      continue;
    }
    // A page that waits for an answer goes on with "no".
    if (AgentDialogs* dialogs = AgentDialogs::FromWebContents(contents)) {
      page->Cancel();
      dialogs->Cancel();
    }
    if (page->held()) {
      page->Cancel();
      page->SetHeld(false);
      // What a click started loading is the agent's doing too.
      if (stop_loads && session.phase != Phase::kPerson &&
          contents->IsLoading()) {
        contents->Stop();
      }
    }
  }
  Spaces()->window_switcher()->SetAgentActing(session.window, false);
}

void LocalAgentService::HideSecrets(const content::WebContents* contents,
                                    const Session& session,
                                    base::DictValue& value) const {
  if (contents) {
    SecretHideList::Get().HideIn(
        session.shared_profile.BaseName().AsUTF8Unsafe(),
        SecretHideList::SiteOfPage(
            const_cast<content::WebContents*>(contents)),
        value);
  }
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
  // Only tabs of the agent's own window, whatever else the profile has open,
  // and there not one the person moved in since the last Hand back.
  if (!session.known_pages.contains(page_id)) {
    return nullptr;
  }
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
  if (!session.known_pages.contains(page_id)) {
    return false;
  }
  // A page that waits for an answer has to be listed to get one, also where
  // nothing of it is read, such as a blob: pop-up.
  if (const AgentDialogs* dialogs = AgentDialogs::FromWebContents(contents);
      dialogs && dialogs->pending()) {
    return true;
  }
  const GURL url = contents->GetLastCommittedURL();
  if (page_id == session.first_page &&
      (!IsAllowedAgentUrl(url) || url.spec() == "about:blank")) {
    return false;  // The untouched first tab.
  }
  // A tab the agent opened is its page from the start, whatever the tab still
  // shows from before.
  const AgentLoad* load = session.FindLoad(page_id);
  // So is one a page opened, before anything has arrived there.
  return IsAllowedAgentUrl(url) || (load && !load->committed()) ||
         (url.is_empty() && session.openers.contains(page_id));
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
    DescribePage(session, *page_id, contents, item);
    if (!IsAllowedAgentUrl(contents->GetLastCommittedURL())) {
      item.Set("url", "about:blank");
      item.Set("title", "");
    }
    HideSecrets(contents, session, item);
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
  Know(session, contents);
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
  Record(session, url, u"opened a page");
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
      Know(session, blank->GetContents());
      session.first_page =
          NativePageRuntime::PageIdFor(session.space_id, blank->GetContents());
    }
  }
  session.loads.erase(command.page_id);
  // Closing the tab is not the page saying that a sign-in worked.
  sign_in_.OnLeftByAgent(contents);
  Record(session, contents->GetLastCommittedURL(), u"closed a tab");
  // Closing asks the page first, which one that waits cannot answer.
  if (AgentDialogs* dialogs = AgentDialogs::FromWebContents(contents)) {
    dialogs->Cancel();
  }
  Reply(session, id, AppliedReceipt(id, base::DictValue()));
  tabs->CloseTab(handle);
}

}  // namespace cloud_chrome::local_agent
