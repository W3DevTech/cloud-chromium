// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/views/cloud_chrome/agent_notice_controller.h"

#include <algorithm>
#include <set>
#include <utility>

#include "base/functional/bind.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_notices.h"
#include "chrome/browser/cloud_chrome/agent_control/control_view.h"
#include "chrome/browser/cloud_chrome/local_agent/agent_sign_in.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_service.h"
#include "chrome/browser/cloud_chrome/spaces/space_window_switcher.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/views/cloud_chrome/agent_notice_view.h"
#include "chrome/browser/ui/views/cloud_chrome/agent_secret_card_view.h"
#include "ui/color/color_id.h"
#include "ui/compositor/layer.h"
#include "ui/gfx/geometry/rect_conversions.h"
#include "ui/gfx/geometry/rect_f.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/background.h"
#include "ui/views/border.h"
#include "ui/views/controls/label.h"
#include "ui/views/controls/button/button.h"
#include "ui/views/view.h"
#include "ui/views/view_class_properties.h"
#include "ui/views/view_utils.h"
#include "ui/views/widget/widget.h"

namespace cloud_chrome::views {

namespace {

constexpr int kEdge = 8;
constexpr int kBelowToolbar = 8;
constexpr int kBetween = 6;
// How far the secure card reaches into the Spaces button, to be joined to it.
constexpr int kJoined = 2;

// A name as a notice shows it.
std::u16string Clean(const std::u16string& text) {
  return agent_control::SanitizeDisplayText(base::UTF16ToUTF8(text), 80);
}

// The name of the person's profile in `path`; empty for none.
std::u16string ProfileName(const base::FilePath& path) {
  ProfileManager* manager = g_browser_process->profile_manager();
  if (path.empty() || !manager) {
    return std::u16string();
  }
  const ProfileAttributesEntry* entry =
      manager->GetProfileAttributesStorage().GetProfileAttributesWithPath(path);
  return entry ? Clean(entry->GetName()) : std::u16string();
}

}  // namespace

AgentNoticeController::Delegate::Delegate() = default;
AgentNoticeController::Delegate::Delegate(const Delegate&) = default;
AgentNoticeController::Delegate::~Delegate() = default;

AgentNoticeController::AgentNoticeController(
    ::views::View* host,
    BrowserWindowInterface* browser,
    agent_control::AgentNotices* notices,
    spaces::SpaceWindowSwitcher* switcher,
    Delegate delegate)
    : host_(host),
      browser_(browser),
      notices_(notices),
      switcher_(switcher),
      delegate_(std::move(delegate)) {
  host_observation_.Observe(host_);
  subscription_ = notices_->RegisterOnChanged(base::BindRepeating(
      &AgentNoticeController::ScheduleUpdate, base::Unretained(this)));
  if (local_agent::AgentSignIn* sign_in = SignIn()) {
    asks_subscription_ = sign_in->AttachCard(base::BindRepeating(
        &AgentNoticeController::ScheduleUpdate, base::Unretained(this)));
  }
  AttachWidget();
  ScheduleUpdate();
}

AgentNoticeController::~AgentNoticeController() {
  subscription_ = {};
  asks_subscription_ = {};
  if (secret_) {
    secret_->Clear();
  }
}

// static
local_agent::AgentSignIn* AgentNoticeController::SignIn() {
  local_agent::LocalAgentService* service =
      local_agent::LocalAgentService::Get();
  return service ? &service->sign_in() : nullptr;
}

void AgentNoticeController::ScheduleUpdate() {
  if (update_scheduled_) {
    return;
  }
  update_scheduled_ = true;
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(&AgentNoticeController::Update,
                                weak_factory_.GetWeakPtr()));
}

void AgentNoticeController::AttachWidget() {
  if (::views::Widget* widget = host_ ? host_->GetWidget() : nullptr;
      widget && !widget_observation_.IsObserving()) {
    widget_observation_.Observe(widget);
  }
}

bool AgentNoticeController::IsOnScreen() const {
  const ::views::Widget* widget = host_->GetWidget();
  return widget && widget->IsVisible() && !widget->IsMinimized();
}

