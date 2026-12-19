// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_COMMAND_BAR_HOST_H_
#define CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_COMMAND_BAR_HOST_H_

#include <memory>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_host_interface.h"
#include "chrome/browser/ui/views/bubble/webui_bubble_manager.h"
#include "chrome/browser/ui/views/bubble/webui_bubble_manager_observer.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/view_tracker.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_observer.h"

class BrowserWindowInterface;

namespace cloud_chrome::command_bar {
class CommandBarService;
}  // namespace cloud_chrome::command_bar

namespace cloud_chrome::views_ui {

// The browser-owned views host of the command bar: a floating, centered,
// dismiss-on-blur bubble holding the command bar WebUI.
//
// One host serves one browser window. It talks to the window's
// CommandBarService only through CommandBarHostInterface (down) and
// NotifyHostClosed() (up).
//
// Fresh page per show. WebUIBubbleManager caches its WebUIContentsWrapper for
// 30 seconds after a close and reuses it, and its reset method is private, so a
// reused page could carry the previous show's DOM, input and toggle state. The
// host therefore creates a NEW WebUIBubbleManager for every Show() and retires
// it, with its cache, once the bubble widget is gone. The service additionally
// resets the page (Page.Reset) while it is still alive, and the page renders
// blank until the first snapshot of the new show.
//
// Placement uses BubbleBorder::FLOAT with a screen-space anchor rectangle: the
// bubble is centered on the rectangle. The page has a fixed size (see
// command_bar.css) so the input never moves as rows appear. Centering with a
// Rect anchor and FLOAT has no in-tree precedent and is unverified at runtime.
class CommandBarHost : public command_bar::CommandBarHostInterface,
                       public WebUIBubbleManagerObserver,
                       public views::WidgetObserver {
 public:
  // The fixed content size of the page. Must match --bar-width and
  // --bar-height in command_bar.css.
  static constexpr int kBarWidth = 640;
  static constexpr int kBarHeight = 420;

  // `service` must outlive this host or detach it first (the owner calls
  // service->SetHost(nullptr) before destroying either).
  CommandBarHost(BrowserWindowInterface* browser,
                 command_bar::CommandBarService* service);
  CommandBarHost(const CommandBarHost&) = delete;
  CommandBarHost& operator=(const CommandBarHost&) = delete;
  ~CommandBarHost() override;

  // The screen-space rectangle whose center the bubble is centered on, for a
  // browser window occupying `window_bounds`. The bubble's top edge lands about
  // a sixth of the way down the window, and the bar stays horizontally centered.
  static gfx::Rect ComputeAnchorRect(const gfx::Rect& window_bounds);

  // command_bar::CommandBarHostInterface:
  bool Show() override;
  void Hide() override;
  void Focus() override;
  bool IsShowing() const override;

  // WebUIBubbleManagerObserver:
  void BeforeBubbleWidgetShowed(views::Widget* widget) override;

  // views::WidgetObserver:
  void OnWidgetClosing(views::Widget* widget) override;
  void OnWidgetDestroyed(views::Widget* widget) override;

 private:
  views::Widget* GetBrowserWidget() const;
  // Puts focus back where it was before the bar opened. Only used when the
  // user dismissed the bar (Esc); never after an action, whose effect owns
  // focus.
  void RestoreFocus();
  void DestroyRetiredManagers();

  const raw_ptr<BrowserWindowInterface> browser_;
  const raw_ptr<command_bar::CommandBarService> service_;

  std::unique_ptr<WebUIBubbleManager> bubble_manager_;
  // Managers whose bubble is gone, destroyed on a later task so none is
  // destroyed from inside its own widget's notification.
  std::vector<std::unique_ptr<WebUIBubbleManager>> retired_managers_;

  // The view focused in the browser window before the bar opened.
  views::ViewTracker previously_focused_;

  base::ScopedObservation<WebUIBubbleManager, WebUIBubbleManagerObserver>
      manager_observation_{this};
  base::ScopedObservation<views::Widget, views::WidgetObserver>
      widget_observation_{this};

  base::WeakPtrFactory<CommandBarHost> weak_factory_{this};
};

}  // namespace cloud_chrome::views_ui

#endif  // CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_COMMAND_BAR_HOST_H_
