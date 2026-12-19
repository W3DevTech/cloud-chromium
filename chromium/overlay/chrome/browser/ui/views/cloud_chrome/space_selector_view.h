// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_SPACE_SELECTOR_VIEW_H_
#define CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_SPACE_SELECTOR_VIEW_H_

#include <map>
#include <optional>
#include <string>
#include <string_view>

#include "base/callback_list.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "chrome/browser/cloud_chrome/spaces/space_sidebar_controller.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/geometry/point.h"
#include "ui/views/view.h"

namespace views {
class LabelButton;
}

namespace cloud_chrome::views {

// A small, reusable Space selector for the primary vertical navigation. It
// renders the native Space model and delegates activation to its owner; it
// does not create profiles, move WebContents, or own control-plane authority.
class SpaceSelectorView final : public ::views::View {
  METADATA_HEADER(SpaceSelectorView, ::views::View)

 public:
  using SelectionCallback = base::RepeatingCallback<void(std::string)>;
  using CreateCallback = base::RepeatingClosure;

  SpaceSelectorView(
      spaces::SpaceSidebarController* controller,
      SelectionCallback selection_callback = SelectionCallback(),
      CreateCallback create_callback = CreateCallback());
  SpaceSelectorView(const SpaceSelectorView&) = delete;
  SpaceSelectorView& operator=(const SpaceSelectorView&) = delete;
  ~SpaceSelectorView() override;

  size_t space_button_count_for_testing() const {
    return space_buttons_.size();
  }
  ::views::LabelButton* space_button_for_testing(
      std::string_view space_id) const;
  ::views::LabelButton* create_button_for_testing() const {
    return create_button_;
  }
  std::optional<std::string> SpaceIdAtPointInScreen(
      const gfx::Point& point_in_screen) const;

  // Compact mode keeps the full accessible label and adds a tooltip while
  // centering the row for the collapsed vertical-tab region.
  void SetCompactMode(bool compact);
  bool compact_mode_for_testing() const { return compact_mode_; }

 private:
  class SpaceButton;

  void Rebuild();
  void OnSourceChanged();
  void OnSpacePressed(std::string space_id);
  void OnCreatePressed();
  bool MoveKeyboardFocus(std::string_view source_space, ui::KeyboardCode key);

  base::WeakPtr<spaces::SpaceSidebarController> controller_;
  base::CallbackListSubscription controller_subscription_;
  SelectionCallback selection_callback_;
  CreateCallback create_callback_;
  raw_ptr<::views::LabelButton> create_button_ = nullptr;
  std::map<std::string, raw_ptr<SpaceButton>, std::less<>> space_buttons_;
  bool compact_mode_ = false;
  bool rebuild_pending_ = false;
  base::WeakPtrFactory<SpaceSelectorView> weak_ptr_factory_{this};
};

}  // namespace cloud_chrome::views

#endif  // CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_SPACE_SELECTOR_VIEW_H_