AgentNoticeRow AgentNoticeController::RowFor(
    const agent_control::PersonNeed& need) const {
  AgentNoticeRow row;
  row.space_id = need.space_id;
  row.name = Clean(switcher_->GetName(need.window));
  row.profile = need.shared_profile.empty() ? u"Empty profile"
                                            : ProfileName(need.shared_profile);
  row.reason = need.reason;
  row.waits_to_continue =
      need.kind == agent_control::PersonNeed::Kind::kContinue;
  return row;
}

void AgentNoticeController::Update() {
  update_scheduled_ = false;
  if (!host_) {
    return;
  }
  AttachWidget();
  const bool on_screen = IsOnScreen();
  UpdateDot();
  UpdateSecretCard(on_screen);
  UpdateCard(on_screen);
  UpdateStartNotice(on_screen);
  Place();
  RaiseNotices();
}

void AgentNoticeController::UpdateCard(bool on_screen) {
  std::vector<AgentNoticeRow> rows;
  for (const agent_control::PersonNeed& need : notices_->Cards(browser_)) {
    rows.push_back(RowFor(need));
  }
  const bool show = !rows.empty() && on_screen &&
                    !delegate_.overview_open.Run() &&
                    !delegate_.page_fullscreen.Run();
  if (!card_) {
    if (!show) {
      return;
    }
    AgentNoticeCardView::Callbacks callbacks;
    callbacks.open = base::BindRepeating(&AgentNoticeController::Open,
                                         base::Unretained(this));
    callbacks.dismiss = base::BindRepeating(&AgentNoticeController::Dismiss,
                                            base::Unretained(this));
    callbacks.show_all = delegate_.show_overview;
    card_ = host_->AddChildView(
        std::make_unique<AgentNoticeCardView>(std::move(callbacks)));
    card_->SetProperty(::views::kViewIgnoredByLayoutKey, true);
    card_->SetVisible(false);
  }
  if (!rows.empty()) {
    card_->SetRows(rows);
  }
  card_->SetVisible(show);
  if (!show) {
    return;
  }
  for (const AgentNoticeRow& row : rows) {
    if (notices_->TakeAnnouncement(row.space_id)) {
      Announce(AgentNoticeCardView::Announcement(row), /*alert=*/true);
    }
  }
}

void AgentNoticeController::UpdateSecretCard(bool on_screen) {
  local_agent::AgentSignIn* sign_in = SignIn();
  const local_agent::SecretAsk* ask =
      sign_in ? sign_in->CurrentAsk() : nullptr;
  // Only in the window the person has before them, also while it shows the
  // agent's own Space; never in a hidden one. What was typed goes with the
  // question and with the window.
  if (!ask || switcher_->visible_space() != browser_) {
    RemoveSecretCard();
    RemoveSecretNotice();
    return;
  }
  if (!on_screen) {
    if (secret_) {
      secret_->SetVisible(false);
      SetButtonLit(false);
    }
    return;
  }
  const bool overview = delegate_.overview_open.Run();
  // A page can draw a toolbar and a card of its own while it fills the screen:
  // fields exist only while ours are really drawn.
  ::views::View* toolbar = delegate_.toolbar.Run();
  ::views::View* button = delegate_.spaces_button.Run();
  const bool drawn = toolbar && toolbar->IsDrawn() && toolbar->height() > 0 &&
                     button && button->IsDrawn() && button->width() > 0;
  if (delegate_.page_fullscreen.Run()) {
    RemoveSecretCard();
    RemoveSecretNotice();
    return;
  }
  if (delegate_.window_fullscreen.Run() || !drawn) {
    const bool full_screen = delegate_.window_fullscreen.Run();
    RemoveSecretCard();
    if (!full_screen || overview) {
      RemoveSecretNotice();
      return;
    }
    if (!secret_notice_) {
      secret_notice_ =
          host_->AddChildView(CreateAgentSecretFullscreenNotice(ask->kind));
      secret_notice_->SetProperty(::views::kViewIgnoredByLayoutKey, true);
    }
    return;
  }
  RemoveSecretNotice();
  if (secret_ && (secret_->ask_id() != ask->id || secret_->kind() != ask->kind)) {
    RemoveSecretCard();
  }
  if (!secret_) {
    if (overview) {
      return;
    }
    CreateSecretCard(ask->id);
    ask = sign_in->CurrentAsk();
  }
  const std::vector<const local_agent::SecretAsk*> open = sign_in->OpenAsks();
  const size_t waiting =
      std::ranges::count_if(open, [&](const local_agent::SecretAsk* other) {
        return !other->later && other->id != ask->id;
      });
  secret_->Update(*ask, waiting);
  secret_->SetVisible(!overview);
  SetButtonLit(!overview);
  if (!overview && sign_in->TakeAnnouncement(ask->id)) {
    const std::u16string text = AgentSecretCardView::Announcement(*ask);
    announcements_.push_back(text);
    secret_->GetViewAccessibility().AnnounceAlert(text);
  }
}

