// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/views/cloud_chrome/agent_notice_controller.h"

#include <algorithm>
#include <utility>

#include "base/functional/bind.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_notices.h"
#include "chrome/browser/cloud_chrome/agent_control/control_view.h"
#include "chrome/browser/cloud_chrome/spaces/space_window_switcher.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/views/cloud_chrome/agent_notice_view.h"
#include "ui/gfx/geometry/rect_conversions.h"
#include "ui/gfx/geometry/rect_f.h"
#include "ui/views/accessibility/view_accessibility.h"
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
  AttachWidget();
  ScheduleUpdate();
}

AgentNoticeController::~AgentNoticeController() {
  subscription_ = {};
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
  const size_t count = notices_->Dots(browser_).size();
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
  if (!host_ || (!card && !start)) {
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
                              static_cast<::views::View*>(start_.get())}) {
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

void AgentNoticeController::OnViewBoundsChanged(::views::View* observed_view) {
  ScheduleUpdate();
}

void AgentNoticeController::OnChildViewAdded(::views::View* observed_view,
                                             ::views::View* child) {
  if (observed_view == host_ && child != card_ && child != start_) {
    ScheduleUpdate();
  }
}

void AgentNoticeController::OnViewAddedToWidget(::views::View* observed_view) {
  AttachWidget();
  ScheduleUpdate();
}

void AgentNoticeController::OnViewIsDeleting(::views::View* observed_view) {
  subscription_ = {};
  card_ = nullptr;
  start_ = nullptr;
  dot_ = nullptr;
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
