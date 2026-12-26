// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_helper.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/uuid.h"
#include "build/build_config.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/lifetime/browser_shutdown.h"
#include "chrome/browser/cloud_chrome/cloud_browsing.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_sessions.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_service.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_service_factory.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_targets.h"
#include "chrome/browser/cloud_chrome/machines/machine_wire.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/common/webui_url_constants.h"
#include "components/performance_manager/public/graph/page_node.h"
#include "components/performance_manager/public/performance_manager.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/reload_type.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "mojo/public/cpp/base/big_buffer.h"
#include "net/base/ip_address.h"
#include "net/base/url_util.h"
#include "ui/base/clipboard/scoped_clipboard_writer.h"
#include "ui/base/page_transition_types.h"
#include "ui/gfx/geometry/rect.h"
#include "url/origin.h"

namespace cloud_chrome::cloud_tabs {
namespace {

using cloud_tab::mojom::CardKind;
using cloud_tab::mojom::InputAction;
using cloud_tab::mojom::InputType;
using cloud_tab::mojom::MouseButton;

constexpr char kPausedText[] = "Paused. Click to continue";
#if BUILDFLAG(IS_MAC)
constexpr char kNoDownloads[] =
    "Downloads are not available in cloud tabs yet. Bring the tab back to this "
    "Mac.";
constexpr char kNoDownloadsThere[] =
    "A file a page downloads on $1 is not saved there. Bring the tab back to "
    "this Mac to download it.";
#else
constexpr char kNoDownloads[] =
    "Downloads are not available in cloud tabs yet. Bring the tab back to this "
    "computer.";
constexpr char kNoDownloadsThere[] =
    "A file a page downloads on $1 is not saved there. Bring the tab back to "
    "this computer to download it.";
#endif
constexpr base::TimeDelta kNoticeTime = base::Seconds(8);
// The longest text the worker takes in one event.
constexpr size_t kMaxText = 4096;
constexpr base::TimeDelta kKeepAlive = base::Seconds(1);
// A new tab is opened only this soon after the person's own input.
constexpr base::TimeDelta kOpenAfterInput = base::Seconds(2);
// How many tabs one click or key may open.
constexpr int kMaxOpens = 3;
// Of the pages one state reports as opened, only this many are looked at. The
// computer that runs them holds a few at most.
constexpr size_t kMaxOpened = 32;
// The longest ID of an opened page that is taken.
constexpr size_t kMaxId = 128;
// What a computer may say about a page: the longest address and title, and the
// most history entries in one state. A worker sends 50 at most.
constexpr size_t kMaxAddress = 16 * 1024;
constexpr size_t kMaxTitle = 4096;
constexpr size_t kMaxEntries = 100;
// The longest ID and kind of a dialog a page shows.
constexpr size_t kMaxDialogKind = 32;
// A page on an own computer moves the tab to a new history entry, or to another
// one it has, only after the person did something: the next time however late it
// comes, and a few more soon after. Each is a visit in the browser's history.
constexpr int kEntriesPerAction = 10;
constexpr base::TimeDelta kEntriesAfterAction = base::Seconds(15);
// The shortest time between two state requests to an own computer.
constexpr base::TimeDelta kMinStateGap = base::Milliseconds(100);
constexpr size_t kMaxClipboard = 64 * 1024;

constexpr char kCommands[] = "/product/commands";
constexpr char kViewerCommands[] = "/viewer/command";
constexpr char kViewerSession[] = "/viewer/session";
constexpr int kViewerProtocol = 2;
// Blanks the picture; the worker numbers documents from 0.
constexpr int kNoDocument = -1;
constexpr base::TimeDelta kOpenBudget = base::Seconds(15);
constexpr base::TimeDelta kStateWait = base::Seconds(20);
constexpr base::TimeDelta kHoldLimit = base::Seconds(5);
// A state that came back at once with nothing new is not asked again at once.
constexpr base::TimeDelta kMinPollInterval = base::Milliseconds(200);
// Between state requests that an own computer does not hold open.
constexpr base::TimeDelta kShortPoll = base::Seconds(1);
constexpr char kRemovedText[] =
    "That computer was removed from this browser.";
constexpr char kBringBackNote[] =
    "This address only works on that computer. Opening the tab here shows an "
    "earlier page or a new tab instead.";

// Whether `url` is the same place from another computer.
bool MeansTheSameElsewhere(const GURL& url) {
  // The test cloud runs on this computer and so do the test sites.
  if (base::CommandLine::ForCurrentProcess()->HasSwitch(
          "cloudchromium-launcher-origin-for-testing")) {
    return true;
  }
  net::IPAddress address;
  const bool literal = address.AssignFromIPLiteral(url.HostNoBracketsPiece());
  return !net::IsLocalhost(url) &&
         !base::EndsWith(url.host(), ".local",
                         base::CompareCase::INSENSITIVE_ASCII) &&
         !base::EndsWith(url.host(), ".local.",
                         base::CompareCase::INSENSITIVE_ASCII) &&
         (!literal || address.IsPubliclyRoutable());
}

// `url` if it is of a length that is taken, else nothing.
GURL ReadAddress(const std::string& url) {
  return url.size() <= kMaxAddress ? GURL(url) : GURL();
}

// Empty, so that the state is not used, when there are more entries than a
// worker sends.
std::vector<CloudEntry> ReadHistory(const base::DictValue& history) {
  std::vector<CloudEntry> result;
  if (const base::ListValue* entries = history.FindList("entries");
      entries && entries->size() <= kMaxEntries) {
    for (const base::Value& value : *entries) {
      const base::DictValue* entry = value.GetIfDict();
      const std::string* url = entry ? entry->FindString("url") : nullptr;
      const std::string* title = entry ? entry->FindString("title") : nullptr;
      // Every entry keeps its position, readable or not.
      result.push_back({entry ? entry->FindInt("id").value_or(0) : 0,
                        url ? ReadAddress(*url) : GURL(),
                        base::UTF8ToUTF16(base::TruncateUTF8ToByteSize(
                            title ? *title : std::string_view(), kMaxTitle))});
    }
  }
  return result;
}

const base::DictValue* Result(const CloudSession::Reply& reply) {
  return reply.applied() ? reply.body.FindDict("result") : nullptr;
}

// The history entry the worker's state is at, when its address may be shown.
// The worker reads the history and the document one after the other, so during
// a navigation they can be of two sites; `ready` is then false.
struct CurrentEntry {
  bool ready = false;
  std::vector<CloudEntry> entries;
  int index = -1;
};

CurrentEntry ReadCurrentEntry(const base::DictValue& state) {
  CurrentEntry result;
  const base::DictValue* history = state.FindDict("history");
  const std::string* url = state.FindString("url");
  if (!history || !url) {
    return result;
  }
  result.entries = ReadHistory(*history);
  result.index = history->FindInt("index").value_or(-1);
  if (result.index < 0 ||
      static_cast<size_t>(result.index) >= result.entries.size()) {
    return result;
  }
  const GURL& entry = result.entries[result.index].url;
  const GURL document = ReadAddress(*url);
  // An error page stands for the entry's address. Anything else that is not a
  // website, such as about:blank, has to be the entry itself.
  result.ready =
      document.SchemeIsHTTPOrHTTPS()
          ? url::IsSameOriginWith(document, entry)
          : !entry.SchemeIsHTTPOrHTTPS() || url->starts_with("chrome-error:");
  return result;
}

// For a page no tab refers to any more.
void CloseCloudPage(const std::string& machine_id,
                    base::WeakPtr<Profile> profile,
                    const std::string& page_id) {
  if (CloudSession* session =
          CloudSessions::Get(machine_id, profile.get())) {
    session->ClosePage(page_id);
  }
}

std::string FailureText(const CloudSession::Reply& reply,
                        const std::string& fallback) {
  return reply.session_error.empty() ? fallback : reply.session_error;
}

const char* ButtonName(MouseButton button) {
  switch (button) {
    case MouseButton::kNone:
      return "none";
    case MouseButton::kLeft:
      return "left";
    case MouseButton::kRight:
      return "right";
    case MouseButton::kMiddle:
      return "middle";
    case MouseButton::kBack:
      return "back";
    case MouseButton::kForward:
      return "forward";
  }
}

// An event as the worker reads it.
base::DictValue ToEvent(const cloud_tab::mojom::InputEvent& event) {
  base::DictValue result;
  const int modifiers = event.modifiers & 15;
  const auto fraction = [](double value) {
    return std::isfinite(value) ? std::clamp(value, 0.0, 0.999999) : 0.0;
  };
  const auto delta = [](double value) {
    return std::isfinite(value) ? std::clamp(value, -10000.0, 10000.0) : 0.0;
  };
  const auto action = [&] {
    return event.action == InputAction::kDown ? "down"
           : event.action == InputAction::kUp ? "up"
                                              : "move";
  };
  switch (event.type) {
    case InputType::kMouse: {
      if (event.action != InputAction::kMove &&
          event.button == MouseButton::kNone) {
        break;
      }
      result.Set("type", "mouse");
      result.Set("action", action());
      result.Set("x", fraction(event.x));
      result.Set("y", fraction(event.y));
      result.Set("button", ButtonName(event.button));
      result.Set("buttons", event.buttons & 31);
      result.Set("clickCount", std::clamp(event.click_count, 0, 3));
      result.Set("modifiers", modifiers);
      break;
    }
    case InputType::kWheel:
      result.Set("type", "wheel");
      result.Set("x", fraction(event.x));
      result.Set("y", fraction(event.y));
      result.Set("deltaX", delta(event.delta_x));
      result.Set("deltaY", delta(event.delta_y));
      result.Set("modifiers", modifiers);
      break;
    case InputType::kKey: {
      if (event.action == InputAction::kMove || event.key.size() > 32 ||
          event.code.size() > 32 || event.text.size() > 16) {
        break;
      }
      result.Set("type", "key");
      result.Set("action", action());
      result.Set("key", event.key);
      result.Set("code", event.code);
      result.Set("windowsVirtualKeyCode", std::clamp(event.key_code, 0, 255));
      result.Set("location", std::clamp(event.location, 0, 3));
      result.Set("modifiers", modifiers);
      if (!event.text.empty()) {
        result.Set("text", event.text);
      }
      base::ListValue commands;
      for (const std::string& command : event.commands) {
        // The one editing command the drawing page asks for.
        if (command == "selectAll" && commands.empty()) {
          commands.Append(command);
        }
      }
      if (!commands.empty()) {
        result.Set("commands", std::move(commands));
      }
      break;
    }
    case InputType::kText:
      if (!event.text.empty() && event.text.size() <= kMaxText) {
        result.Set("type", "text");
        result.Set("text", event.text);
      }
      break;
    case InputType::kRelease:
      result.Set("type", "release");
      break;
  }
  return result;
}

base::DictValue DeleteKey(const char* action) {
  return base::DictValue()
      .Set("type", "key")
      .Set("action", action)
      .Set("key", "Delete")
      .Set("code", "Delete")
      .Set("windowsVirtualKeyCode", 46);
}

}  // namespace

// static
CloudTabHelper::Timing& CloudTabHelper::timing() {
  static Timing timing;
  return timing;
}

CloudTabHelper::CloudTabHelper(content::WebContents* contents)
    : content::WebContentsObserver(contents),
      content::WebContentsUserData<CloudTabHelper>(*contents),
      profile_(Profile::FromBrowserContext(contents->GetBrowserContext())) {
  if (machines::MachineRegistry* registry = machines::MachineRegistry::Get()) {
    registry_.Observe(registry);
  }
}

CloudTabHelper::~CloudTabHelper() {
  // Quitting closes nothing: the tabs come back with the next start.
  if (browser_shutdown::HasShutdownStarted() ||
      browser_shutdown::IsTryingToQuit()) {
    return;
  }
  if (showing_cloud() || state_ == State::kCloud) {
    Release();
  } else {
    ClosePage();
  }
}

// static
bool CloudTabHelper::CanMove(Profile* profile,
                             const GURL& url,
                             const std::string& machine_id) {
  return IsMachineAllowed(profile, machine_id) &&
         CloudTabHistory::CanShow(url) && MeansTheSameElsewhere(url);
}

// static
bool CloudTabHelper::CanOpen(Profile* profile,
                             const GURL& url,
                             const std::string& machine_id) {
  if (machine_id == kHostedMachineId) {
    return CanMove(profile, url, machine_id);
  }
  return IsMachineAllowed(profile, machine_id) &&
         CloudTabHistory::CanShow(url);
}

// static
bool CloudTabHelper::RunsOnOwnComputer(content::WebContents* contents) {
  // The entry says it too, also before a restored tab's page has connected.
  content::NavigationEntry* committed =
      contents->GetController().GetLastCommittedEntry();
  if (committed) {
    const GURL& url = committed->GetURL();
    if (url.SchemeIs("chrome-untrusted") && url.host() == kCloudTabHost &&
        url.has_query()) {
      return true;
    }
  }
  CloudTabHelper* helper = FromWebContents(contents);
  return helper && helper->OnOwnComputer() &&
         (helper->moving() || helper->state_ == State::kAsking);
}

bool CloudTabHelper::CanMoveHere(const GURL& url) const {
  return CanMove(profile_, url, machine_id_);
}

bool CloudTabHelper::CanOpenHere(const GURL& url) const {
  return CanOpen(profile_, url, machine_id_);
}

bool CloudTabHelper::OnOwnComputer() const {
  return machine_id_ != kHostedMachineId;
}

bool CloudTabHelper::ComputerRemoved() const {
  machines::MachineRegistry* registry = machines::MachineRegistry::Get();
  return OnOwnComputer() && (!registry || !registry->Find(machine_id_));
}

std::string CloudTabHelper::Text(std::string_view hosted,
                                 std::string_view own) const {
  if (!OnOwnComputer()) {
    return std::string(hosted);
  }
  if (ComputerRemoved()) {
    return kRemovedText;
  }
  return base::ReplaceStringPlaceholders(own, {MachineName(machine_id_)},
                                         nullptr);
}

std::string CloudTabHelper::AccessibleSuffix() const {
  if (!OnOwnComputer()) {
    return " - in the cloud";
  }
  return ComputerRemoved()
             ? " - on a removed computer"
             : base::StrCat({" - on ", MachineName(machine_id_)});
}

void CloudTabHelper::set_machine_id(const std::string& id) {
  if (id == machine_id_) {
    return;
  }
  // The earlier page is on the computer it was moved to, not on this one.
  if (CloudTabService* service = Service();
      service && !cloud_tab_id_.empty()) {
    service->Forget(cloud_tab_id_);
  }
  DeleteCloudEntries();
  ClosePage();
  cloud_tab_id_.clear();
  pending_url_ = GURL();
  machine_id_ = id;
}

void CloudTabHelper::OnMachineRegistryDestroyed() {
  registry_.Reset();
}

void CloudTabHelper::OnMachinePaired(const std::string& id) {
  if (id != machine_id_ || !showing_cloud() || !lost_) {
    return;
  }
  // Also a card that said the computer was removed: the tab can go on now.
  ShowCard(CardKind::kLost,
           WithBringBackNote(Text("", "$1 was paired again.")));
  Changed();
}

void CloudTabHelper::OnMachineRemoved(const std::string& id) {
  if (id != machine_id_) {
    return;
  }
  pending_url_ = GURL();
  if (moving() || state_ == State::kAsking) {
    // Not kFailed: there is nothing to try again.
    ++attempt_;
    timer_.Stop();
    page_id_.clear();
    state_ = State::kLocal;
    Changed();
    if (move_callback_) {
      std::move(move_callback_).Run(kRemovedText);
    }
    return;
  }
  if (state_ == State::kFailed) {
    state_ = State::kLocal;
    Changed();
    return;
  }
  // There is nothing left to ask about its pages.
  page_id_.clear();
  if (showing_cloud()) {
    state_ = State::kCloud;
    paused_ = false;
    Lose(kRemovedText);
  }
}

void CloudTabHelper::OnMachinesChanged() {
  // Its name may be another.
  if (OnOwnComputer()) {
    Changed();
  }
}

bool CloudTabHelper::HasTypedText() const {
  base::WeakPtr<performance_manager::PageNode> page =
      performance_manager::PerformanceManager::GetPrimaryPageNodeForWebContents(
          web_contents());
  return page && page->HadUserEdits();
}

void CloudTabHelper::Move(MoveCallback callback) {
  const GURL url = web_contents()->GetLastCommittedURL();
  // A tab that went back past an earlier move can be moved again.
  if (showing_ || moving() || state_ == State::kAsking) {
    std::move(callback).Run(
        Text("This tab is already moving or in the cloud.",
             "This tab is already moving or on another computer."));
    return;
  }
  if (!Session()) {
    std::move(callback).Run(
        Text("Cloud browsing is not available.", "$1 cannot be used here."));
    return;
  }
  // An earlier move's page: the new ID makes it unreachable from this tab.
  if (CloudTabService* service = Service();
      service && !cloud_tab_id_.empty()) {
    service->Forget(cloud_tab_id_);
  }
  DeleteCloudEntries();  // Forward must not lead to that closed page.
  ClosePage();
  ++attempt_;
  error_.clear();
  move_callback_ = std::move(callback);
  moving_url_ = url;
  history_ = CloudTabHistory();
  expected_ = 0;
  hold_until_ = base::TimeTicks();
  document_generation_ = kNoDocument;
  revision_ = 0;
  poll_failures_ = 0;
  paused_ = lost_ = connecting_ = bringing_back_ = child_ = false;
  downloads_ = -1;
  notice_.clear();
  continue_on_bind_ = confirmed_ = false;
  stream_wanted_ = false;
  card_kind_ = CardKind::kNone;
  card_.clear();
  dialog_.clear();
  seen_opens_.clear();
  open_acks_.clear();
  DropInput();
  input_seq_ = 0;
  cloud_tab_id_ = base::Uuid::GenerateRandomV4().AsLowercaseString();
  if (CloudTabService* service = Service()) {
    // Lets an account or setting change also end a move under way.
    service->Claim(cloud_tab_id_, this);
  }
  if (HasTypedText()) {
    state_ = State::kAsking;
    Changed();
    return;
  }
  Start();
}

void CloudTabHelper::Start() {
  state_ = State::kStarting;
  Changed();
  CloudSession* session = Session();
  if (!session) {
    FailMove(
        Text("Cloud browsing is not available.", "$1 cannot be used here."));
    return;
  }
  session->EnsureReady(base::BindOnce(&CloudTabHelper::OnReady,
                                      weak_factory_.GetWeakPtr(), attempt_));
}

void CloudTabHelper::ConfirmMove() {
  if (state_ != State::kAsking) {
    return;
  }
  confirmed_ = true;
  if (page_id_.empty()) {
    Start();
    return;
  }
  // Asked just before the swap.
  state_ = State::kOpening;
  opening_deadline_ = base::TimeTicks::Now() + kOpenBudget;
  Changed();
  AwaitDocument();
}

void CloudTabHelper::CancelMove() {
  if (state_ != State::kAsking && state_ != State::kStarting &&
      state_ != State::kOpening) {
    return;
  }
  ++attempt_;
  timer_.Stop();
  ClosePage();
  state_ = State::kLocal;
  Changed();
  if (move_callback_) {
    std::move(move_callback_).Run("The move was cancelled.");
  }
}

void CloudTabHelper::FailMove(const std::string& error) {
  ++attempt_;
  timer_.Stop();
  ClosePage();
  state_ = State::kFailed;
  error_ = error;
  Changed();
  if (move_callback_) {
    std::move(move_callback_).Run(error);
  }
}

void CloudTabHelper::ClosePage() {
  if (page_id_.empty()) {
    return;
  }
  CloseCloudPage(machine_id_, profile_->GetWeakPtr(),
                 std::exchange(page_id_, std::string()));
}

CloudTabService* CloudTabHelper::Service() const {
  return CloudTabServiceFactory::GetForProfileIfExists(profile_);
}

void CloudTabHelper::Remember() {
  CloudTabService* service = Service();
  CloudSession* session = Session();
  const CloudEntry* entry = history_.Get(history_.current());
  if (service && session && entry && !page_id_.empty()) {
    service->Remember(cloud_tab_id_, this,
                      {session->space_id(), page_id_, entry->url, machine_id_});
  }
}

void CloudTabHelper::Release() {
  if (cloud_tab_id_.empty()) {
    return;
  }
  if (CloudTabService* service = Service()) {
    service->Release(cloud_tab_id_, this);
    page_id_.clear();
  }
}

void CloudTabHelper::Changed() {
  // The tab's icon and spinner follow the state.
  if (!web_contents()->IsBeingDestroyed()) {
    web_contents()->NotifyNavigationStateChanged(content::INVALIDATE_TYPE_TAB);
    // The address bar asked before this tab counted as a cloud tab.
    web_contents()->DidChangeVisibleSecurityState();
  }
  state_callbacks_.Notify();
}

base::CallbackListSubscription CloudTabHelper::AddStateCallback(
    base::RepeatingClosure callback) {
  return state_callbacks_.Add(std::move(callback));
}

void CloudTabHelper::SendCommand(const std::string& route,
                                 const std::string& method,
                                 base::DictValue params,
                                 base::TimeDelta timeout,
                                 StateCallback callback) {
  CloudSession* session = Session();
  if (!session) {
    // A removed computer answers nothing; the caller must hear that.
    if (machine_id_ != kHostedMachineId) {
      CloudSession::Reply reply;
      reply.session_error = kRemovedText;
      base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE,
          base::BindOnce(
              [](base::WeakPtr<CloudTabHelper> self, int attempt,
                 StateCallback done, CloudSession::Reply reply) {
                if (self) {
                  std::move(done).Run(attempt, std::move(reply));
                }
              },
              weak_factory_.GetWeakPtr(), attempt_, std::move(callback),
              std::move(reply)));
    }
    return;
  }
  CloudSession::Command command;
  command.route = route;
  command.method = method;
  command.params = std::move(params);
  command.page_id = page_id_;
  command.timeout = timeout;
  session->Send(std::move(command),
                base::BindOnce(
                    [](base::WeakPtr<CloudTabHelper> self, int attempt,
                       StateCallback done, CloudSession::Reply reply) {
                      if (self) {
                        std::move(done).Run(attempt, std::move(reply));
                      }
                    },
                    weak_factory_.GetWeakPtr(), attempt_, std::move(callback)));
}