void AgentNoticeController::CreateSecretCard(const std::string& ask_id) {
  local_agent::AgentSignIn* sign_in = SignIn();
  const local_agent::SecretAsk* ask = sign_in->CurrentAsk();
  // Each acts on this one question, whatever is current by then.
  AgentSecretCardView::Callbacks callbacks;
  callbacks.answer = base::BindRepeating(
      [](const std::string& id, const std::u16string& username,
         const std::u16string& password, bool save) {
        if (local_agent::AgentSignIn* sign_in = SignIn()) {
          sign_in->Answer(id, username, password, save);
        }
      },
      ask_id);
  callbacks.use_other = base::BindRepeating(
      [](const std::string& id, const std::string& login_id) {
        if (local_agent::AgentSignIn* sign_in = SignIn()) {
          sign_in->UseOtherLogin(id, login_id);
        }
      },
      ask_id);
  auto act = [&](void (local_agent::AgentSignIn::*method)(const std::string&)) {
    return base::BindRepeating(
        [](void (local_agent::AgentSignIn::*method)(const std::string&),
           const std::string& id) {
          if (local_agent::AgentSignIn* sign_in = SignIn()) {
            (sign_in->*method)(id);
          }
        },
        method, ask_id);
  };
  callbacks.use_another = act(&local_agent::AgentSignIn::UseAnother);
  callbacks.unlock = act(&local_agent::AgentSignIn::Unlock);
  callbacks.decline = act(&local_agent::AgentSignIn::Decline);
  callbacks.put_away = act(&local_agent::AgentSignIn::PutAway);
  callbacks.next = base::BindRepeating(
      [](const std::string& id) {
        local_agent::AgentSignIn* sign_in = SignIn();
        if (!sign_in) {
          return;
        }
        // The one after this, round to the oldest.
        std::vector<std::string> ids;
        for (const local_agent::SecretAsk* open : sign_in->OpenAsks()) {
          if (!open->later) {
            ids.push_back(open->id);
          }
        }
        const auto at = std::ranges::find(ids, id);
        if (at != ids.end() && ids.size() > 1) {
          sign_in->BringUp(at + 1 == ids.end() ? ids.front() : *(at + 1));
        }
      },
      ask_id);
  callbacks.saved_elsewhere = base::BindRepeating(
      [](const std::string& id, const std::u16string& password) {
        local_agent::AgentSignIn* sign_in = SignIn();
        return sign_in ? sign_in->SavedElsewhere(id, password)
                       : std::u16string();
      },
      ask_id);
  auto card =
      std::make_unique<AgentSecretCardView>(*ask, std::move(callbacks));
  card->SetProperty(::views::kViewIgnoredByLayoutKey, true);
  card->SetVisible(false);
  secret_ = host_->AddChildView(std::move(card));
}

