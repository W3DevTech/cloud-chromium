// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/spaces/space_input_event_handler_mac.h"

#include <memory>

#include "base/functional/bind.h"
#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"
#include "chrome/browser/cloud_chrome/spaces/space_input_gate.h"
#include "chrome/browser/cloud_chrome/spaces/space_registry.h"
#include "chrome/browser/tab_list/tab_list_interface.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "components/tabs/public/tab_interface.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/render_widget_host_view.h"
#include "ui/base/base_window.h"
#include "ui/events/event.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/view_utils.h"
#include "ui/views/widget/widget.h"
#include "ui/views/cocoa/native_widget_mac_event_monitor.h"
#include "ui/views/cocoa/native_widget_mac_ns_window_host.h"

namespace cloud_chrome::spaces {

namespace {

bool IsSupportedHumanInput(const ui::Event& event) {
  return event.IsKeyEvent() || event.IsMouseEvent() || event.IsScrollEvent() ||
         event.IsTouchEvent() || event.IsGestureEvent();
}

bool IsPageFocused(BrowserWindowInterface* browser_window) {
  if (!browser_window) {
    return false;
  }

  TabListInterface* tab_list = TabListInterface::From(browser_window);
  if (!tab_list) {
    return false;
  }
  for (tabs::TabInterface* tab : tab_list->GetAllTabs()) {
    content::WebContents* contents = tab ? tab->GetContents() : nullptr;
    auto* render_view = contents ? contents->GetRenderWidgetHostView() : nullptr;
    if (render_view && render_view->HasFocus()) {
      return true;
    }
  }
  return false;
}

bool IsPageHitTarget(BrowserWindowInterface* browser_window,
                     const ui::Event& event) {
  if (!browser_window) {
    return false;
  }

  const ui::LocatedEvent* located_event =
      ui::LocatedEvent::FromIfValid(&event);
  BrowserView* browser_view =
      BrowserView::GetBrowserViewForBrowser(browser_window);
  ::views::Widget* widget = browser_view ? browser_view->GetWidget() : nullptr;
  ::views::View* root_view = widget ? widget->GetRootView() : nullptr;
  if (!located_event || !root_view) {
    return false;
  }

  // The event arrives over remote Cocoa's UI mojom. Its ui::Event survives the
  // IPC hop, but NSEvent itself does not. Hit-test the serialized root-view
  // location and match the native view hosted by the active WebContents.
  ::views::View* hit_view =
      root_view->GetEventHandlerForPoint(located_event->root_location());
  if (!::views::IsViewClass<::views::NativeViewHost>(hit_view)) {
    return false;
  }
  auto* native_view_host = static_cast<::views::NativeViewHost*>(hit_view);
  TabListInterface* tab_list = TabListInterface::From(browser_window);
  if (!tab_list) {
    return false;
  }
  for (tabs::TabInterface* tab : tab_list->GetAllTabs()) {
    content::WebContents* contents = tab ? tab->GetContents() : nullptr;
    if (contents && native_view_host->native_view() ==
                        contents->GetNativeView()) {
      return true;
    }
  }
  return false;
}

}  // namespace

SpaceInputEventHandlerMac::SpaceInputEventHandlerMac(
    BrowserWindowInterface* browser_window,
    const SpaceRegistry* registry,
    const SpaceControlLeaseRegistry* leases)
    : browser_window_(browser_window),
      owned_input_gate_(std::make_unique<SpaceInputGate>(registry, leases)) {
  if (!browser_window_ || !browser_window_->GetWindow()) {
    return;
  }

  auto* native_host = ::views::NativeWidgetMacNSWindowHost::GetFromNativeWindow(
      browser_window_->GetWindow()->GetNativeWindow());
  if (!native_host) {
    return;
  }

  event_monitor_ = native_host->AddEventMonitor(this);
  browser_close_subscription_ = std::make_unique<base::CallbackListSubscription>(
      browser_window_->RegisterBrowserDidClose(base::BindRepeating(
          &SpaceInputEventHandlerMac::OnBrowserDidClose,
          base::Unretained(this))));
}

SpaceInputEventHandlerMac::~SpaceInputEventHandlerMac() {
  browser_close_subscription_.reset();
  event_monitor_.reset();
}

void SpaceInputEventHandlerMac::NativeWidgetMacEventMonitorOnEvent(
    ui::Event* event,
    bool target_is_this_window,
    bool* event_handled) {
  if (!event || !event_handled || *event_handled || !target_is_this_window ||
      !browser_window_ || !event_monitor_ || !owned_input_gate_ ||
      !event->cancelable() || !IsSupportedHumanInput(*event)) {
    return;
  }

  bool targets_page = false;
  if (event->IsKeyEvent()) {
    targets_page = IsPageFocused(browser_window_);
  } else if (event->IsLocatedEvent()) {
    targets_page = IsPageHitTarget(browser_window_, *event);
  }
  if (!targets_page ||
      owned_input_gate_->CheckHumanInput(browser_window_) !=
          SpaceInputGate::Decision::kAgentOwnsSpace) {
    return;
  }

  *event_handled = true;
}

void SpaceInputEventHandlerMac::OnBrowserDidClose(
    BrowserWindowInterface* browser_window) {
  if (browser_window != browser_window_) {
    return;
  }
  browser_close_subscription_.reset();
  event_monitor_.reset();
  browser_window_ = nullptr;
}

}  // namespace cloud_chrome::spaces