void CloudTabHelper::SendOnce(const std::string& method,
                              base::DictValue params,
                              std::optional<int> generation,
                              StateCallback callback) {
  CloudSession* session = Session();
  if (!session) {
    return;
  }
  CloudSession::Command command;
  command.route = kViewerCommands;
  command.method = method;
  command.params = std::move(params);
  command.page_id = page_id_;
  command.document_generation = generation;
  command.once = true;
  command.timeout = base::Seconds(5);
  session->Send(std::move(command),
                base::BindOnce(
                    [](base::WeakPtr<CloudTabHelper> self, int attempt,
                       StateCallback done, CloudSession::Reply reply) {
                      if (self) {
                        std::move(done).Run(attempt, std::move(reply));
                      }
                    },
                    weak_factory_.GetWeakPtr(), attempt_, std::move(callback)));
}

void CloudTabHelper::OnReady(int attempt, const std::string& error) {
  if (attempt != attempt_) {
    return;
  }
  if (!error.empty()) {
    FailMove(error);
    return;
  }
  // The person may have browsed on while the cloud browser started.
  moving_url_ = web_contents()->GetLastCommittedURL();
  if (!CanMoveHere(moving_url_)) {
    CancelMove();
    return;
  }
  CloudSession* session = Session();
  if (!session) {
    FailMove(
        Text("Cloud browsing is not available.", "$1 cannot be used here."));
    return;
  }
  state_ = State::kOpening;
  Changed();
  CloudSession::Command command;
  command.route = kCommands;
  command.method = "pages.create";
  command.params.Set("url", moving_url_.spec());
  command.timeout = base::Seconds(30);
  session->Send(
      std::move(command),
      base::BindOnce(
          [](base::WeakPtr<CloudTabHelper> self, int attempt,
             const std::string& machine_id, base::WeakPtr<Profile> profile,
             CloudSession::Reply reply) {
            if (self && attempt == self->attempt_) {
              self->OnPageCreated(std::move(reply));
              return;
            }
            // The move ended, or the tab closed, before the answer came.
            const base::DictValue* result = Result(reply);
            if (const std::string* id =
                    result ? result->FindStringByDottedPath("page.pageId")
                           : nullptr) {
              CloseCloudPage(machine_id, profile, *id);
            }
          },
          weak_factory_.GetWeakPtr(), attempt_, machine_id_,
          profile_->GetWeakPtr()));
}