void AgentNoticeController::RemoveSecretCard() {
  SetButtonLit(false);
  if (!secret_) {
    return;
  }
  const bool had_focus =
      secret_->GetFocusManager() &&
      secret_->Contains(secret_->GetFocusManager()->GetFocusedView());
  const std::string ask_id = secret_->ask_id();
  secret_->Clear();
  host_->RemoveChildViewT(std::exchange(secret_, nullptr));
  if (SignIn() && SignIn()->Approved(ask_id) &&
      switcher_->visible_space() == browser_) {
    if (!approval_notice_) {
      auto label = std::make_unique<::views::Label>(
          u"Approved once. Check agent activity for the result.");
      label->SetMultiLine(true);
      label->SetPaintToLayer();
      label->layer()->SetFillsBoundsOpaquely(false);
      label->SetBackground(::views::CreateRoundedRectBackground(
          ui::kColorSysPrimaryContainer, 12));
      label->SetEnabledColor(ui::kColorSysOnPrimaryContainer);
      label->SetBorder(::views::CreateEmptyBorder(gfx::Insets(12)));
      label->SetProperty(::views::kViewIgnoredByLayoutKey, true);
      approval_notice_ = host_->AddChildView(std::move(label));
      approval_notice_->GetViewAccessibility().AnnounceAlert(u"Approved once");
    }
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, base::BindOnce(
            [](base::WeakPtr<AgentNoticeController> self, unsigned generation) {
              if (self && self->approval_notice_ &&
                  self->approval_generation_ == generation) {
                self->host_->RemoveChildViewT(
                    std::exchange(self->approval_notice_, nullptr));
                self->ScheduleUpdate();
              }
            }, weak_factory_.GetWeakPtr(), ++approval_generation_),
        base::Seconds(5));
  }
  // In a window that is left there is nothing to type into.
  if (!had_focus || switcher_->visible_space() != browser_) {
    return;
  }
  // The keyboard goes back to the page only when the person closed the card.
  // Anything else happens at a moment the agent or a page chooses, while a
  // password may be half typed.
  local_agent::AgentSignIn* sign_in = SignIn();
  if (sign_in && sign_in->ClosedByPerson(ask_id)) {
    delegate_.focus_page.Run();
    return;
  }
  const bool open =
      sign_in && std::ranges::contains(sign_in->OpenAsks(), ask_id,
                                       &local_agent::SecretAsk::id);
  if (!open) {
    ShowSecretEnded(
        u"The agent no longer needs this. What you typed was cleared.");
  }
  // Otherwise, as in the person's own full screen, keys go nowhere until they
  // click.
}

void AgentNoticeController::ShowSecretEnded(const std::u16string& text) {
  RemoveSecretEnded(/*focus_page=*/false);
  auto ended = std::make_unique<AgentSecretEndedView>(
      text, base::BindRepeating(
                [](base::WeakPtr<AgentNoticeController> self, bool focus) {
                  // Not from inside the view's own event.
                  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
                      FROM_HERE,
                      base::BindOnce(&AgentNoticeController::RemoveSecretEnded,
                                     self, focus));
                },
                weak_factory_.GetWeakPtr()));
  ended->SetProperty(::views::kViewIgnoredByLayoutKey, true);
  secret_ended_ = host_->AddChildView(std::move(ended));
  secret_ended_->RequestFocus();
  announcements_.push_back(text);
  secret_ended_->GetViewAccessibility().AnnounceAlert(text);
  ScheduleUpdate();
}

void AgentNoticeController::RemoveSecretEnded(bool focus_page) {
  if (!secret_ended_ || !host_) {
    return;
  }
  host_->RemoveChildViewT(std::exchange(secret_ended_, nullptr));
  if (focus_page) {
    delegate_.focus_page.Run();
  }
}

void AgentNoticeController::RemoveSecretNotice() {
  if (secret_notice_) {
    host_->RemoveChildViewT(std::exchange(secret_notice_, nullptr));
  }
}

void AgentNoticeController::SetButtonLit(bool lit) {
  auto* button =
      ::views::AsViewClass<::views::Button>(delegate_.spaces_button.Run());
  if (!button || lit == button_lit_) {
    return;
  }
  button_lit_ = lit;
  if (lit && !button_observation_.IsObserving()) {
    button_observation_.Observe(button);
  }
  PaintButton(button, lit);
}

// static
void AgentNoticeController::PaintButton(::views::View* button, bool lit) {
  // Painted, not an ink drop: that one is faint enough to be missed.
  button->SetBackground(lit ? ::views::CreateRoundedRectBackground(
                                  ui::kColorSysNeutralContainer,
                                  button->height() / 2)
                            : nullptr);
}

