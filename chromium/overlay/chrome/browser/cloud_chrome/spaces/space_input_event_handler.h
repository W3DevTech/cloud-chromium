// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_INPUT_EVENT_HANDLER_H_
#define CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_INPUT_EVENT_HANDLER_H_

#include <memory>

#include "base/callback_list.h"
#include "base/memory/raw_ptr.h"
#include "ui/events/event_handler.h"

class BrowserWindowInterface;

namespace aura {
class Window;
}

namespace cloud_chrome::spaces {

class SpaceControlLeaseRegistry;
class SpaceInputGate;
class SpaceRegistry;

// Classifies an Aura target within one desktop browser window. A page target
// is a WebContents native view or one of its descendants; every other target
// in the browser root is browser chrome, including the sidebar.
class SpaceInputEventTargetResolver {
 public:
  enum class TargetKind {
    kOutsideBrowserWindow,
    kBrowserChrome,
    kPageContent,
  };

  explicit SpaceInputEventTargetResolver(
      BrowserWindowInterface* browser_window);
  SpaceInputEventTargetResolver(const SpaceInputEventTargetResolver&) = delete;
  SpaceInputEventTargetResolver& operator=(
      const SpaceInputEventTargetResolver&) = delete;
  ~SpaceInputEventTargetResolver();

  void Reset();
  TargetKind Resolve(aura::Window* target) const;

 private:
  raw_ptr<BrowserWindowInterface> browser_window_ = nullptr;
  raw_ptr<aura::Window> native_window_ = nullptr;
};

// Linux-only bridge between Aura's trusted pre-target event phase and the
// product-level SpaceInputGate. This is intentionally a human-input blocker,
// not an agent authorization mechanism: agent commands must still carry the
// explicit principal/epoch/runtime-generation fencing used by SpaceInputGate.
class SpaceInputEventHandler : public ui::EventHandler {
 public:
  SpaceInputEventHandler(BrowserWindowInterface* browser_window,
                         const SpaceRegistry* registry,
                         const SpaceControlLeaseRegistry* leases);
  SpaceInputEventHandler(const SpaceInputEventHandler&) = delete;
  SpaceInputEventHandler& operator=(const SpaceInputEventHandler&) = delete;
  ~SpaceInputEventHandler() override;

  // Verifies the observer attached to a live native browser window.
  bool is_attached_for_testing() const { return native_window_ != nullptr; }

  // ui::EventHandler:
  void OnEvent(ui::Event* event) override;

 private:
  void OnBrowserDidClose(BrowserWindowInterface* browser_window);
  bool IsPageInputEvent(const ui::Event& event) const;

  raw_ptr<BrowserWindowInterface> browser_window_ = nullptr;
  raw_ptr<aura::Window> native_window_ = nullptr;
  SpaceInputEventTargetResolver target_resolver_;
  std::unique_ptr<SpaceInputGate> owned_input_gate_;
  std::unique_ptr<base::CallbackListSubscription>
      browser_close_subscription_;
};

}  // namespace cloud_chrome::spaces

#endif  // CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_INPUT_EVENT_HANDLER_H_