void CloudTabHelper::OnPageCreated(CloudSession::Reply reply) {
  const base::DictValue* result = Result(reply);
  const std::string* id =
      result ? result->FindStringByDottedPath("page.pageId") : nullptr;
  if (!id) {
    FailMove(FailureText(reply,
                         Text("Could not open the page in the cloud.",
                              "Could not open the page on $1.")));
    return;
  }
  page_id_ = *id;
  opening_deadline_ = base::TimeTicks::Now() + kOpenBudget;
  SendCommand(
      kViewerCommands, "page.viewer_state", base::DictValue(),
      base::Seconds(10),
      base::BindOnce(&CloudTabHelper::OnFirstState, base::Unretained(this)));
}

void CloudTabHelper::OnFirstState(int attempt, CloudSession::Reply reply) {
  if (attempt != attempt_) {
    return;
  }
  const base::DictValue* state = Result(reply);
  if (!state) {
    FailMove(FailureText(reply, Text("Could not open the page in the cloud.",
                                     "Could not open the page on $1.")));
    return;
  }
  if (state->FindInt("viewerProtocol").value_or(1) != kViewerProtocol) {
    FailMove(OnOwnComputer() && !ComputerRemoved()
                 ? machines::NeedsUpdateText(MachineName(machine_id_))
                 : Text("Your cloud browser needs an update.", ""));
    return;
  }
  // The drawing page reports its exact size and scale once it is there.
  const gfx::Size size = web_contents()->GetContainerBounds().size();
  Resize(size.width(), size.height(), 1.0,
         base::BindOnce(&CloudTabHelper::OnSized, base::Unretained(this)));
}

void CloudTabHelper::Resize(int width,
                            int height,
                            double scale,
                            StateCallback callback) {
  base::DictValue params;
  params.Set("width", std::clamp(width, 240, 3840));
  params.Set("height", std::clamp(height, 160, 2160));
  params.Set("deviceScaleFactor", std::clamp(scale, 1.0, 2.0));
  SendCommand(kViewerCommands, "page.viewer_resize", std::move(params),
              base::Seconds(10), std::move(callback));
}

void CloudTabHelper::OnSized(int attempt, CloudSession::Reply reply) {
  if (attempt == attempt_) {
    AwaitDocument();
  }
}

void CloudTabHelper::AwaitDocument() {
  SendCommand(
      kViewerCommands, "page.viewer_state", base::DictValue(),
      base::Seconds(10),
      base::BindOnce(&CloudTabHelper::OnDocumentState, base::Unretained(this)));
}

void CloudTabHelper::OnDocumentState(int attempt, CloudSession::Reply reply) {
  if (attempt != attempt_) {
    return;
  }
  const base::DictValue* state = Result(reply);
  const CurrentEntry current =
      state ? ReadCurrentEntry(*state) : CurrentEntry();
  if (!current.ready ||
      !CloudTabHistory::CanShow(current.entries[current.index].url)) {
    if (base::TimeTicks::Now() > opening_deadline_) {
      FailMove(Text("The page did not open in the cloud.",
                    "The page did not open on $1."));
      return;
    }
    timer_.Start(
        FROM_HERE, kMinPollInterval,
        base::BindOnce(&CloudTabHelper::AwaitDocument, base::Unretained(this)));
    return;
  }
  const GURL local = web_contents()->GetLastCommittedURL();
  if (local != moving_url_) {
    if (!CanMoveHere(local)) {
      CancelMove();
      return;
    }
    moving_url_ = local;
    base::DictValue params;
    params.Set("url", local.spec());
    SendCommand(kCommands, "page.goto", std::move(params), base::Seconds(30),
                base::BindOnce(&CloudTabHelper::OnLocalPageChanged,
                               base::Unretained(this)));
    return;
  }
  // Typed while the cloud browser was getting ready.
  if (!confirmed_ && HasTypedText()) {
    state_ = State::kAsking;
    Changed();
    return;
  }
  Swap(*state);
}

void CloudTabHelper::OnLocalPageChanged(int attempt,
                                        CloudSession::Reply reply) {
  if (attempt != attempt_) {
    return;
  }
  if (!reply.applied()) {
    // The cloud page may still be the one the person has left.
    FailMove(FailureText(reply, Text("Could not open the page in the cloud.",
                                     "Could not open the page on $1.")));
    return;
  }
  opening_deadline_ = base::TimeTicks::Now() + kOpenBudget;
  AwaitDocument();
}

void CloudTabHelper::Swap(const base::DictValue& state) {
  state_ = State::kSwapping;
  const CurrentEntry current = ReadCurrentEntry(state);
  document_generation_ =
      state.FindInt("documentGeneration").value_or(kNoDocument);
  Changed();
  Load(history_.Push(current.entries[current.index]), /*replace=*/true);
}

GURL CloudTabHelper::InternalUrl(int number) const {
  // An own computer is in the address, so that a tab restored or reopened
  // without its saved binding never goes to the hosted cloud instead.
  return GURL(base::StrCat({kCloudTabUrl, cloud_tab_id_,
                            OnOwnComputer() ? "?" : "",
                            OnOwnComputer() ? machine_id_ : std::string(), "#",
                            base::NumberToString(number)}));
}

