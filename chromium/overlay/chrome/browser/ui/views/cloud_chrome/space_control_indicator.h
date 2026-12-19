// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_SPACE_CONTROL_INDICATOR_H_
#define CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_SPACE_CONTROL_INDICATOR_H_

#include <string>
#include <string_view>

#include "base/callback_list.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/views/layout/box_layout_view.h"

namespace cloud_chrome::spaces {
class SpaceSidebarController;
}

namespace views {
class Label;
class MdTextButton;
}  // namespace views

namespace ui {
class Event;
}  // namespace ui

namespace cloud_chrome::views {

// Read-only presentation of the selected Space's control state. The takeover
// callback is intentionally only a presentation hook; the caller remains
// responsible for requesting and acknowledging an authoritative transition.
class SpaceControlIndicator : public ::views::BoxLayoutView {
  METADATA_HEADER(SpaceControlIndicator, ::views::BoxLayoutView)

 public:
  enum class State {
    kNoSelection,
    kHumanControl,
    kAgentControl,
    kExpiredOrUnowned,
  };

  SpaceControlIndicator(
      spaces::SpaceSidebarController* controller,
      base::RepeatingClosure takeover_callback = base::RepeatingClosure());
  SpaceControlIndicator(const SpaceControlIndicator&) = delete;
  SpaceControlIndicator& operator=(const SpaceControlIndicator&) = delete;
  ~SpaceControlIndicator() override;

  State state() const { return state_; }
  std::u16string_view status_text() const { return status_text_; }

  // Replaces the presentation hook. This does not grant, release, or change
  // control of the selected Space.
  void SetTakeoverCallback(base::RepeatingClosure takeover_callback);

  // Compact mode uses a short visual status glyph while retaining the full
  // accessible status name.
  void SetCompactMode(bool compact);
  bool compact_mode_for_testing() const { return compact_mode_; }

 private:
  void OnControllerChanged();
  void OnTakeoverPressed(const ::ui::Event& event);
  void UpdateFromController();
  void UpdateTakeoverButton();

  base::WeakPtr<spaces::SpaceSidebarController> controller_;
  raw_ptr<::views::Label> status_label_ = nullptr;
  raw_ptr<::views::MdTextButton> takeover_button_ = nullptr;
  base::CallbackListSubscription controller_subscription_;
  base::RepeatingClosure takeover_callback_;
  State state_ = State::kNoSelection;
  std::u16string status_text_;
  bool compact_mode_ = false;

  base::WeakPtrFactory<SpaceControlIndicator> weak_ptr_factory_{this};
};

}  // namespace cloud_chrome::views

#endif  // CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_SPACE_CONTROL_INDICATOR_H_