// The button drops its background when its colours change.
void AgentNoticeController::OnViewThemeChanged(::views::View* observed_view) {
  if (button_lit_ && observed_view == button_observation_.GetSource()) {
    PaintButton(observed_view, true);
  }
}

void AgentNoticeController::UpdateStartNotice(bool on_screen) {
  std::vector<agent_control::StartedSpace> line = notices_->StartLine(browser_);
  if (!line.empty() && (!on_screen || delegate_.page_fullscreen.Run() ||
                        delegate_.window_fullscreen.Run())) {
    // Dropped, not saved for later.
    notices_->DropStartLine();
    line.clear();
  }
  if (line.empty()) {
    if (start_) {
      // Fades when its time is over; goes at once when it left this window.
      start_->Hide(notices_->StartLine(browser_).empty() && on_screen &&
                   !delegate_.overview_open.Run());
    }
    return;
  }
  if (delegate_.overview_open.Run()) {
    if (start_) {
      start_->Hide(/*animate=*/false);
    }
    return;
  }
  if (!start_) {
    start_ = host_->AddChildView(std::make_unique<AgentStartNoticeView>());
    start_->SetProperty(::views::kViewIgnoredByLayoutKey, true);
  }
  const base::FilePath profile = line.front().shared_profile;
  const bool one_profile =
      std::ranges::all_of(line, [&](const agent_control::StartedSpace& space) {
        return space.shared_profile == profile;
      });
  const std::u16string profile_name =
      one_profile ? ProfileName(profile) : std::u16string();
  std::u16string text;
  if (line.size() == 1) {
    text = base::StrCat(
        {line.front().continued ? u"Agent continued \"" : u"Agent started \"",
         u"\u2068", Clean(switcher_->GetName(line.front().window)),
         u"\u2069\""});
  } else {
    text = base::NumberToString16(line.size()) + u" agents started";
  }
  start_->Show(text, profile_name);
  if (notices_->TakeStartAnnouncement()) {
    Announce(profile_name.empty()
                 ? text
                 : base::StrCat({text, u" in profile ", profile_name}),
             /*alert=*/false);
  }
}

void AgentNoticeController::UpdateDot() {
  auto* button =
      ::views::AsViewClass<::views::Button>(delegate_.spaces_button.Run());
  if (!button) {
    return;
  }
  // The Spaces that need the person: the needs-you ones, and those whose
  // question was put away.
  std::set<std::string> spaces;
  for (const agent_control::PersonNeed& need : notices_->Dots(browser_)) {
    spaces.insert(need.space_id);
  }
  if (local_agent::AgentSignIn* sign_in = SignIn();
      sign_in && switcher_->visible_space() == browser_) {
    for (const local_agent::SecretAsk* ask : sign_in->OpenAsks()) {
      if (ask->later) {
        spaces.insert(ask->space_id);
      }
    }
  }
  const size_t count = spaces.size();
  if (!dot_) {
    if (!count) {
      return;
    }
    dot_ = button->AddChildView(CreateSpacesAttentionDot());
  }
  dot_->SetVisible(count > 0);
  std::u16string label = u"Spaces";
  if (count == 1) {
    label += u", 1 agent needs you";
  } else if (count > 1) {
    label = base::StrCat(
        {label, u", ", base::NumberToString16(count), u" agents need you"});
  }
  button->SetTooltipText(label);
  button->GetViewAccessibility().SetName(label);
}

