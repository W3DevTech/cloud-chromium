// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_AGENT_NOTICE_VIEW_H_
#define CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_AGENT_NOTICE_VIEW_H_

#include <memory>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/timer/timer.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/views/accessible_pane_view.h"
#include "ui/views/layout/box_layout_view.h"
#include "ui/views/view_decoration.h"

namespace views {
class Label;
class LabelButton;
}  // namespace views

namespace cloud_chrome::views {

// One Space in the needs-you card. The texts are already cleaned; `name` and
// `reason` are untrusted and only ever drawn as plain text after words of ours.
struct AgentNoticeRow {
  std::string space_id;
  std::u16string name;
  // The profile's name, or "Empty profile".
  std::u16string profile;
  // What the agent said; empty when it gave none.
  std::u16string reason;
  // A returning agent waits for Hand back.
  bool waits_to_continue = false;

  bool operator==(const AgentNoticeRow&) const = default;
};

// The card that says an agent needs the person: one Space, or up to three of
// several. It takes no focus by itself; F6 reaches it.
class AgentNoticeCardView : public ::views::AccessiblePaneView {
  METADATA_HEADER(AgentNoticeCardView, ::views::AccessiblePaneView)

 public:
  static constexpr int kWidth = 320;
  static constexpr size_t kMaxRows = 3;

  struct Callbacks {
    Callbacks();
    Callbacks(const Callbacks&);
    ~Callbacks();

    base::RepeatingCallback<void(const std::string& space_id)> open;
    base::RepeatingClosure dismiss;
    base::RepeatingClosure show_all;
  };

  explicit AgentNoticeCardView(Callbacks callbacks);
  AgentNoticeCardView(const AgentNoticeCardView&) = delete;
  AgentNoticeCardView& operator=(const AgentNoticeCardView&) = delete;
  ~AgentNoticeCardView() override;

  // Newest first. Rebuilds only when something changed, so focus stays.
  void SetRows(const std::vector<AgentNoticeRow>& rows);
  const std::vector<AgentNoticeRow>& rows() const { return rows_; }

  // What a screen reader is told about a Space that newly needs the person.
  static std::u16string Announcement(const AgentNoticeRow& row);

  // Testing accessors. Every text the card draws, top to bottom.
  std::vector<std::u16string> TextsForTesting() const;
  std::vector<::views::LabelButton*> open_buttons_for_testing() const;
  ::views::View* dismiss_button_for_testing() const { return dismiss_; }
  ::views::LabelButton* show_all_button_for_testing() const {
    return show_all_;
  }

  // views::AccessiblePaneView:
  bool AcceleratorPressed(const ui::Accelerator& accelerator) override;
  bool OnKeyPressed(const ui::KeyEvent& event) override;

 private:
  void Build();

  Callbacks callbacks_;
  std::vector<AgentNoticeRow> rows_;
  std::vector<raw_ptr<::views::LabelButton>> open_buttons_;
  raw_ptr<::views::View> dismiss_ = nullptr;
  raw_ptr<::views::LabelButton> show_all_ = nullptr;
  std::unique_ptr<::views::ViewDecoration> shadow_;
};

// The one line that says an agent started work. It takes neither focus nor the
// pointer, and fades in and out unless motion is reduced.
class AgentStartNoticeView : public ::views::BoxLayoutView {
  METADATA_HEADER(AgentStartNoticeView, ::views::BoxLayoutView)

 public:
  static constexpr int kMaxProfileWidth = 100;

  AgentStartNoticeView();
  AgentStartNoticeView(const AgentStartNoticeView&) = delete;
  AgentStartNoticeView& operator=(const AgentStartNoticeView&) = delete;
  ~AgentStartNoticeView() override;

  // An empty `profile` is not said.
  void Show(const std::u16string& text, const std::u16string& profile);
  void Hide(bool animate);
  // Shown and not on its way out.
  bool showing() const { return showing_; }

  ::views::Label* text_label() { return text_; }
  ::views::Label* profile_label() { return profile_; }

 private:
  void OnFadedOut();

  raw_ptr<::views::Label> text_ = nullptr;
  raw_ptr<::views::Label> profile_ = nullptr;
  bool showing_ = false;
  base::OneShotTimer fade_timer_;
};

// The dot on the Spaces button. It follows the size of the button it is added
// to and takes no events.
std::unique_ptr<::views::View> CreateSpacesAttentionDot();

}  // namespace cloud_chrome::views

#endif  // CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_AGENT_NOTICE_VIEW_H_
