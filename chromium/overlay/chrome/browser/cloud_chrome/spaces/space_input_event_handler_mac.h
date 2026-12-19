// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_INPUT_EVENT_HANDLER_MAC_H_
#define CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_INPUT_EVENT_HANDLER_MAC_H_

#include <memory>

#include "base/callback_list.h"
#include "base/memory/raw_ptr.h"
#include "ui/views/cocoa/native_widget_mac_event_monitor.h"

class BrowserWindowInterface;

namespace ui {
class Event;
}  // namespace ui

namespace cloud_chrome::spaces {

class SpaceControlLeaseRegistry;
class SpaceInputGate;
class SpaceRegistry;

// Mac Cocoa bridge for human input gating. The event monitor is attached to
// one browser window and classifies its native responder/hit-test target so
// page input is blocked without consuming the sidebar or other windows.
class SpaceInputEventHandlerMac final
    : public ::views::NativeWidgetMacEventMonitor::Client {
 public:
  SpaceInputEventHandlerMac(BrowserWindowInterface* browser_window,
                            const SpaceRegistry* registry,
                            const SpaceControlLeaseRegistry* leases);
  SpaceInputEventHandlerMac(const SpaceInputEventHandlerMac&) = delete;
  SpaceInputEventHandlerMac& operator=(const SpaceInputEventHandlerMac&) =
      delete;
  ~SpaceInputEventHandlerMac();

  bool is_attached_for_testing() const { return event_monitor_ != nullptr; }

  // ::views::NativeWidgetMacEventMonitor::Client:
  void NativeWidgetMacEventMonitorOnEvent(ui::Event* event,
                                          bool target_is_this_window,
                                          bool* event_handled) override;

 private:
  void OnBrowserDidClose(BrowserWindowInterface* browser_window);

  raw_ptr<BrowserWindowInterface> browser_window_ = nullptr;
  std::unique_ptr<::views::NativeWidgetMacEventMonitor> event_monitor_;
  std::unique_ptr<SpaceInputGate> owned_input_gate_;
  std::unique_ptr<base::CallbackListSubscription>
      browser_close_subscription_;
};

}  // namespace cloud_chrome::spaces

#endif  // CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_INPUT_EVENT_HANDLER_MAC_H_