int CloudTabHelper::NumberOf(const GURL& url) const {
  int number = 0;
  if (cloud_tab_id_.empty() || !base::StringToInt(url.GetRef(), &number) ||
      url != InternalUrl(number)) {
    return 0;
  }
  return number;
}

void CloudTabHelper::Load(int number, bool replace) {
  const CloudEntry* entry = history_.Get(number);
  if (!entry) {
    return;
  }
  expected_ = number;
  content::NavigationController::LoadURLParams params(InternalUrl(number));
  params.transition_type = ui::PAGE_TRANSITION_LINK;
  params.should_replace_current_entry = replace;
  web_contents()->GetController().LoadURLWithParams(params);
  if (content::NavigationEntry* pending =
          web_contents()->GetController().GetPendingEntry()) {
    pending->SetVirtualURL(entry->url);
    pending->SetTitle(entry->title);
    web_contents()->NotifyNavigationStateChanged(content::INVALIDATE_TYPE_URL);
  }
}

void CloudTabHelper::Present() {
  content::NavigationEntry* committed =
      web_contents()->GetController().GetLastCommittedEntry();
  if (!committed) {
    return;
  }
  const int number = NumberOf(committed->GetURL());
  const CloudEntry* entry = history_.Get(number);
  if (!entry) {
    return;
  }
  // A commit can leave the previous entry's address (same document) or the
  // internal one (history load), so it is written every time.
  bool changed = false;
  if (committed->GetVirtualURL() != entry->url) {
    changed = true;
    committed->SetVirtualURL(entry->url);
    web_contents()->NotifyNavigationStateChanged(content::INVALIDATE_TYPE_URL);
  }
  if (committed->GetTitle() != entry->title) {
    changed = true;
    web_contents()->UpdateTitleForEntry(committed, entry->title);
  }
  if (changed) {
    // The saved session has what the entry said when it committed.
    web_contents()->GetController().NotifyEntryChanged(committed);
  }
}

bool CloudTabHelper::AtCurrentEntry() const {
  content::NavigationEntry* committed =
      web_contents()->GetController().GetLastCommittedEntry();
  const CloudEntry* entry = history_.Get(history_.current());
  return showing_ && committed && entry &&
         NumberOf(committed->GetURL()) == history_.current() &&
         committed->GetVirtualURL() == entry->url;
}

bool CloudTabHelper::GoToEntry(int number) {
  content::NavigationController& controller = web_contents()->GetController();
  for (int i = 0; i < controller.GetEntryCount(); ++i) {
    if (controller.GetEntryAtIndex(i)->GetURL() == InternalUrl(number)) {
      expected_ = number;
      controller.GoToIndex(i);
      return true;
    }
  }
  return false;
}

void CloudTabHelper::AnnounceDocument() {
  if (page_) {
    page_->SetDocument(AtCurrentEntry() ? document_generation_ : kNoDocument);
  }
}

void CloudTabHelper::ShowCard(CardKind kind, const std::string& text) {
  if (kind == card_kind_ && text == card_) {
    return;
  }
  card_kind_ = kind;
  card_ = text;
  if (page_) {
    page_->ShowCard(card_kind_, card_, MachineName(machine_id_));
  }
}

void CloudTabHelper::HideCard() {
  ShowCard(notice_.empty() ? CardKind::kNone : CardKind::kNote, notice_);
}

CloudSession* CloudTabHelper::Session() const {
  return CloudSessions::Get(machine_id_, profile_);
}

bool CloudTabHelper::Live() const {
  return state_ == State::kCloud && !paused_ && !lost_ && !connecting_ &&
         !bringing_back_;
}

void CloudTabHelper::SetLive() {
  if (!Live()) {
    viewer_.reset();
  }
  if (page_) {
    page_->SetLive(Live());
  }
}

void CloudTabHelper::DidFinishNavigation(content::NavigationHandle* handle) {
  if (!handle->IsInPrimaryMainFrame()) {
    return;
  }
  const int number = NumberOf(handle->GetURL());
  if (!handle->HasCommitted()) {
    if (number && state_ == State::kSwapping) {
      FailMove("The tab could not move.");
    } else if (number && number == expected_) {
      expected_ = 0;  // Apply() brings the tab to the cloud's entry again.
    } else if (bringing_back_ && !number &&
               !web_contents()->GetController().GetPendingEntry()) {
      // The address did not open here, such as a download.
      StayInCloud();
    }
    return;
  }
  // An error page is the browser's own, as when Cloud browsing was turned off.
  if (!number || handle->IsErrorPage()) {
    if (state_ == State::kSwapping) {
      // A page that commits now, or changes its own address, does not stop the
      // swap; its own navigation always finishes and says how it went.
      if (number) {
        FailMove("The tab could not move.");
      }
    } else if (bringing_back_) {
      // The history can only be changed once this navigation is over.
      base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE, base::BindOnce(&CloudTabHelper::FinishBringBack,
                                    weak_factory_.GetWeakPtr(), cloud_tab_id_));
    } else if (showing_) {
      Suspend();
    } else if (!handle->IsSameDocument() && state_ == State::kFailed) {
      state_ = State::kLocal;
      Changed();
    } else if (!handle->IsSameDocument() && state_ == State::kAsking) {
      CancelMove();
    }
    return;
  }
  const bool ours = std::exchange(expected_, 0) == number;
  Present();
  if (state_ == State::kSwapping) {
    state_ = State::kCloud;
    showing_ = true;
    AnnounceDocument();
    Remember();
    if (CloudTabService* service = Service()) {
      service->Sweep();
    }
    RestartIdleTimer();
    OnVisibilityChanged(web_contents()->GetVisibility());
    Changed();
    if (move_callback_) {
      std::move(move_callback_).Run(std::string());
    }
    Poll();
    return;
  }
  if (state_ != State::kCloud && state_ != State::kRestored) {
    return;
  }
  content::NavigationEntry* committed =
      web_contents()->GetController().GetLastCommittedEntry();
  if (!history_.Get(number)) {
    // An entry from before this tab was restored or continued.
    if (!committed ||
        !CloudTabHistory::CanShow(committed->GetVirtualURL())) {
      return;
    }
    history_.Adopt(number,
                   {0, committed->GetVirtualURL(), committed->GetTitle()});
  }
  const bool returned = !showing_;
  showing_ = true;
  if (state_ == State::kRestored) {
    history_.SetCurrent(number);
    Changed();
    return;
  }
  if (returned) {
    CloudTabService* service = Service();
    if (service &&
        (!service->Retain(cloud_tab_id_, this) || page_id_.empty())) {
      // Away for too long and the cloud page was closed, or the session ended
      // meanwhile: connect or open it again.
      history_.SetCurrent(number);
      page_id_.clear();
      Changed();
      Continue();
      return;
    }
    Changed();
  }
  if (handle->GetReloadType() != content::ReloadType::NONE) {
    history_.SetCurrent(number);
    if (lost_) {
      Resume();
      return;
    }
    if (paused_) {
      Unpause();
    }
    poll_failures_ = 0;  // Also how a lost connection is tried again.
    HideCard();
    base::DictValue params;
    params.Set("action", "reload");
    Navigate(std::move(params));
    return;
  }
  if (!ours && (returned || number != history_.current())) {
    if (paused_) {
      Unpause();
    }
    OnUserMovedTo(number);
  } else {
    history_.SetCurrent(number);
    // The address is in place, so the picture may follow.
    AnnounceDocument();
    if (returned) {
      RestartIdleTimer();
      Poll();
    }
  }
}

void CloudTabHelper::DidStopLoading() {
  Present();
}

void CloudTabHelper::TitleWasSet(content::NavigationEntry* entry) {
  if (entry == web_contents()->GetController().GetLastCommittedEntry()) {
    Present();
  }
}

void CloudTabHelper::BeforeUnloadDialogCancelled() {
  if (state_ == State::kSwapping) {
    FailMove("The page asked to stay.");
  } else if (bringing_back_) {
    StayInCloud();
  }
}

void CloudTabHelper::StayInCloud() {
  bringing_back_ = false;
  if (state_ != State::kCloud || lost_ || paused_) {
    return;  // Its card still offers both ways.
  }
  if (page_id_.empty()) {
    Continue();  // Was still connecting.
    return;
  }
  SetLive();
  RestartIdleTimer();
  OnVisibilityChanged(web_contents()->GetVisibility());
  Poll();
}

void CloudTabHelper::OnVisibilityChanged(content::Visibility visibility) {
  if (state_ != State::kCloud || !showing_) {
    return;
  }
  if (visibility == content::Visibility::HIDDEN) {
    DropInput();
    hidden_timer_.Start(
        FROM_HERE, timing().hidden_pause,
        base::BindOnce(&CloudTabHelper::Pause, base::Unretained(this)));
    return;
  }
  hidden_timer_.Stop();
  if (paused_) {
    Unpause();
  } else if (machine_id_ != kHostedMachineId && !poll_failures_ &&
             timer_.IsRunning()) {
    timer_.FireNow();  // Hidden, it asked less often.
  }
}

void CloudTabHelper::Pause() {
  if (state_ != State::kCloud || !showing_ || paused_ || lost_ ||
      connecting_ || bringing_back_) {
    return;
  }
  paused_ = true;
  ++attempt_;
  timer_.Stop();
  idle_timer_.Stop();
  DropInput();
  stream_wanted_ = false;
  SetLive();
  ShowCard(CardKind::kPaused, kPausedText);
  Changed();
}

void CloudTabHelper::Unpause() {
  paused_ = false;
  revision_ = 0;
  poll_failures_ = 0;
  HideCard();
  if (!viewport_.IsEmpty()) {
    // The window may have changed meanwhile.
    Resize(viewport_.width(), viewport_.height(), viewport_scale_,
           base::DoNothing());
  }
  SetLive();
  RestartIdleTimer();
  Changed();
  Poll();
}

void CloudTabHelper::RestartIdleTimer() {
  idle_timer_.Start(
      FROM_HERE, timing().idle_pause,
      base::BindOnce(&CloudTabHelper::Pause, base::Unretained(this)));
}

