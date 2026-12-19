// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_AGENT_CONTROL_WINDOW_CONTROLLER_H_
#define CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_AGENT_CONTROL_WINDOW_CONTROLLER_H_

#include <memory>

#include "base/callback_list.h"
#include "base/memory/raw_ptr.h"
#include "base/scoped_observation.h"
#include "base/timer/timer.h"
#include "build/build_config.h"
#include "ui/base/accelerators/accelerator.h"
#include "ui/views/view_observer.h"
#include "ui/views/widget/widget_observer.h"

class BrowserWindowInterface;

namespace views {
class View;
class Widget;
}  // namespace views

namespace cloud_chrome::agent_control {
class AgentControlService;
class AgentControlSession;
}  // namespace cloud_chrome::agent_control

namespace cloud_chrome::views {

class AgentControlOverlayView;

// What the person's keyboard does for agent control. Takeover has two doors
// only: the bar's button and this shortcut. Never a click on the page.
bool IsTakeOverShortcut(const ui::Accelerator& accelerator);
ui::Accelerator TakeOverAccelerator();

// Owned by a BrowserView. Shows the agent control overlay (glow, cursor, bar)
// in its window while the Space that the window shows has an agent session, and
// removes it again; windows of other Spaces keep no overlay at all. It also
// tells the session whether the window is visible and uncovered (the agent is
// never held up for a window nobody sees), takes the shortcut, and keeps the
// overlay's size in step with the window.
class AgentControlWindowController : public ::views::ViewObserver,
                                     public ::views::WidgetObserver,
                                     public ui::AcceleratorTarget {
 public:
  // `host` is the window's root content view (the BrowserView); the overlay is
  // its last child. `service` outlives the controller.
  AgentControlWindowController(::views::View* host,
                               BrowserWindowInterface* browser,
                               agent_control::AgentControlService* service);
  AgentControlWindowController(const AgentControlWindowController&) = delete;
  AgentControlWindowController& operator=(const AgentControlWindowController&) =
      delete;
  ~AgentControlWindowController() override;

  AgentControlOverlayView* overlay() { return overlay_.get(); }
  agent_control::AgentControlSession* session();

  // The shortcut, from the aura pre-target handler or the accelerator.
  // Returns true when the key was taken.
  bool HandleTakeOverShortcut();

  // Re-reads the window's visibility (also runs on a timer while the glow is
  // on, because covering a window sends no view event).
  void UpdateWatching();

  // Test seam: writes what the overlay shows to the service's test geometry
  // file (only when the browser runs with the test configuration).
  void WriteTestGeometry();

  // views::ViewObserver:
  void OnViewBoundsChanged(::views::View* observed_view) override;
  void OnViewAddedToWidget(::views::View* observed_view) override;
  void OnViewRemovedFromWidget(::views::View* observed_view) override;
  void OnViewIsDeleting(::views::View* observed_view) override;

  // views::WidgetObserver:
  void OnWidgetVisibilityChanged(::views::Widget* widget, bool visible) override;
  void OnWidgetShowStateChanged(::views::Widget* widget) override;
  void OnWidgetActivationChanged(::views::Widget* widget, bool active) override;
  void OnWidgetDestroying(::views::Widget* widget) override;

  // ui::AcceleratorTarget:
  bool AcceleratorPressed(const ui::Accelerator& accelerator) override;
  bool CanHandleAccelerators() const override;

 private:
  class KeyHandler;

  void OnWindowSessionChanged(const void* window);
  void Rebuild();
  void RemoveOverlay();
  void AttachWidget();
  void DetachWidget();
  bool IsWatching() const;
  gfx::Rect ContentsRect() const;

  raw_ptr<::views::View> host_;
  raw_ptr<BrowserWindowInterface> browser_;
  raw_ptr<agent_control::AgentControlService> service_;
  raw_ptr<AgentControlOverlayView> overlay_ = nullptr;
  raw_ptr<agent_control::AgentControlSession> overlay_session_ = nullptr;
  raw_ptr<::views::Widget> widget_ = nullptr;
  base::ScopedObservation<::views::View, ::views::ViewObserver> host_observation_{
      this};
  base::ScopedObservation<::views::Widget, ::views::WidgetObserver>
      widget_observation_{this};
  base::CallbackListSubscription service_subscription_;
  base::RepeatingTimer watching_timer_;
  base::RepeatingTimer geometry_timer_;
  std::string last_geometry_;
  std::unique_ptr<KeyHandler> key_handler_;
  bool accelerator_registered_ = false;
  bool last_watching_ = false;
  bool last_reduced_motion_ = false;
};

}  // namespace cloud_chrome::views

#endif  // CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_AGENT_CONTROL_WINDOW_CONTROLLER_H_
