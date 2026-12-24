// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/views/cloud_chrome/agent_control_window_controller.h"

#include <utility>

#include "base/files/file_path.h"
#include "base/files/important_file_writer.h"
#include "base/functional/bind.h"
#include "base/json/json_writer.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/thread_pool.h"
#include "base/values.h"
#include "base/logging.h"
#include "build/build_config.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_control_service.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_control_session.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/views/cloud_chrome/agent_control_overlay_view.h"
#include "chrome/browser/ui/views/cloud_chrome/analytics_prompt.h"
#include "components/tabs/public/tab_interface.h"
#include "content/public/browser/web_contents.h"
#include "ui/events/event.h"
#include "ui/events/event_handler.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/animation/animation.h"
#include "ui/views/focus/focus_manager.h"
#include "ui/views/controls/button/md_text_button.h"
#include "ui/views/controls/label.h"
#include "ui/views/view.h"
#include "ui/views/widget/widget.h"

#if defined(USE_AURA)
#include "ui/aura/window.h"
#endif

namespace cloud_chrome::views {

namespace {

constexpr int kShortcutModifierMask =
    ui::EF_CONTROL_DOWN | ui::EF_SHIFT_DOWN | ui::EF_ALT_DOWN |
    ui::EF_COMMAND_DOWN;
#if BUILDFLAG(IS_MAC)
constexpr int kShortcutModifiers = ui::EF_COMMAND_DOWN | ui::EF_SHIFT_DOWN;
#else
constexpr int kShortcutModifiers = ui::EF_CONTROL_DOWN | ui::EF_SHIFT_DOWN;
#endif
constexpr base::TimeDelta kWatchingInterval = base::Seconds(1);

}  // namespace

ui::Accelerator TakeOverAccelerator() {
  return ui::Accelerator(ui::VKEY_OEM_PERIOD, kShortcutModifiers);
}

bool IsTakeOverShortcut(const ui::Accelerator& accelerator) {
  return accelerator.key_code() == ui::VKEY_OEM_PERIOD &&
         (accelerator.modifiers() & kShortcutModifierMask) ==
             kShortcutModifiers;
}

// Sees every key event of the window before the page does (Aura), so a page
// cannot swallow the shortcut, and takes it away from the page: the page never
// sees it. This is the only keyboard way to take over besides the bar's button.
class AgentControlWindowController::KeyHandler : public ui::EventHandler {
 public:
#if defined(USE_AURA)
  KeyHandler(AgentControlWindowController* owner, aura::Window* window)
      : owner_(owner), window_(window) {
    window_->AddPreTargetHandler(this);
  }
  ~KeyHandler() override { window_->RemovePreTargetHandler(this); }
#else
  explicit KeyHandler(AgentControlWindowController* owner) : owner_(owner) {}
  ~KeyHandler() override = default;
#endif

  void OnKeyEvent(ui::KeyEvent* event) override {
    if (!IsTakeOverShortcut(ui::Accelerator(*event)) || !owner_->session() ||
        owner_->session()->phase() == agent_control::Phase::kNone) {
      return;
    }
    event->SetHandled();
    event->StopPropagation();
    if (event->type() == ui::EventType::kKeyPressed && !event->is_repeat()) {
      owner_->HandleTakeOverShortcut();
    }
  }