void CloudTabHelper::Lose(const std::string& reason) {
  lost_ = true;
  connecting_ = false;
  ++attempt_;
  timer_.Stop();
  idle_timer_.Stop();
  DropInput();
  stream_wanted_ = false;
  SetLive();
  if (ComputerRemoved()) {
    // Nothing to try again: only opening it here is offered.
    ShowCard(CardKind::kRemoved, WithBringBackNote(kRemovedText));
  } else {
    ShowCard(CardKind::kLost, WithBringBackNote(reason));
  }
  Changed();
}

void CloudTabHelper::Disconnect(const std::string& reason) {
  if (moving() || state_ == State::kAsking) {
    FailMove(reason);
    return;
  }
  if (state_ != State::kCloud && state_ != State::kRestored) {
    return;
  }
  // The page belonged to a sandbox that is no longer ours to ask.
  page_id_.clear();
  state_ = State::kCloud;
  paused_ = false;
  Lose(reason);
}

void CloudTabHelper::Resume() {
  if (!showing_) {
    return;
  }
  if (state_ == State::kCloud && paused_) {
    Unpause();
  } else if (state_ == State::kRestored || (state_ == State::kCloud && lost_)) {
    Continue();
  }
}

void CloudTabHelper::Continue() {
  CloudSession* session = Session();
  const CloudEntry* entry = history_.Get(history_.current());
  if (!session && OnOwnComputer() && entry && !connecting_) {
    state_ = State::kCloud;
    Lose(kRemovedText);
    return;
  }
  if (!session || !entry || connecting_) {
    return;
  }
  state_ = State::kCloud;
  connecting_ = true;
  lost_ = paused_ = false;
  ++attempt_;
  timer_.Stop();
  SetLive();
  ShowCard(CardKind::kNote,
           Text("Connecting to the cloud…", "Connecting to $1…"));
  Changed();
  if (!IsMachineAllowed(profile_, machine_id_)) {
    Lose(Text("Cloud browsing is turned off.", "$1 cannot be used here."));
    return;
  }
  session->EnsureReady(base::BindOnce(&CloudTabHelper::OnContinueReady,
                                      weak_factory_.GetWeakPtr(), attempt_));
}

void CloudTabHelper::OnContinueReady(int attempt, const std::string& error) {
  if (attempt != attempt_) {
    return;
  }
  if (!error.empty()) {
    Lose(error);
    return;
  }
  CloudTabService* service = Service();
  const std::optional<CloudTabBinding> binding =
      service ? service->GetBinding(cloud_tab_id_) : std::nullopt;
  CloudSession* session = Session();
  if (binding && binding->machine_id == machine_id_ && session &&
      binding->space_id == session->space_id()) {
    page_id_ = binding->page_id;
    SendCommand(kViewerCommands, "page.viewer_state", base::DictValue(),
                base::Seconds(10),
                base::BindOnce(&CloudTabHelper::OnContinueState,
                               base::Unretained(this)));
    return;
  }
  CreateAgain();
}

void CloudTabHelper::OnContinueState(int attempt, CloudSession::Reply reply) {
  if (attempt != attempt_) {
    return;
  }
  const base::DictValue* state = Result(reply);
  if (state && state->FindInt("viewerProtocol") == kViewerProtocol) {
    Attach();
    return;
  }
  if (!reply.session_error.empty() || reply.body.empty()) {
    Lose(FailureText(
        reply, Text("The cloud is unavailable.", "$1 is unavailable.")));
    return;
  }
  page_id_.clear();  // The cloud page is gone.
  CreateAgain();
}

void CloudTabHelper::CreateAgain() {
  const CloudEntry* entry = history_.Get(history_.current());
  if (!entry || !CanOpenHere(entry->url)) {
    Lose(Text("This page cannot be opened in the cloud.",
              "This page cannot be opened on $1."));
    return;
  }
  CloudSession::Command command;
  command.route = kCommands;
  command.method = "pages.create";
  command.params.Set("url", entry->url.spec());
  command.timeout = base::Seconds(30);
  CloudSession* session = Session();
  if (!session) {
    Lose(Text("Cloud browsing is not available.", "$1 cannot be used here."));
    return;
  }
  session->Send(
      std::move(command),
      base::BindOnce(
          [](base::WeakPtr<CloudTabHelper> self, int attempt,
             const std::string& machine_id, base::WeakPtr<Profile> profile,
             CloudSession::Reply reply) {
            if (self && attempt == self->attempt_) {
              self->OnCreatedAgain(attempt, std::move(reply));
              return;
            }
            const base::DictValue* result = Result(reply);
            if (const std::string* id =
                    result ? result->FindStringByDottedPath("page.pageId")
                           : nullptr) {
              CloseCloudPage(machine_id, profile, *id);
            }
          },
          weak_factory_.GetWeakPtr(), attempt_, machine_id_,
          profile_->GetWeakPtr()));
}

void CloudTabHelper::OnCreatedAgain(int attempt, CloudSession::Reply reply) {
  const base::DictValue* result = Result(reply);
  const std::string* id =
      result ? result->FindStringByDottedPath("page.pageId") : nullptr;
  if (!id) {
    Lose(FailureText(reply, Text("Could not open the page in the cloud.",
                                 "Could not open the page on $1.")));
    return;
  }
  page_id_ = *id;
  Attach();
}

void CloudTabHelper::Attach() {
  connecting_ = false;
  lost_ = false;
  revision_ = 0;
  poll_failures_ = 0;
  input_seq_ = 0;
  downloads_ = -1;
  hold_until_ = base::TimeTicks();
  // The tab's entry takes whatever the cloud page shows.
  history_.Unbind();
  document_generation_ = kNoDocument;
  Remember();
  if (CloudTabService* service = Service()) {
    service->Sweep();
  }
  HideCard();
  SetLive();
  if (!viewport_.IsEmpty()) {
    Resize(viewport_.width(), viewport_.height(), viewport_scale_,
           base::DoNothing());
  }
  RestartIdleTimer();
  OnVisibilityChanged(web_contents()->GetVisibility());
  Changed();
  if (pending_url_.is_valid()) {
    base::DictValue params;
    params.Set("action", "goto");
    params.Set("url", std::exchange(pending_url_, GURL()).spec());
    Navigate(std::move(params));
    return;
  }
  Poll();
}

bool CloudTabHelper::Restore() {
  content::NavigationEntry* committed =
      web_contents()->GetController().GetLastCommittedEntry();
  Profile* profile = profile_;
  CloudTabService* service = CloudTabServiceFactory::GetForProfile(profile);
  if (!committed || !service || moving() || state_ == State::kAsking) {
    return false;
  }
  const GURL url = committed->GetURL();
  int number = 0;
  // Only the browser gives an entry of this page a website's address, so a
  // typed or copied internal address fails here.
  if (!url.SchemeIs("chrome-untrusted") || url.host() != kCloudTabHost ||
      url.path().size() < 2 || !base::StringToInt(url.GetRef(), &number) ||
      number <= 0 || !CloudTabHistory::CanShow(committed->GetVirtualURL())) {
    return false;
  }
  const std::string id(url.path().substr(1));
  const std::string machine =
      url.has_query() ? std::string(url.query()) : kHostedMachineId;
  // Also a tab of a removed computer is restored: it says so itself.
  if (machine == kHostedMachineId ? !IsCloudBrowsingEnabled(profile)
                                  : !MayUseOwnMachines(profile)) {
    return false;
  }
  if (id != cloud_tab_id_) {
    Release();
  }
  machine_id_ = machine;
  ++attempt_;
  timer_.Stop();
  cloud_tab_id_ = id;
  page_id_.clear();
  history_ = CloudTabHistory();
  history_.Adopt(number,
                 {0, committed->GetVirtualURL(), committed->GetTitle()});
  showing_ = true;
  paused_ = lost_ = connecting_ = bringing_back_ = false;
  pending_url_ = GURL();
  document_generation_ = kNoDocument;
  expected_ = 0;
  state_ = State::kRestored;
  return true;
}

void CloudTabHelper::Adopt(const std::string& page_id, const GURL& url) {
  cloud_tab_id_ = base::Uuid::GenerateRandomV4().AsLowercaseString();
  page_id_ = page_id;
  confirmed_ = true;
  history_ = CloudTabHistory();
  document_generation_ = kNoDocument;
  child_ = true;
  state_ = State::kSwapping;
  Load(history_.Push({0, url, std::u16string()}), /*replace=*/false);
  Changed();
}

bool CloudTabHelper::TakeNavigation(content::NavigationHandle* handle) {
  const GURL& url = handle->GetURL();
  if (!showing_cloud() || bringing_back_ || !handle->IsInPrimaryMainFrame() ||
      handle->IsRendererInitiated() || !url.SchemeIsHTTPOrHTTPS() ||
      (handle->GetPageTransition() & ui::PAGE_TRANSITION_FORWARD_BACK) ||
      handle->GetReloadType() != content::ReloadType::NONE) {
    return false;
  }
  const bool live = state_ == State::kCloud && !lost_ && !connecting_;
  // A tab that is not connected loads here what is the same here, and never
  // what only its own computer has: that would be this computer's page.
  if (!live && (!OnOwnComputer() || ComputerRemoved() ||
                MeansTheSameElsewhere(url))) {
    return false;
  }
  if (url.has_username() || url.has_password()) {
    return true;  // Refused.
  }
  if (!CanOpenHere(url)) {
    return false;  // Only this computer can reach it.
  }
  if (!live) {
    pending_url_ = url;
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&CloudTabHelper::Resume,
                                  weak_factory_.GetWeakPtr()));
    return true;
  }
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(
          [](base::WeakPtr<CloudTabHelper> self, const GURL& url) {
            if (!self || self->state_ != State::kCloud) {
              return;
            }
            if (self->paused_) {
              self->Unpause();
            }
            self->RestartIdleTimer();
            base::DictValue params;
            params.Set("action", "goto");
            params.Set("url", url.spec());
            self->Navigate(std::move(params));
          },
          weak_factory_.GetWeakPtr(), url));
  return true;
}

