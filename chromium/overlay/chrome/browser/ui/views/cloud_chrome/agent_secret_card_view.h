// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_AGENT_SECRET_CARD_VIEW_H_
#define CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_AGENT_SECRET_CARD_VIEW_H_

#include <memory>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "chrome/browser/cloud_chrome/local_agent/agent_sign_in.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/events/event_handler.h"
#include "ui/views/accessible_pane_view.h"
#include "ui/views/controls/textfield/textfield_controller.h"
#include "ui/views/focus/focus_manager.h"
#include "ui/views/input_event_activation_protector.h"
#include "ui/views/view_decoration.h"

namespace views {
class BoxLayoutView;
class Checkbox;
class ImageButton;
class Label;
class LabelButton;
class ScrollView;
class Textfield;
}  // namespace views

namespace cloud_chrome::views {

// The secure card: what the person types for an agent, in browser UI that no
// page reaches. It is made for one question and never rebuilt, so that
// half-typed text stays while facts arrive and other agents come and go. It
// takes the keyboard only by a click or F6: until then nothing in it can be
// focused, so that neither Tab from the page nor anything else lands in it.
class AgentSecretCardView : public ::views::AccessiblePaneView,
                            public ::views::TextfieldController {
  METADATA_HEADER(AgentSecretCardView, ::views::AccessiblePaneView)

 public:
  static constexpr int kWidth = 360;

  struct Callbacks {
    Callbacks();
    Callbacks(const Callbacks&);
    ~Callbacks();

    // For a code, `password` is the code.
    base::RepeatingCallback<void(const std::u16string& username,
                                 const std::u16string& password,
                                 bool save)>
        answer;
    base::RepeatingCallback<void(const std::string& login_id)> use_other;
    base::RepeatingClosure use_another;
    base::RepeatingClosure unlock;
    base::RepeatingClosure decline;
    base::RepeatingClosure put_away;
    // "1 more waiting".
    base::RepeatingClosure next;
    // The host of another site the typed password is saved for, or empty.
    base::RepeatingCallback<std::u16string(const std::u16string&)>
        saved_elsewhere;
  };

  AgentSecretCardView(const local_agent::SecretAsk& ask, Callbacks callbacks);
  AgentSecretCardView(const AgentSecretCardView&) = delete;
  AgentSecretCardView& operator=(const AgentSecretCardView&) = delete;
  ~AgentSecretCardView() override;

  local_agent::SecretAsk::Kind kind() const { return kind_; }
  const std::string& ask_id() const { return ask_id_; }
  // The facts, which may come later, and how many others wait.
  void Update(const local_agent::SecretAsk& ask, size_t waiting);
  // Empties the fields, before the card goes.
  void Clear();
  // The height at `width` with nothing scrolled.
  int FullHeight(int width) const;
  // Said once to screen readers.
  static std::u16string Announcement(const local_agent::SecretAsk& ask);

  // All words on the card that are shown, top to bottom.
  std::vector<std::u16string> TextsForTesting() const;
  ::views::Textfield* username_field_for_testing() const { return username_; }
  // The password, or the code.
  ::views::Textfield* secret_field_for_testing() const { return secret_; }
  ::views::Checkbox* save_tick_for_testing() const { return save_; }
  ::views::LabelButton* fill_button_for_testing() const { return fill_; }
  ::views::LabelButton* decline_button_for_testing() const { return decline_; }
  ::views::LabelButton* show_button_for_testing() const { return show_; }
  ::views::LabelButton* more_button_for_testing() const { return more_; }
  ::views::ImageButton* close_button_for_testing() const { return close_; }
  std::vector<::views::LabelButton*> other_buttons_for_testing() const;
  ::views::InputEventActivationProtector& protector_for_testing() {
    return protector_;
  }

  // views::AccessiblePaneView:
  bool SetPaneFocusAndFocusDefault() override;
  ::views::View* GetDefaultFocusableChild() override;
  bool AcceleratorPressed(const ui::Accelerator& accelerator) override;
  bool CanHandleAccelerators() const override;
  void AddedToWidget() override;
  void RemovedFromWidget() override;
  void VisibilityChanged(::views::View* starting_from, bool visible) override;
  void OnBoundsChanged(const gfx::Rect& previous_bounds) override;

  // views::TextfieldController:
  bool HandleKeyEvent(::views::Textfield* sender,
                      const ui::KeyEvent& event) override;
  void ContentsChanged(::views::Textfield* sender,
                       const std::u16string& new_contents) override;

 private:
  // Takes what the card's controls may do with the keyboard away again when
  // the focus leaves the card.
  class FocusWatcher : public ::views::FocusChangeListener {
   public:
    explicit FocusWatcher(AgentSecretCardView* card) : card_(card) {}
    void OnDidChangeFocus(::views::View* focused_before,
                          ::views::View* focused_now) override;

   private:
    raw_ptr<AgentSecretCardView> card_;
  };

  // Gives the controls the keyboard when one is pressed, before it asks for
  // the focus.
  class PressWatcher : public ui::EventHandler {
   public:
    explicit PressWatcher(AgentSecretCardView* card) : card_(card) {}
    void OnMouseEvent(ui::MouseEvent* event) override;
    void OnGestureEvent(ui::GestureEvent* event) override;

   private:
    raw_ptr<AgentSecretCardView> card_;
  };

  void Build(const local_agent::SecretAsk& ask);
  void SetTakesKeyboard(bool takes);
  bool HasFocusInside() const;
  // Refills the texts that follow what is typed or ticked.
  void Refresh();
  std::u16string Secret() const;
  bool CanFill() const;
  // A press that came right after the card appeared or moved does nothing.
  bool Allowed(const ui::Event& event);
  void Submit();
  void ToggleShown();
  base::RepeatingCallback<void(const ui::Event&)> Press(
      base::RepeatingClosure action);

  const std::string ask_id_;
  const local_agent::SecretAsk::Kind kind_;
  const std::u16string site_;
  const bool username_only_;
  const std::u16string profile_name_;
  const std::u16string known_username_;
  const std::vector<std::u16string> saved_usernames_;
  const int code_boxes_;
  Callbacks callbacks_;

  raw_ptr<::views::ScrollView> scroll_ = nullptr;
  // Below what scrolls, so that both buttons are always in sight.
  raw_ptr<::views::BoxLayoutView> buttons_ = nullptr;
  raw_ptr<::views::BoxLayoutView> content_ = nullptr;
  raw_ptr<::views::Label> new_site_ = nullptr;
  raw_ptr<::views::Label> elsewhere_ = nullptr;
  raw_ptr<::views::Label> limit_ = nullptr;
  raw_ptr<::views::Textfield> username_ = nullptr;
  raw_ptr<::views::Textfield> secret_ = nullptr;
  raw_ptr<::views::Checkbox> save_ = nullptr;
  raw_ptr<::views::LabelButton> show_ = nullptr;
  raw_ptr<::views::LabelButton> fill_ = nullptr;
  raw_ptr<::views::LabelButton> decline_ = nullptr;
  raw_ptr<::views::LabelButton> more_ = nullptr;
  raw_ptr<::views::ImageButton> close_ = nullptr;
  std::vector<raw_ptr<::views::LabelButton>> others_;
  // Every control, to give and take the keyboard.
  std::vector<raw_ptr<::views::View>> controls_;

  ::views::InputEventActivationProtector protector_;
  FocusWatcher focus_watcher_{this};
  PressWatcher press_watcher_{this};
  raw_ptr<::views::FocusManager> focus_manager_ = nullptr;
  std::unique_ptr<::views::ViewDecoration> shadow_;
};

// What stays where the card was when it goes while the person types in it, not
// by their doing. It has the keyboard and drops every key, so that the rest of
// a password reaches no page, until Escape or a click.
class AgentSecretEndedView : public ::views::View,
                             public ::views::FocusChangeListener {
  METADATA_HEADER(AgentSecretEndedView, ::views::View)

 public:
  static constexpr int kWidth = 320;

  // `closed` runs once, with whether the keyboard should go back to the page:
  // not when the person has put it elsewhere already.
  AgentSecretEndedView(const std::u16string& text,
                       base::RepeatingCallback<void(bool)> closed);
  ~AgentSecretEndedView() override;

  const std::u16string& text() const { return text_; }

  // views::View:
  bool OnKeyPressed(const ui::KeyEvent& event) override;
  bool OnMousePressed(const ui::MouseEvent& event) override;
  void OnGestureEvent(ui::GestureEvent* event) override;
  bool SkipDefaultKeyEventProcessing(const ui::KeyEvent& event) override;
  void AddedToWidget() override;
  void RemovedFromWidget() override;

  // views::FocusChangeListener:
  void OnDidChangeFocus(::views::View* focused_before,
                        ::views::View* focused_now) override;

 private:
  const std::u16string text_;
  const base::RepeatingCallback<void(bool)> closed_;
  raw_ptr<::views::FocusManager> focus_manager_ = nullptr;
};

// In the person's own full screen, where no field is shown: words only.
std::unique_ptr<::views::View> CreateAgentSecretFullscreenNotice(
    local_agent::SecretAsk::Kind kind);

}  // namespace cloud_chrome::views

#endif  // CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_AGENT_SECRET_CARD_VIEW_H_
