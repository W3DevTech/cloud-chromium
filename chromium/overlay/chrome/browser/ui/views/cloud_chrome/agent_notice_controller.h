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

namespace cloud_chrome::local_agent {
class AgentSignIn;
}  // namespace cloud_chrome::local_agent

namespace cloud_chrome::views {

class AgentNoticeCardView;
class AgentSecretCardView;
class AgentSecretEndedView;
class AgentStartNoticeView;
struct AgentNoticeRow;

// Owned by a BrowserView. Draws in its window what AgentNotices says for it:
// the card and the start line under the Spaces button, and the dot on it; and
// the secure card of AgentSignIn, joined to that button. All are child views of
// the window, so they take no focus and raise nothing.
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
  // The same for the secure card.
  ::views::View* secure_pane() const;
  // Gives the secure card the keyboard, once for each question. Afterwards F6
  // goes through the panes as always. False when there is nothing to do.
  bool FocusNewSecretCard();
  // The secure card while it is shown, else null. The same for what stands in
  // its place in full screen.
  // As if no window had a place for the card.
  void DetachSecretCardForTesting() { asks_subscription_ = {}; }
  AgentSecretCardView* secret_card_for_testing() const;
  ::views::View* secret_notice_for_testing() const;
  AgentSecretEndedView* secret_ended_for_testing() const;
  const std::vector<std::u16string>& announcements_for_testing() const {
    return announcements_;
  }

  // views::ViewObserver:
  void OnViewBoundsChanged(::views::View* observed_view) override;
  void OnChildViewAdded(::views::View* observed_view,
                        ::views::View* child) override;
  void OnViewAddedToWidget(::views::View* observed_view) override;
  void OnViewIsDeleting(::views::View* observed_view) override;
  void OnViewThemeChanged(::views::View* observed_view) override;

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
  void UpdateSecretCard(bool on_screen);
  void CreateSecretCard(const std::string& ask_id);
  void RemoveSecretCard();
  void RemoveSecretNotice();
  // See AgentSecretEndedView.
  void ShowSecretEnded(const std::u16string& text);
  void RemoveSecretEnded(bool focus_page);
  void SetButtonLit(bool lit);
  static void PaintButton(::views::View* button, bool lit);
  // The sign-in questions, while the local agent connection runs.
  static local_agent::AgentSignIn* SignIn();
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
  raw_ptr<AgentSecretCardView> secret_ = nullptr;
  raw_ptr<::views::View> secret_notice_ = nullptr;
  raw_ptr<::views::View> approval_notice_ = nullptr;
  unsigned approval_generation_ = 0;
  raw_ptr<AgentSecretEndedView> secret_ended_ = nullptr;
  bool button_lit_ = false;
  // The last question F6 went to by itself.
  std::string focused_ask_;
  base::ScopedObservation<::views::View, ::views::ViewObserver>
      button_observation_{this};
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
  // Holding it is what makes the browser ask the person at all.
  base::CallbackListSubscription asks_subscription_;
  base::WeakPtrFactory<AgentNoticeController> weak_factory_{this};
};

}  // namespace cloud_chrome::views

#endif  // CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_AGENT_NOTICE_CONTROLLER_H_
