// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_AGENT_NOTICE_CONTROLLER_H_
#define CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_AGENT_NOTICE_CONTROLLER_H_

#include <string>
#include <vector>

#include "base/callback_list.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/view_observer.h"
#include "ui/views/widget/widget_observer.h"

class BrowserWindowInterface;

namespace views {
class View;
class Widget;
}  // namespace views

namespace cloud_chrome::agent_control {
class AgentNotices;
struct PersonNeed;
}  // namespace cloud_chrome::agent_control

namespace cloud_chrome::spaces {
class SpaceWindowSwitcher;
}

namespace cloud_chrome::views {

class AgentNoticeCardView;
class AgentStartNoticeView;
struct AgentNoticeRow;

// Owned by a BrowserView. Draws in its window what AgentNotices says for it:
// the card and the start line under the Spaces button, and the dot on it. All
// are child views of the window, so they take no focus and raise nothing.
class AgentNoticeController : public ::views::ViewObserver,
                              public ::views::WidgetObserver {
 public:
  // What only the window knows.
  struct Delegate {
    Delegate();
    Delegate(const Delegate&);
    ~Delegate();

    // Null while the window has none.
    base::RepeatingCallback<::views::View*()> spaces_button;
    base::RepeatingCallback<::views::View*()> toolbar;
    // A page fills the screen (a video), or the window does (F11).
    base::RepeatingCallback<bool()> page_fullscreen;
    base::RepeatingCallback<bool()> window_fullscreen;
    base::RepeatingCallback<bool()> overview_open;
    base::RepeatingClosure show_overview;
    base::RepeatingClosure focus_page;
  };

  // `host` is the window's root content view. `notices` and `switcher` outlive
  // the controller.
  AgentNoticeController(::views::View* host,
                        BrowserWindowInterface* browser,
                        agent_control::AgentNotices* notices,
                        spaces::SpaceWindowSwitcher* switcher,
                        Delegate delegate);
  AgentNoticeController(const AgentNoticeController&) = delete;
  AgentNoticeController& operator=(const AgentNoticeController&) = delete;
  ~AgentNoticeController() override;

  // Re-reads everything, soon: the caller may be one of the views.
  void ScheduleUpdate();
  void Update();
  // Moves the notices after a layout.
  void Place();
  // The find bar hangs where the notices do, which then go below it. In
  // screen coordinates; empty while it is hidden.
  void SetFindBarBounds(const gfx::Rect& bounds);

  // The card while it is shown, else null. The same for the start line.
  AgentNoticeCardView* card_for_testing() const;
  AgentStartNoticeView* start_notice_for_testing() const;
  ::views::View* dot_for_testing() const { return dot_; }
  // The card, for F6; null while it is hidden.
  ::views::View* accessible_pane() const;
  const std::vector<std::u16string>& announcements_for_testing() const {
    return announcements_;
  }

  // views::ViewObserver:
  void OnViewBoundsChanged(::views::View* observed_view) override;
  void OnChildViewAdded(::views::View* observed_view,
                        ::views::View* child) override;
  void OnViewAddedToWidget(::views::View* observed_view) override;
  void OnViewIsDeleting(::views::View* observed_view) override;

  // views::WidgetObserver:
  void OnWidgetVisibilityChanged(::views::Widget* widget,
                                 bool visible) override;
  void OnWidgetShowStateChanged(::views::Widget* widget) override;
  void OnWidgetDestroying(::views::Widget* widget) override;

 private:
  void AttachWidget();
  bool IsOnScreen() const;
  AgentNoticeRow RowFor(const agent_control::PersonNeed& need) const;
  void UpdateCard(bool on_screen);
  void UpdateStartNotice(bool on_screen);
  void UpdateDot();
  void RaiseNotices();
  void Announce(const std::u16string& text, bool alert);

  void Open(const std::string& space_id);
  void Dismiss();

  raw_ptr<::views::View> host_;
  raw_ptr<BrowserWindowInterface> browser_;
  raw_ptr<agent_control::AgentNotices> notices_;
  raw_ptr<spaces::SpaceWindowSwitcher> switcher_;
  Delegate delegate_;
  raw_ptr<AgentNoticeCardView> card_ = nullptr;
  raw_ptr<AgentStartNoticeView> start_ = nullptr;
  raw_ptr<::views::View> dot_ = nullptr;
  gfx::Rect find_bar_bounds_;
  bool update_scheduled_ = false;
  std::vector<std::u16string> announcements_;
  base::ScopedObservation<::views::View, ::views::ViewObserver>
      host_observation_{this};
  base::ScopedObservation<::views::Widget, ::views::WidgetObserver>
      widget_observation_{this};
  base::CallbackListSubscription subscription_;
  base::WeakPtrFactory<AgentNoticeController> weak_factory_{this};
};

}  // namespace cloud_chrome::views

#endif  // CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_AGENT_NOTICE_CONTROLLER_H_