std::string CloudTabHelper::BringBackNote() const {
  const CloudEntry* entry = history_.Get(history_.current());
  return OnOwnComputer() && entry && !MeansTheSameElsewhere(entry->url)
             ? kBringBackNote
             : std::string();
}

std::string CloudTabHelper::WithBringBackNote(const std::string& text) const {
  const std::string note = BringBackNote();
  return note.empty() ? text : base::StrCat({text, " ", note});
}

void CloudTabHelper::BringBack() {
  const CloudEntry* entry = history_.Get(history_.current());
  if (!showing_cloud() || bringing_back_ || !entry ||
      !CloudTabHistory::CanShow(entry->url)) {
    return;
  }
  GURL url = entry->url;
  if (!BringBackNote().empty()) {
    const CloudEntry* earlier = history_.LastAtOrBefore([](const GURL& before) {
      return CloudTabHistory::CanShow(before) && MeansTheSameElsewhere(before);
    });
    url = earlier ? earlier->url : GURL(chrome::kChromeUINewTabURL);
  }
  pending_url_ = GURL();
  bringing_back_ = true;
  connecting_ = false;
  ++attempt_;
  timer_.Stop();
  idle_timer_.Stop();
  hidden_timer_.Stop();
  DropInput();
  SetLive();
  content::NavigationController::LoadURLParams params(url);
  params.transition_type = ui::PAGE_TRANSITION_AUTO_BOOKMARK;
  params.should_replace_current_entry = true;
  web_contents()->GetController().LoadURLWithParams(params);
}

void CloudTabHelper::FinishBringBack(const std::string& cloud_tab_id) {
  if (!bringing_back_ || cloud_tab_id != cloud_tab_id_) {
    return;
  }
  bringing_back_ = false;
  // Back must never lead into a closed cloud page.
  DeleteCloudEntries();
  if (CloudTabService* service = Service()) {
    service->Forget(cloud_tab_id_);
  }
  ClosePage();
  showing_ = child_ = false;
  paused_ = lost_ = false;
  state_ = State::kLocal;
  receiver_.reset();
  page_.reset();
  cloud_tab_id_.clear();
  history_ = CloudTabHistory();
  Changed();
}

void CloudTabHelper::DeleteCloudEntries() {
  content::NavigationController& controller = web_contents()->GetController();
  if (cloud_tab_id_.empty() || !controller.CanPruneAllButLastCommitted()) {
    return;
  }
  controller.DeleteNavigationEntries(base::BindRepeating(
      [](const std::string& prefix, content::NavigationEntry* entry) {
        return entry->GetURL().spec().starts_with(prefix);
      },
      // Every ID is as long, so no other tab's starts the same.
      base::StrCat({kCloudTabUrl, cloud_tab_id_})));
}

void CloudTabHelper::Suspend() {
  // The cloud page stays a minute for Forward; nothing is asked of it.
  showing_ = false;
  pending_url_ = GURL();
  ++attempt_;
  timer_.Stop();
  hidden_timer_.Stop();
  idle_timer_.Stop();
  DropInput();
  receiver_.reset();
  page_.reset();
  viewer_.reset();
  poll_failures_ = 0;
  paused_ = lost_ = connecting_ = false;
  stream_wanted_ = false;
  card_kind_ = CardKind::kNone;
  card_.clear();
  if (CloudTabService* service = Service()) {
    service->Release(cloud_tab_id_, this);
  }
  Changed();
}

void CloudTabHelper::OnUserMovedTo(int number) {
  const CloudEntry* from = history_.Get(history_.current());
  const CloudEntry* to = history_.Get(number);
  hold_previous_ = from ? from->id : 0;
  hold_target_ = to->id;
  hold_until_ = base::TimeTicks::Now() + kHoldLimit;
  const int previous = history_.current();
  history_.SetCurrent(number);
  // The address already shows the other entry; no picture until the cloud page
  // is there too, also for a drawing page that connects meanwhile.
  document_generation_ = kNoDocument;
  revision_ = 0;
  AnnounceDocument();
  if (number == previous) {
    Poll();
    return;
  }
  base::DictValue params;
  if (to->id) {
    params.Set("action", "entry");
    params.Set("entryId", to->id);
  } else {
    params.Set("action", "goto");
    params.Set("url", to->url.spec());
  }
  Navigate(std::move(params));
}

void CloudTabHelper::NoteAction() {
  acted_at_ = base::TimeTicks::Now();
  entries_left_ = kEntriesPerAction;
}

bool CloudTabHelper::MayMove() const {
  return !OnOwnComputer() ||
         (entries_left_ > 0 &&
          (entries_left_ == kEntriesPerAction ||
           base::TimeTicks::Now() - acted_at_ <= kEntriesAfterAction));
}

void CloudTabHelper::Navigate(base::DictValue params) {
  NoteAction();  // Back, Forward, reload or an address the person typed.
  ++attempt_;  // Drops the poll in flight, which saw the page before this.
  timer_.Stop();
  const std::string* action = params.FindString("action");
  const int entry_number =
      action && *action == "entry" ? history_.current() : 0;
  SendCommand(kViewerCommands, "page.viewer_navigate", std::move(params),
              base::Seconds(10),
              base::BindOnce(
                  [](CloudTabHelper* self, int entry_number, int attempt,
                     CloudSession::Reply reply) {
                    if (attempt == self->attempt_) {
                      self->OnNavigated(entry_number, std::move(reply));
                    }
                  },
                  base::Unretained(this), entry_number));
}

void CloudTabHelper::OnNavigated(int entry_number, CloudSession::Reply reply) {
  const CloudEntry* entry = history_.Get(entry_number);
  if (!reply.applied() && entry && reply.error_code() == "INVALID_ARGUMENT") {
    // The entry is gone, as after a sandbox restart: open its address.
    base::DictValue params;
    params.Set("action", "goto");
    params.Set("url", entry->url.spec());
    hold_target_ = 0;
    history_.Unbind();
    Navigate(std::move(params));
    return;
  }
  revision_ = 0;
  Poll();
}

void CloudTabHelper::Poll() {
  base::DictValue params;
  if (!open_acks_.empty()) {
    base::ListValue acks;
    for (const std::string& id : open_acks_) {
      acks.Append(id);
    }
    params.Set("ackOpenIds", std::move(acks));
  }
  if (revision_) {
    params.Set("sinceRevision", revision_);
    // An own computer has few connections: a hidden tab does not keep one.
    if (machine_id_ == kHostedMachineId ||
        web_contents()->GetVisibility() != content::Visibility::HIDDEN) {
      params.Set("waitMs", static_cast<int>(kStateWait.InMilliseconds()));
    }
  }
  polled_at_ = base::TimeTicks::Now();
  SendCommand(kViewerCommands, "page.viewer_state", std::move(params),
              revision_ ? kStateWait + base::Seconds(8) : base::Seconds(10),
              base::BindOnce(&CloudTabHelper::OnState, base::Unretained(this)));
  reconnect_timer_.Start(FROM_HERE, base::Seconds(1), this,
                         &CloudTabHelper::CheckConnection);
}

void CloudTabHelper::CheckConnection() {
  CloudSession* session = Session();
  if (state_ != State::kCloud || !showing_ || paused_ || lost_ ||
      connecting_ || bringing_back_ || !session) {
    reconnect_timer_.Stop();
    return;
  }
  if (!session->ready()) {
    // Starting a stopped worker can take minutes, and the last picture would
    // look alive all that time.
    DropInput();
    ShowCard(CardKind::kNote,
             Text("Reconnecting to the cloud…", "Reconnecting to $1…"));
  }
}

void CloudTabHelper::OnState(int attempt, CloudSession::Reply reply) {
  if (attempt != attempt_ || !showing_ || paused_ || lost_) {
    return;
  }
  reconnect_timer_.Stop();
  const base::DictValue* state = Result(reply);
  if (!state && OnOwnComputer() && !Session()) {
    Lose(kRemovedText);
    return;
  }
  base::TimeDelta wait;
  if (!state) {
    revision_ = 0;
    // A page of a running worker is only unknown when it was closed.
    if (reply.error_code() == "INVALID_ARGUMENT" && poll_failures_) {
      OnPageGone();
      return;
    }
    if (!poll_failures_) {
      reconnect_until_ = base::TimeTicks::Now() + timing().reconnect;
      DropInput();
    }
    wait = base::Seconds(std::min(1 << std::min(poll_failures_++, 4), 15));
    if (base::TimeTicks::Now() + wait > reconnect_until_) {
      Lose(FailureText(reply,
                       Text("Cloud unavailable.", "$1 is unavailable.")));
      return;
    }
    ShowCard(CardKind::kNote,
             FailureText(reply, Text("Reconnecting to the cloud…",
                                     "Reconnecting to $1…")));
  } else {
    bool reconnected = false;
    if (CloudSession* session = Session()) {
      const int before =
          std::exchange(seen_connection_, session->connection());
      reconnected = before && before != seen_connection_;
    }
    const bool recovered = std::exchange(poll_failures_, 0) > 0;
    if (recovered) {
      HideCard();
    }
    if ((recovered || reconnected) && !viewport_.IsEmpty()) {
      // A restarted worker does not remember the size.
      Resize(viewport_.width(), viewport_.height(), viewport_scale_,
             base::DoNothing());
    }
    const int revision = state->FindInt("stateRevision").value_or(0);
    if (revision == revision_ &&
        base::TimeTicks::Now() - polled_at_ < kMinPollInterval) {
      // Not held open by an own computer, so it answered at once.
      wait = machine_id_ != kHostedMachineId &&
                     (reply.not_held || web_contents()->GetVisibility() ==
                                            content::Visibility::HIDDEN)
                 ? kShortPoll
                 : kMinPollInterval;
    }
    revision_ = revision;
    open_acks_.clear();
    ApplyDetails(*state);
    if (!Apply(*state)) {
      revision_ = 0;
      wait = kMinPollInterval;
    }
    // Also not while the other computer says that everything changed.
    if (OnOwnComputer()) {
      wait = std::max(wait,
                      kMinStateGap - (base::TimeTicks::Now() - polled_at_));
    }
    if (std::exchange(stream_wanted_, false)) {
      RequestStream();
    }
  }
  // Applying may have moved the tab; the next poll is for the same attempt.
  timer_.Start(FROM_HERE, wait,
               base::BindOnce(&CloudTabHelper::Poll, base::Unretained(this)));
}