 private:
  raw_ptr<AgentControlWindowController> owner_;
#if defined(USE_AURA)
  raw_ptr<aura::Window> window_;
#endif
};

AgentControlWindowController::AgentControlWindowController(
    ::views::View* host,
    BrowserWindowInterface* browser,
    agent_control::AgentControlService* service)
    : host_(host), browser_(browser), service_(service) {
  host_observation_.Observe(host_);
  service_subscription_ = service_->RegisterOnWindowChanged(base::BindRepeating(
      &AgentControlWindowController::OnWindowSessionChanged,
      base::Unretained(this)));
  if (host_->GetWidget()) {
    AttachWidget();
  }
  // A browser started for a test of the control view attaches its first window
  // to the Space named in its test configuration.
  if (browser_->GetType() == BrowserWindowInterface::TYPE_NORMAL) {
    service_->MaybeAttachTestWindow(browser_);
  }
  // Every normal window can ask the one question about usage statistics (a
  // no-op unless the prompt's feature is enabled, which it is not by default).
  AnalyticsPromptController::MaybeStart(browser_);
  Rebuild();
}

AgentControlWindowController::~AgentControlWindowController() {
  service_subscription_ = {};
  RemoveOverlay();
  DetachWidget();
}

agent_control::AgentControlSession* AgentControlWindowController::session() {
  return overlay_session_;
}

void AgentControlWindowController::OnWindowSessionChanged(const void* window) {
  if (window == static_cast<const void*>(browser_)) {
    Rebuild();
  }
}

void AgentControlWindowController::Rebuild() {
  agent_control::AgentControlSession* session =
      service_->GetSessionForWindow(browser_);
  if (session == overlay_session_) {
    return;
  }
  RemoveOverlay();
  if (!session) {
    return;
  }
  overlay_session_ = session;
  overlay_ = host_->AddChildView(std::make_unique<AgentControlOverlayView>(
      session,
      base::BindRepeating(&AgentControlWindowController::ContentsRect,
                          base::Unretained(this)),
      base::BindRepeating(&AgentControlWindowController::IsWatching,
                          base::Unretained(this))));
  overlay_->SetBoundsRect(host_->GetLocalBounds());
  last_watching_ = IsWatching();
  last_reduced_motion_ = gfx::Animation::PrefersReducedMotion();
  session->SetWindowState(this, last_watching_, last_reduced_motion_);
  watching_timer_.Start(
      FROM_HERE, kWatchingInterval,
      base::BindRepeating(&AgentControlWindowController::UpdateWatching,
                          base::Unretained(this)));
  if (!service_->test_geometry_path().empty()) {
    geometry_timer_.Start(
        FROM_HERE, base::Milliseconds(200),
        base::BindRepeating(&AgentControlWindowController::WriteTestGeometry,
                            base::Unretained(this)));
  }
}

void AgentControlWindowController::RemoveOverlay() {
  watching_timer_.Stop();
  geometry_timer_.Stop();
  if (overlay_session_) {
    overlay_session_->RemoveWindow(this);
    overlay_session_ = nullptr;
  }
  if (overlay_) {
    ::views::View* overlay = overlay_;
    overlay_ = nullptr;
    host_->RemoveChildViewT(overlay);
  }
}

void AgentControlWindowController::AttachWidget() {
  ::views::Widget* widget = host_->GetWidget();
  if (!widget || widget_ == widget) {
    return;
  }
  DetachWidget();
  widget_ = widget;
  widget_observation_.Observe(widget_);
  if (::views::FocusManager* focus_manager = widget_->GetFocusManager()) {
    focus_manager->RegisterAccelerator(TakeOverAccelerator(),
                                       ui::AcceleratorManager::kHighPriority,
                                       this);
    accelerator_registered_ = true;
  }
#if defined(USE_AURA)
  if (aura::Window* window = widget_->GetNativeWindow()) {
    key_handler_ = std::make_unique<KeyHandler>(this, window);
  }
#else
  key_handler_ = std::make_unique<KeyHandler>(this);
#endif
  UpdateWatching();
}

void AgentControlWindowController::DetachWidget() {
  key_handler_.reset();
  if (widget_ && accelerator_registered_) {
    if (::views::FocusManager* focus_manager = widget_->GetFocusManager()) {
      focus_manager->UnregisterAccelerator(TakeOverAccelerator(), this);
    }
  }
  accelerator_registered_ = false;
  widget_observation_.Reset();
  widget_ = nullptr;
}

bool AgentControlWindowController::IsWatching() const {
  if (!widget_ || !widget_->IsVisible() || widget_->IsMinimized()) {
    return false;
  }
#if defined(USE_AURA)
  if (aura::Window* window = widget_->GetNativeWindow()) {
    const auto state = window->GetOcclusionState();
    if (state == aura::Window::OcclusionState::OCCLUDED ||
        state == aura::Window::OcclusionState::HIDDEN) {
      return false;
    }
  }
#endif
  return true;
}

namespace {

base::DictValue RectDict(const gfx::Rect& rect) {
  base::DictValue dict;
  dict.Set("x", rect.x());
  dict.Set("y", rect.y());
  dict.Set("width", rect.width());
  dict.Set("height", rect.height());
  return dict;
}

base::DictValue ButtonDict(::views::MdTextButton* button) {
  base::DictValue dict = RectDict(button->GetBoundsInScreen());
  dict.Set("text", base::UTF16ToUTF8(button->GetText()));
  dict.Set("visible", button->GetVisible());
  dict.Set("enabled", button->GetEnabled());
  return dict;
}

}  // namespace

void AgentControlWindowController::WriteTestGeometry() {
  if (!overlay_ || !overlay_session_ || service_->test_geometry_path().empty()) {
    return;
  }
  base::DictValue root;
  root.Set("overlayVisible", overlay_->GetVisible());
  root.Set("glow", overlay_->glow()->glow_active());
  root.Set("watching", last_watching_);
  root.Set("phase", static_cast<int>(overlay_session_->phase()));
  if (::views::Widget* widget = host_->GetWidget()) {
    root.Set("window", RectDict(widget->GetWindowBoundsInScreen()));
  }
  tabs::TabInterface* tab = browser_->GetActiveTabInterface();
  if (content::WebContents* contents = tab ? tab->GetContents() : nullptr) {
    root.Set("contents", RectDict(contents->GetContainerBounds()));
  }
  AgentControlBarView* bar = overlay_->bar();
  root.Set("bar", RectDict(bar->GetBoundsInScreen()));
  root.Set("status", base::UTF16ToUTF8(bar->status_label()->GetText()));
  root.Set("detail", base::UTF16ToUTF8(bar->detail_label()->GetText()));
  root.Set("primary", ButtonDict(bar->primary_button()));
  root.Set("stop", ButtonDict(bar->stop_button()));
  base::DictValue cursor;
  cursor.Set("visible", overlay_->cursor()->GetVisible());
  if (auto target = overlay_->cursor_target_for_testing()) {
    gfx::Point tip(static_cast<int>(target->x()), static_cast<int>(target->y()));
    ::views::View::ConvertPointToScreen(overlay_, &tip);
    cursor.Set("x", tip.x());
    cursor.Set("y", tip.y());
  }
  cursor.Set("gliding", overlay_->cursor_gliding_for_testing());
  cursor.Set("label", base::UTF16ToUTF8(std::u16string(overlay_->chip()->text())));
  root.Set("cursor", std::move(cursor));
  std::string json;
  if (!base::JSONWriter::Write(root, &json) || json == last_geometry_) {
    return;
  }
  last_geometry_ = json;
  base::ThreadPool::PostTask(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::BEST_EFFORT},
      base::BindOnce(
          [](const base::FilePath& path, const std::string& data) {
            base::ImportantFileWriter::WriteFileAtomically(path, data);
          },
          service_->test_geometry_path(), std::move(json)));
}

