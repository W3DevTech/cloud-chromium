// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/views/cloud_chrome/command_bar_host.h"

#include <algorithm>
#include <utility>

#include "base/functional/bind.h"
#include "base/task/single_thread_task_runner.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_service.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/webui/cloud_chrome_command_bar/command_bar_ui.h"
#include "chrome/browser/ui/webui/top_chrome/webui_contents_wrapper.h"
#include "chrome/grit/generated_resources.h"
#include "components/tabs/public/tab_interface.h"
#include "content/public/browser/web_contents.h"
#include "ui/accessibility/ax_enums.mojom.h"
#include "ui/base/base_window.h"
#include "ui/base/l10n/l10n_util.h"
#include "ui/views/bubble/bubble_border.h"
#include "ui/views/focus/focus_manager.h"
#include "ui/views/widget/widget_delegate.h"
#include "url/gurl.h"

namespace cloud_chrome::views_ui {

// static
gfx::Rect CommandBarHost::ComputeAnchorRect(const gfx::Rect& window_bounds) {
  // FLOAT centers the bubble on the rectangle, so pick the rectangle's center
  // so that the bubble's TOP edge sits about a sixth of the way down the window
  // (but never above the window's top edge). A one-pixel-high band keeps the
  // vertical center unambiguous.
  const int top_offset =
      std::max(0, std::min(window_bounds.height() / 6,
                           window_bounds.height() - kBarHeight));
  const int center_y = window_bounds.y() + top_offset + kBarHeight / 2;
  return gfx::Rect(window_bounds.x(), center_y, window_bounds.width(), 1);
}

CommandBarHost::CommandBarHost(BrowserWindowInterface* browser,
                               command_bar::CommandBarService* service)
    : browser_(browser), service_(service) {}

CommandBarHost::~CommandBarHost() {
  // Closing here is the teardown path: the owner has already detached this
  // host from the service, so no further service call is made.
  manager_observation_.Reset();
  widget_observation_.Reset();
  bubble_manager_.reset();
  retired_managers_.clear();
}

views::Widget* CommandBarHost::GetBrowserWidget() const {
  ui::BaseWindow* window = browser_->GetWindow();
  gfx::NativeWindow native_window =
      window ? window->GetNativeWindow() : gfx::NativeWindow();
  return native_window ? views::Widget::GetWidgetForNativeWindow(native_window)
                       : nullptr;
}

bool CommandBarHost::Show() {
  if (bubble_manager_) {
    // A bar is already presented; the service focuses instead of showing. A
    // bubble that is closing has already been retired in OnWidgetClosing, so
    // this is never a bar the user has just dismissed.
    return false;
  }
  ui::BaseWindow* window = browser_->GetWindow();
  views::Widget* browser_widget = GetBrowserWidget();
  if (!window || !browser_widget) {
    return false;
  }

  // Remember where focus was so a dismissal can put it back.
  views::FocusManager* focus_manager = browser_widget->GetFocusManager();
  previously_focused_.SetView(focus_manager ? focus_manager->GetFocusedView()
                                            : nullptr);

  // A new manager, and so a new page and handler, for every show.
  bubble_manager_ = WebUIBubbleManager::Create<CloudChromeCommandBarUI>(
      browser_, GURL(kCloudChromeCommandBarURL),
      IDS_CLOUD_CHROME_COMMAND_BAR_TITLE, /*force_load_on_create=*/false);
  manager_observation_.Observe(bubble_manager_.get());
  // The bubble stays hidden until the page calls PageHandler.ShowUI() (see
  // CloudChromeCommandBarUI::ShowUI): the contents are not preloaded.
  if (!bubble_manager_->ShowBubble(ComputeAnchorRect(window->GetBounds()),
                                   views::BubbleBorder::FLOAT)) {
    manager_observation_.Reset();
    bubble_manager_.reset();
    return false;
  }
  return true;
}

void CommandBarHost::Hide() {
  // Closes without a reason: the service asked, because an action ran or the
  // window is going away, and the action owns focus.
  if (bubble_manager_) {
    bubble_manager_->CloseBubble();
  }
}

void CommandBarHost::Focus() {
  if (!bubble_manager_) {
    return;
  }
  if (views::Widget* widget = bubble_manager_->GetBubbleWidget()) {
    widget->Activate();
  }
  if (WebUIContentsWrapper* wrapper = bubble_manager_->GetContentsWrapper()) {
    wrapper->web_contents()->Focus();
  }
}

bool CommandBarHost::IsShowing() const {
  return bubble_manager_ && bubble_manager_->GetBubbleWidget();
}

void CommandBarHost::BeforeBubbleWidgetShowed(views::Widget* widget) {
  // The stock bubble reports an empty title and the alert-dialog role.
  if (views::WidgetDelegate* delegate = widget->widget_delegate()) {
    delegate->SetAccessibleTitle(
        l10n_util::GetStringUTF16(IDS_CLOUD_CHROME_COMMAND_BAR_TITLE));
    delegate->SetAccessibleWindowRole(ax::mojom::Role::kDialog);
  }
  widget_observation_.Reset();
  widget_observation_.Observe(widget);
}

void CommandBarHost::OnWidgetClosing(views::Widget* widget) {
  // Esc closes through WebUIContentsWrapper::CloseUI with
  // kCloseButtonClicked. Blur closes with kLostFocus (someone else has focus,
  // leave it alone) and a service-initiated Hide() has kUnspecified.
  const bool dismissed_with_escape =
      widget->closed_reason() == views::Widget::ClosedReason::kCloseButtonClicked;
  if (dismissed_with_escape) {
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&CommandBarHost::RestoreFocus,
                                  weak_factory_.GetWeakPtr()));
  }
  // Retire the manager (and its 30 second page cache) now rather than keep it
  // for the next show: the widget's native close finishes on a later task, and
  // a Show() in that gap must get a fresh bubble, not find this one and do
  // nothing. The manager is only moved, never destroyed from inside its own
  // widget's notification; it is destroyed after the widget is gone.
  if (bubble_manager_) {
    manager_observation_.Reset();
    retired_managers_.push_back(std::move(bubble_manager_));
  }
  // The bar closed itself (Esc, blur); the service resets and tells the page.
  // Idempotent when the service is what closed it.
  service_->NotifyHostClosed();
}

void CommandBarHost::OnWidgetDestroyed(views::Widget* widget) {
  widget_observation_.Reset();
  if (!retired_managers_.empty()) {
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&CommandBarHost::DestroyRetiredManagers,
                                  weak_factory_.GetWeakPtr()));
  }
}

void CommandBarHost::DestroyRetiredManagers() {
  retired_managers_.clear();
}

void CommandBarHost::RestoreFocus() {
  views::Widget* browser_widget = GetBrowserWidget();
  views::View* view = previously_focused_.view();
  if (view && browser_widget && view->GetWidget() == browser_widget) {
    view->RequestFocus();
    return;
  }
  // The previous view is gone: fall back to the page.
  if (tabs::TabInterface* tab = browser_->GetActiveTabInterface()) {
    tab->GetContents()->Focus();
  }
}

}  // namespace cloud_chrome::views_ui