bool CloudTabHelper::Apply(const base::DictValue& state) {
  const CurrentEntry current = ReadCurrentEntry(state);
  if (!current.ready) {
    return false;
  }
  content::NavigationController& controller = web_contents()->GetController();
  if (content::NavigationEntry* pending = controller.GetPendingEntry();
      pending && !NumberOf(pending->GetURL())) {
    return false;  // The person is leaving; that must not be cancelled.
  }
  const CloudEntry& entry = current.entries[current.index];
  if (!hold_until_.is_null()) {
    const bool followed =
        hold_target_ ? entry.id == hold_target_ : entry.id != hold_previous_;
    if (!followed && base::TimeTicks::Now() < hold_until_) {
      return false;
    }
    hold_until_ = base::TimeTicks();
  }
  if (!CloudTabHistory::CanShow(entry.url)) {
    // It has no address to show, so its picture must not stay under the last
    // website's.
    document_generation_ = kNoDocument;
    AnnounceDocument();
    DropInput();
    ShowCard(CardKind::kNote,
             Text("This page cannot be shown in a cloud tab.",
                  "This page cannot be shown from $1."));
    return true;
  }
  HideCard();
  const int generation =
      state.FindInt("documentGeneration").value_or(kNoDocument);
  if (generation != document_generation_) {
    input_.Clear();  // It was meant for the page before.
  }
  document_generation_ = generation;
  const CloudTabHistory::Result change =
      history_.Apply(current.entries, current.index, MayMove());
  const bool moves = change.change == CloudTabHistory::Change::kPush ||
                     change.change == CloudTabHistory::Change::kGoTo;
  if (moves && entries_left_ > 0) {
    --entries_left_;
  }
  switch (change.change) {
    case CloudTabHistory::Change::kPush:
      // Announced to the page once the new entry has committed.
      Load(change.number, /*replace=*/false);
      return true;
    case CloudTabHistory::Change::kGoTo:
      if (!GoToEntry(change.number)) {
        history_.Unbind();
        return false;
      }
      return true;
    case CloudTabHistory::Change::kUpdate:
      Present();
      Remember();
      break;
    case CloudTabHistory::Change::kNone:
      break;
  }
  if (!AtCurrentEntry()) {
    // Another navigation replaced the one that would have shown the entry.
    if (!controller.GetPendingEntry() && !GoToEntry(history_.current())) {
      Load(history_.current(), /*replace=*/false);
    }
    return false;
  }
  AnnounceDocument();
  return true;
}

void CloudTabHelper::ApplyDetails(const base::DictValue& state) {
  viewport_revision_ = state.FindInt("viewportRevision").value_or(0);
  surface_revision_ = state.FindInt("surfaceRevision").value_or(0);
  input_seq_ = std::max(input_seq_, state.FindInt("inputSeq").value_or(0));
  const std::string* cursor = state.FindString("cursor");
  if (cursor && *cursor != cursor_ && cursor->size() <= 32) {
    cursor_ = *cursor;
    if (page_) {
      page_->SetCursor(cursor_);
    }
  }
  const bool editable = state.FindBool("editable").value_or(false);
  if (editable != editable_) {
    editable_ = editable;
    if (page_) {
      page_->SetEditable(editable_);
    }
  }
  ApplyDownloads(state);
  const base::DictValue* dialog = state.FindDict("dialog");
  if (dialog ? *dialog != dialog_ : !dialog_.empty()) {
    dialog_ = dialog ? dialog->Clone() : base::DictValue();
    ShowDialog();
  }
  ApplyOpened(state);
}

void CloudTabHelper::ApplyDownloads(const base::DictValue& state) {
  const int downloads = state.FindInt("downloads").value_or(0);
  const int before = std::exchange(downloads_, downloads);
  if (before == -1 || downloads <= before) {
    return;
  }
  notice_ = Text(kNoDownloads, kNoDownloadsThere);
  notice_timer_.Start(FROM_HERE, kNoticeTime,
                      base::BindOnce(
                          [](CloudTabHelper* self) {
                            const std::string notice =
                                std::exchange(self->notice_, std::string());
                            if (self->card_ == notice) {
                              self->HideCard();
                            }
                          },
                          base::Unretained(this)));
}

void CloudTabHelper::OnPageGone() {
  CloudSession* session = Session();
  if (child_ && session && session->connection() == seen_connection_) {
    // Such as a sign-in window that is done. Later, as this ends the tab.
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&content::WebContents::ClosePage,
                                  web_contents()->GetWeakPtr()));
    return;
  }
  Lose(Text("This page was closed in the cloud.",
            "This page was closed on $1."));
}

void CloudTabHelper::ShowDialog() {
  if (!page_) {
    return;
  }
  const auto text = [&](const char* key, size_t longest) {
    const std::string* value = dialog_.FindString(key);
    return std::string(base::TruncateUTF8ToByteSize(
        value ? *value : std::string_view(), longest));
  };
  const CloudEntry* entry = history_.Get(history_.current());
  page_->ShowDialog(text("dialogId", kMaxId), text("kind", kMaxDialogKind),
                    text("message", kMaxText), text("defaultPrompt", kMaxText),
                    entry ? std::string(entry->url.host()) : std::string());
}

void CloudTabHelper::ApplyOpened(const base::DictValue& state) {
  const base::ListValue* opened = state.FindList("opened");
  CloudTabService* service = Service();
  if (!opened || !service) {
    return;
  }
  std::set<std::string> listed;
  const size_t count = std::min(opened->size(), kMaxOpened);
  for (size_t i = 0; i < count; ++i) {
    const base::DictValue* open = (*opened)[i].GetIfDict();
    const std::string* open_id = open ? open->FindString("openId") : nullptr;
    const std::string* page_id = open ? open->FindString("pageId") : nullptr;
    const std::string* url = open ? open->FindString("url") : nullptr;
    if (!open_id || !page_id || !url || open_id->size() > kMaxId ||
        page_id->size() > kMaxId) {
      continue;
    }
    open_acks_.push_back(*open_id);
    if (!listed.insert(*open_id).second || seen_opens_.contains(*open_id)) {
      continue;
    }
    // Only what follows the person's own click or key opens a tab here, and
    // only a few for each.
    const GURL address = ReadAddress(*url);
    if (opens_left_ > 0 && !open_input_.is_null() &&
        base::TimeTicks::Now() - open_input_ <= kOpenAfterInput &&
        CloudTabHistory::CanShow(address)) {
      --opens_left_;
      // After this state is applied: the new tab takes the focus.
      base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE,
          base::BindOnce(&CloudTabService::OpenChild, service->AsWeakPtr(),
                         web_contents()->GetWeakPtr(), machine_id_, *page_id,
                         address, open->FindBool("foreground").value_or(true)));
    } else {
      CloseCloudPage(machine_id_, profile_->GetWeakPtr(), *page_id);
    }
  }
  // Only what is still listed can be listed again.
  seen_opens_ = std::move(listed);
}

void CloudTabHelper::BindPage(
    mojo::PendingRemote<cloud_tab::mojom::Page> page,
    mojo::PendingReceiver<cloud_tab::mojom::PageHandler> handler) {
  // Only the primary page showing an entry of this tab's own cloud page, or of
  // a restored, reopened or duplicated one.
  content::NavigationEntry* committed =
      web_contents()->GetController().GetLastCommittedEntry();
  bool resume = false;
  if (!showing_ || !committed || !NumberOf(committed->GetURL())) {
    if (!Restore()) {
      return;
    }
    CloudTabService* service = Service();
    if (service->IsOwnedByAnother(cloud_tab_id_, this)) {
      // A duplicate: it gets its own address and its own cloud page.
      const int number = history_.current();
      cloud_tab_id_ = base::Uuid::GenerateRandomV4().AsLowercaseString();
      continue_on_bind_ = true;
      Load(number, /*replace=*/true);
      return;
    }
    // Reopened while its cloud page is still there.
    resume = service->TakeReleased(cloud_tab_id_);
    service->Claim(cloud_tab_id_, this);
  }
  receiver_.reset();
  page_.reset();
  viewer_.reset();
  receiver_.Bind(std::move(handler));
  page_.Bind(std::move(page));
  cursor_.clear();
  editable_ = false;
  if (state_ == State::kRestored) {
    if (ComputerRemoved()) {
      state_ = State::kCloud;
      Lose(kRemovedText);
    } else {
      ShowCard(CardKind::kRestored,
               WithBringBackNote(Text("This tab was running in the cloud.",
                                      "This tab was running on $1.")));
    }
  }
  AnnounceDocument();
  if (card_kind_ != CardKind::kNone) {
    page_->ShowCard(card_kind_, card_, MachineName(machine_id_));
  }
  SetLive();
  if (!dialog_.empty()) {
    ShowDialog();
  }
  Changed();
  if (std::exchange(continue_on_bind_, false) || resume) {
    Continue();
  }
}

void CloudTabHelper::SetViewport(int32_t width,
                                 int32_t height,
                                 double device_scale_factor) {
  if (!showing_cloud() || !std::isfinite(device_scale_factor)) {
    return;
  }
  viewport_ = gfx::Size(width, height);
  viewport_scale_ = device_scale_factor;
  if (state_ == State::kCloud && !poll_failures_ && !paused_ && !lost_ &&
      !connecting_) {
    Resize(width, height, device_scale_factor, base::DoNothing());
  }
}

void CloudTabHelper::RequestStream() {
  if (page_id_.empty() || !showing_ || paused_ || lost_ || connecting_) {
    return;
  }
  if (poll_failures_) {
    // The state poll reconnects, with its own backoff and limit.
    stream_wanted_ = true;
    return;
  }
  CloudSession* session = Session();
  if (!session || std::exchange(stream_requested_, true)) {
    return;
  }
  CloudSession::Command command;
  command.route = kViewerSession;
  command.method = "page.stream";
  command.params.Set("frameProtocol", "document-jpeg-v1");
  command.page_id = page_id_;
  session->Send(std::move(command),
                base::BindOnce(&CloudTabHelper::OnStream,
                               weak_factory_.GetWeakPtr(), page_id_));
}