gfx::Rect AgentControlWindowController::ContentsRect() const {
  if (!overlay_) {
    return gfx::Rect();
  }
  tabs::TabInterface* tab = browser_->GetActiveTabInterface();
  content::WebContents* contents = tab ? tab->GetContents() : nullptr;
  if (!contents) {
    return gfx::Rect();
  }
  const gfx::Rect screen = contents->GetContainerBounds();
  gfx::Point origin = screen.origin();
  ::views::View::ConvertPointFromScreen(overlay_, &origin);
  return gfx::Rect(origin, screen.size());
}

void AgentControlWindowController::UpdateWatching() {
  if (!overlay_session_) {
    return;
  }
  const bool watching = IsWatching();
  const bool reduced = gfx::Animation::PrefersReducedMotion();
  overlay_session_->SetWindowState(this, watching, reduced);
  if (overlay_ && (watching != last_watching_ || reduced != last_reduced_motion_)) {
    last_watching_ = watching;
    last_reduced_motion_ = reduced;
    overlay_->Refresh();
  }
}

bool AgentControlWindowController::HandleTakeOverShortcut() {
  return overlay_session_ && overlay_session_->ToggleTakeover();
}

void AgentControlWindowController::OnViewBoundsChanged(
    ::views::View* observed_view) {
  if (overlay_) {
    overlay_->SetBoundsRect(host_->GetLocalBounds());
  }
}

void AgentControlWindowController::OnViewAddedToWidget(
    ::views::View* observed_view) {
  AttachWidget();
}

void AgentControlWindowController::OnViewRemovedFromWidget(
    ::views::View* observed_view) {
  DetachWidget();
}

void AgentControlWindowController::OnViewIsDeleting(
    ::views::View* observed_view) {
  // The window's root view goes away: nothing of ours can stay on it.
  service_subscription_ = {};
  overlay_ = nullptr;
  if (overlay_session_) {
    overlay_session_->RemoveWindow(this);
    overlay_session_ = nullptr;
  }
  watching_timer_.Stop();
  DetachWidget();
  host_observation_.Reset();
}

void AgentControlWindowController::OnWidgetVisibilityChanged(
    ::views::Widget* widget,
    bool visible) {
  UpdateWatching();
}

void AgentControlWindowController::OnWidgetShowStateChanged(
    ::views::Widget* widget) {
  UpdateWatching();
}

void AgentControlWindowController::OnWidgetActivationChanged(
    ::views::Widget* widget,
    bool active) {
  UpdateWatching();
}

void AgentControlWindowController::OnWidgetDestroying(::views::Widget* widget) {
  DetachWidget();
  UpdateWatching();
}

bool AgentControlWindowController::AcceleratorPressed(
    const ui::Accelerator& accelerator) {
  return IsTakeOverShortcut(accelerator) && HandleTakeOverShortcut();
}

bool AgentControlWindowController::CanHandleAccelerators() const {
  return overlay_session_ &&
         overlay_session_->phase() != agent_control::Phase::kNone;
}

}  // namespace cloud_chrome::views