void AgentNoticeController::Place() {
  const bool card = card_ && card_->GetVisible();
  const bool start = start_ && start_->GetVisible();
  const bool secret = secret_ && secret_->GetVisible();
  if (!host_ ||
      (!card && !start && !secret && !secret_notice_ && !approval_notice_ && !secret_ended_)) {
    return;
  }
  // Under the toolbar, ending where the Spaces button ends; in the top end
  // corner while the toolbar is hidden.
  int top = kEdge;
  int end = host_->width() - kEdge;
  ::views::View* toolbar = delegate_.toolbar.Run();
  if (toolbar && toolbar->IsDrawn() && toolbar->height() > 0) {
    auto in_host = [&](::views::View* view) {
      gfx::RectF bounds(view->GetLocalBounds());
      ::views::View::ConvertRectToTarget(view, host_, &bounds);
      const gfx::Rect rect = gfx::ToEnclosingRect(bounds);
      // To the host's own coordinates, which right-to-left mirrors.
      return host_->GetMirroredRect(rect);
    };
    const gfx::Rect bar = in_host(toolbar);
    top = bar.bottom() + kBelowToolbar;
    ::views::View* button = delegate_.spaces_button.Run();
    end =
        button && button->GetVisible() ? in_host(button).right() : bar.right();
  }
  // The secure card starts at the Spaces button, over the toolbar, where a
  // page cannot draw; the others go below it.
  if (secret) {
    ::views::View* button = delegate_.spaces_button.Run();
    gfx::RectF bounds(button->GetLocalBounds());
    ::views::View::ConvertRectToTarget(button, host_, &bounds);
    const gfx::Rect anchor =
        host_->GetMirroredRect(gfx::ToEnclosingRect(bounds));
    const int width = std::max(
        0,
        std::min(AgentSecretCardView::kWidth, host_->width() - 2 * kEdge));
    const int right = std::clamp(anchor.right(), kEdge + width,
                                 std::max(kEdge + width,
                                          host_->width() - kEdge));
    const int y = anchor.bottom() - kJoined;
    const int height = std::min(secret_->FullHeight(width),
                                std::max(0, host_->height() - y - kEdge));
    secret_->SetBounds(right - width, y, width, height);
    top = std::max(top, y + height + kBetween);
  }
  const int max_width = std::max(
      0, std::min(AgentNoticeCardView::kWidth, host_->width() - 2 * kEdge));
  end = std::clamp(end, std::min(kEdge + max_width, host_->width() - kEdge),
                   std::max(0, host_->width() - kEdge));
  if (!find_bar_bounds_.IsEmpty()) {
    const gfx::Rect find_bar = host_->GetMirroredRect(
        ::views::View::ConvertRectFromScreen(host_, find_bar_bounds_));
    if (find_bar.x() < end && find_bar.right() > end - max_width) {
      top = std::max(top, find_bar.bottom() + kBetween);
    }
  }
  if (secret_notice_) {
    const gfx::Size size = secret_notice_->GetPreferredSize();
    const int width = std::min(size.width(), max_width);
    const int height = secret_notice_->GetHeightForWidth(width);
    secret_notice_->SetBounds(end - width, top, width, height);
    top += height + kBetween;
  }
  if (approval_notice_) {
    const int height = approval_notice_->GetHeightForWidth(max_width);
    approval_notice_->SetBounds(end - max_width, top, max_width, height);
    top += height + kBetween;
  }
  if (secret_ended_) {
    const int width = std::min(AgentSecretEndedView::kWidth, max_width);
    const int height = secret_ended_->GetHeightForWidth(width);
    secret_ended_->SetBounds(end - width, top, width, height);
    top += height + kBetween;
  }
  if (card) {
    const int height = card_->GetHeightForWidth(max_width);
    card_->SetBounds(end - max_width, top, max_width, height);
    top += height + kBetween;
  }
  if (start) {
    const gfx::Size size = start_->GetPreferredSize();
    const int width = std::min(size.width(), max_width);
    start_->SetBounds(end - width, top, width, size.height());
  }
}

void AgentNoticeController::SetFindBarBounds(const gfx::Rect& bounds) {
  if (bounds == find_bar_bounds_) {
    return;
  }
  find_bar_bounds_ = bounds;
  Place();
}

void AgentNoticeController::RaiseNotices() {
  // Above the page and the agent control overlay, which may have been added
  // after them. The overview hides them while it is open.
  for (::views::View* view : {static_cast<::views::View*>(card_.get()),
                              static_cast<::views::View*>(start_.get()),
                              static_cast<::views::View*>(secret_notice_.get()),
                              approval_notice_.get(),
                              static_cast<::views::View*>(secret_ended_.get()),
                              static_cast<::views::View*>(secret_.get())}) {
    if (view && view->GetVisible()) {
      host_->ReorderChildView(view, host_->children().size());
    }
  }
}