void CloudTabHelper::OnStream(const std::string& page_id,
                              CloudSession::Reply reply) {
  stream_requested_ = false;
  CloudSession* session = Session();
  if (!page_ || !session) {
    return;
  }
  if (page_id != page_id_) {
    RequestStream();  // For an earlier move's page.
    return;
  }
  const std::string* ticket =
      reply.status == 201 ? reply.body.FindString("ticket") : nullptr;
  if (!ticket && poll_failures_) {
    stream_wanted_ = true;
    return;
  }
  // An own computer's socket is this process's: the page has no way there.
  if (machine_id_ != kHostedMachineId) {
    if (!Live()) {
      return;
    }
    if (!viewer_) {
      viewer_ = std::make_unique<machines::MachineViewer>(this);
    }
    if (ticket) {
      viewer_->Connect(session->network_context(), session->viewer_socket_url(),
                       *ticket);
    } else {
      viewer_->RetryLater();
    }
    return;
  }
  // An empty ticket makes the page ask again shortly.
  page_->SetStream(session->viewer_socket_url().possibly_invalid_spec(),
                   ticket ? *ticket : std::string());
}

void CloudTabHelper::RequestViewerTicket() {
  RequestStream();
}

void CloudTabHelper::ShowViewerFrame(std::vector<uint8_t> frame,
                                     base::OnceClosure shown) {
  if (!page_) {
    std::move(shown).Run();
    return;
  }
  page_->ShowFrame(mojo_base::BigBuffer(frame), std::move(shown));
}

bool CloudTabHelper::Interactive() const {
  // Without a connection a click would wait, and land minutes later.
  const CloudSession* session = Session();
  return session && session->ready() && state_ == State::kCloud && showing_ &&
         !paused_ && !lost_ && !connecting_ && !bringing_back_ &&
         !poll_failures_ && document_generation_ != kNoDocument &&
         AtCurrentEntry();
}

bool CloudTabHelper::Focused() const {
  content::RenderWidgetHostView* view =
      web_contents()->GetRenderWidgetHostView();
  return web_contents()->GetVisibility() == content::Visibility::VISIBLE &&
         view && view->HasFocus();
}

void CloudTabHelper::SendInput(
    std::vector<cloud_tab::mojom::InputEventPtr> events) {
  for (const cloud_tab::mojom::InputEventPtr& event : events) {
    // Letting go is always allowed: it is what losing the focus sends.
    const bool release = event->type == InputType::kRelease;
    // As on any page, scrolling and hovering need no focus, such as after a
    // click on Back.
    const bool pointing =
        event->type == InputType::kWheel ||
        (event->type == InputType::kMouse &&
         event->action == InputAction::kMove && !event->buttons);
    const bool focused = Focused();
    if (!Interactive() || (!release && !focused &&
                           (!pointing || web_contents()->GetVisibility() !=
                                             content::Visibility::VISIBLE))) {
      continue;
    }
    base::DictValue converted = ToEvent(*event);
    if (converted.empty()) {
      continue;
    }
    // Moving the pointer over the page is not using it.
    if (!release && (event->type != InputType::kMouse ||
                     event->action != InputAction::kMove || event->buttons)) {
      RestartIdleTimer();
    }
    // Only a click or a key in the focused page may open tabs; each new one
    // allows a few, and letting go of it only gives them more time.
    if (focused && (event->type == InputType::kMouse ||
                    event->type == InputType::kKey)) {
      if (event->action == InputAction::kDown) {
        NoteAction();
        opens_left_ = kMaxOpens;
        open_input_ = base::TimeTicks::Now();
      } else if (event->action == InputAction::kUp) {
        open_input_ = base::TimeTicks::Now();
      }
    }
    Queue(std::move(converted));
  }
  PumpInput();
}

void CloudTabHelper::Queue(base::DictValue event) {
  const std::string* type = event.FindString("type");
  if (type && *type == "mouse") {
    held_buttons_ = event.FindInt("buttons").value_or(0);
  } else if (type && *type == "release") {
    held_buttons_ = 0;
  }
  input_.Push(std::move(event));
}

void CloudTabHelper::PumpInput() {
  if (input_in_flight_ || input_.empty() || !Interactive()) {
    return;
  }
  base::ListValue events = input_.Take();
  const base::DictValue& first = events[0].GetDict();
  if (*first.FindString("type") == "copy") {
    SendCopy(first.FindBool("cut").value_or(false));
    return;
  }
  SendEvents(std::move(events));
}

void CloudTabHelper::SendEvents(base::ListValue events) {
  input_in_flight_ = true;
  keep_alive_timer_.Stop();
  base::DictValue params;
  params.Set("type", "events");
  params.Set("seq", ++input_seq_);
  params.Set("viewportRevision", viewport_revision_);
  params.Set("events", std::move(events));
  SendOnce("page.viewer_input", std::move(params), document_generation_,
           base::BindOnce(&CloudTabHelper::OnInputSent,
                          base::Unretained(this)));
}

void CloudTabHelper::OnInputSent(int attempt, CloudSession::Reply reply) {
  // Never sent again: a lost or refused batch is simply gone.
  input_in_flight_ = false;
  if (CloudSession* session = Session();
      session && !session->ready()) {
    // The state request may not notice for a while.
    session->EnsureReady(base::DoNothing());
  }
  PumpInput();
  if (!input_in_flight_ && held_buttons_) {
    // The worker lets go of what is held after 3 s of silence.
    keep_alive_timer_.Start(
        FROM_HERE, kKeepAlive,
        base::BindOnce(&CloudTabHelper::KeepHeld, base::Unretained(this)));
  }
}

void CloudTabHelper::KeepHeld() {
  if (!input_in_flight_ && held_buttons_ && Interactive() && Focused()) {
    SendEvents(base::ListValue());
  }
}

void CloudTabHelper::DropInput() {
  input_.Clear();
  held_buttons_ = 0;
  keep_alive_timer_.Stop();
}

void CloudTabHelper::CopySelection(bool cut) {
  if (!Interactive() || !Focused() ||
      !web_contents()->HasRecentInteraction()) {
    return;
  }
  RestartIdleTimer();
  // In its place among the keys, such as those that made the selection.
  Queue(base::DictValue().Set("type", "copy").Set("cut", cut));
  PumpInput();
}

void CloudTabHelper::SendCopy(bool cut) {
  input_in_flight_ = true;
  keep_alive_timer_.Stop();
  base::DictValue params;
  params.Set("operation", "copy");
  params.Set("surfaceRevision", surface_revision_);
  SendOnce("page.viewer_clipboard", std::move(params), document_generation_,
           base::BindOnce(&CloudTabHelper::OnCopied, base::Unretained(this),
                          cut));
}

void CloudTabHelper::OnCopied(bool cut,
                              int attempt,
                              CloudSession::Reply reply) {
  const base::DictValue* result = Result(reply);
  const std::string* text = result ? result->FindString("text") : nullptr;
  if (attempt == attempt_ && text && text->size() <= kMaxClipboard &&
      Focused()) {
    ui::ScopedClipboardWriter(ui::ClipboardBuffer::kCopyPaste)
        .WriteText(base::UTF8ToUTF16(*text));
    if (cut && Interactive()) {
      // Before anything typed since.
      SendEvents(
          base::ListValue().Append(DeleteKey("down")).Append(DeleteKey("up")));
      return;
    }
  }
  OnInputSent(attempt, CloudSession::Reply());
}

void CloudTabHelper::Paste(const std::string& text) {
  if (!Interactive() || !Focused() || !web_contents()->HasRecentInteraction() ||
      text.empty() || text.size() > kMaxClipboard) {
    return;
  }
  NoteAction();
  RestartIdleTimer();
  // As text the person typed: it keeps its place among the keys, and reaches
  // every field typing does. The worker's paste command refuses password,
  // email and rich text fields.
  std::string_view rest = text;
  while (!rest.empty()) {
    const std::string_view part = base::TruncateUTF8ToByteSize(rest, kMaxText);
    if (part.empty()) {
      break;
    }
    Queue(base::DictValue().Set("type", "text").Set("text", part));
    rest.remove_prefix(part.size());
  }
  PumpInput();
}

void CloudTabHelper::AnswerDialog(const std::string& dialog_id,
                                  bool accept,
                                  const std::string& text) {
  const std::string* open = dialog_.FindString("dialogId");
  const std::string* kind = dialog_.FindString("kind");
  if (!open || *open != dialog_id || !kind) {
    return;
  }
  // Not Interactive(): "Leave this page?" is asked while the tab already shows
  // the address it is going to.
  if (state_ != State::kCloud || !showing_ || paused_ || lost_ || connecting_ ||
      bringing_back_ || poll_failures_ || !Focused()) {
    ShowDialog();  // The drawing page has closed it.
    return;
  }
  if (*kind == "beforeunload" && !accept) {
    hold_until_ = base::TimeTicks();  // The cloud page stays where it is.
  }
  if (accept) {
    NoteAction();
  }
  base::DictValue params;
  params.Set("dialogId", dialog_id);
  params.Set("accept", accept);
  if (accept && *kind == "prompt") {
    params.Set("text", text.substr(0, 1024));
  }
  SendOnce("page.viewer_dialog", std::move(params), std::nullopt,
           base::BindOnce(
               [](CloudTabHelper* self, const std::string& id, int attempt,
                  CloudSession::Reply reply) {
                 const std::string* open = self->dialog_.FindString("dialogId");
                 if (!reply.applied() && open && *open == id) {
                   self->ShowDialog();
                 }
               },
               base::Unretained(this), dialog_id));
}

WEB_CONTENTS_USER_DATA_KEY_IMPL(CloudTabHelper);

}  // namespace cloud_chrome::cloud_tabs