void AgentNoticeController::Announce(const std::u16string& text, bool alert) {
  announcements_.push_back(text);
  if (alert) {
    card_->GetViewAccessibility().AnnounceAlert(text);
  } else {
    start_->GetViewAccessibility().AnnouncePolitely(text);
  }
}

void AgentNoticeController::Open(const std::string& space_id) {
  for (const agent_control::PersonNeed& need : notices_->Cards(browser_)) {
    if (need.space_id == space_id) {
      switcher_->SwitchTo(need.window);
      return;
    }
  }
}

void AgentNoticeController::Dismiss() {
  const bool had_focus =
      card_ && card_->GetFocusManager() &&
      card_->Contains(card_->GetFocusManager()->GetFocusedView());
  for (const agent_control::PersonNeed& need : notices_->Cards(browser_)) {
    notices_->MarkSeen(need.space_id);
  }
  // Escape through the pane has given focus back already.
  if (had_focus) {
    delegate_.focus_page.Run();
  }
}

AgentNoticeCardView* AgentNoticeController::card_for_testing() const {
  return card_ && card_->GetVisible() ? card_.get() : nullptr;
}

AgentStartNoticeView* AgentNoticeController::start_notice_for_testing() const {
  return start_ && start_->showing() ? start_.get() : nullptr;
}

::views::View* AgentNoticeController::accessible_pane() const {
  return card_ && card_->GetVisible() ? card_.get() : nullptr;
}

::views::View* AgentNoticeController::secure_pane() const {
  return secret_ && secret_->GetVisible() ? secret_.get() : nullptr;
}

bool AgentNoticeController::FocusNewSecretCard() {
  if (!secure_pane() || focused_ask_ == secret_->ask_id()) {
    return false;
  }
  focused_ask_ = secret_->ask_id();
  const ::views::FocusManager* focus = secret_->GetFocusManager();
  // Clicked into already: then F6 leaves it.
  return focus && !secret_->Contains(focus->GetFocusedView()) &&
         secret_->SetPaneFocusAndFocusDefault();
}

AgentSecretCardView* AgentNoticeController::secret_card_for_testing() const {
  return secret_ && secret_->GetVisible() ? secret_.get() : nullptr;
}

::views::View* AgentNoticeController::secret_notice_for_testing() const {
  return secret_notice_;
}

AgentSecretEndedView* AgentNoticeController::secret_ended_for_testing() const {
  return secret_ended_;
}

void AgentNoticeController::OnViewBoundsChanged(::views::View* observed_view) {
  ScheduleUpdate();
}

void AgentNoticeController::OnChildViewAdded(::views::View* observed_view,
                                             ::views::View* child) {
  // Ours are told apart by where they are kept, which is set after they are
  // added: their classes are compared too.
  if (observed_view == host_ && child != card_ && child != start_ &&
      child != secret_ && child != secret_notice_ && child != secret_ended_ &&
      !::views::IsViewClass<AgentSecretCardView>(child) &&
      !::views::IsViewClass<AgentSecretEndedView>(child)) {
    ScheduleUpdate();
  }
}

void AgentNoticeController::OnViewAddedToWidget(::views::View* observed_view) {
  AttachWidget();
  ScheduleUpdate();
}

void AgentNoticeController::OnViewIsDeleting(::views::View* observed_view) {
  if (observed_view != host_) {
    button_observation_.Reset();
    button_lit_ = false;
    return;
  }
  button_observation_.Reset();
  subscription_ = {};
  asks_subscription_ = {};
  card_ = nullptr;
  start_ = nullptr;
  dot_ = nullptr;
  secret_ = nullptr;
  secret_notice_ = nullptr;
  approval_notice_ = nullptr;
  secret_ended_ = nullptr;
  host_observation_.Reset();
  widget_observation_.Reset();
  host_ = nullptr;
}

void AgentNoticeController::OnWidgetVisibilityChanged(::views::Widget* widget,
                                                      bool visible) {
  ScheduleUpdate();
}

void AgentNoticeController::OnWidgetShowStateChanged(::views::Widget* widget) {
  ScheduleUpdate();
}

void AgentNoticeController::OnWidgetDestroying(::views::Widget* widget) {
  widget_observation_.Reset();
}

}  // namespace cloud_chrome::views
