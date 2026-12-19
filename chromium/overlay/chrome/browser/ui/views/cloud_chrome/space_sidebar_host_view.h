// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_SPACE_SIDEBAR_HOST_VIEW_H_
#define CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_SPACE_SIDEBAR_HOST_VIEW_H_

#include <optional>
#include <string>

#include "base/callback_list.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "chrome/browser/ui/views/cloud_chrome/space_control_indicator.h"
#include "chrome/browser/ui/views/cloud_chrome/space_selector_view.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/gfx/geometry/point.h"
#include "ui/views/layout/box_layout_view.h"
#include "url/gurl.h"

namespace tabs {
class VerticalTabStripStateController;
enum class VerticalTabStripCollapseState;
}  // namespace tabs

class Profile;
class TabDragTarget;

namespace cloud_chrome::views {

// Composes the Space selector and control indicator into a view that can be
// injected into the existing vertical-tab region. The owner supplies the
// activation/takeover hooks; this view does not choose a window architecture.
class SpaceSidebarHostView final : public ::views::BoxLayoutView {
  METADATA_HEADER(SpaceSidebarHostView, ::views::BoxLayoutView)

 public:
  using SelectionCallback = SpaceSelectorView::SelectionCallback;
  using ProfileToSpaceCallback =
      base::RepeatingCallback<std::optional<std::string>(Profile*)>;
  using CrossSpaceDropCallback = base::RepeatingCallback<void(
      std::string destination_space_id,
      GURL url,
      std::u16string source_title)>;

  SpaceSidebarHostView(
      spaces::SpaceSidebarController* controller,
      SelectionCallback selection_callback = SelectionCallback(),
      base::RepeatingClosure takeover_callback = base::RepeatingClosure(),
      tabs::VerticalTabStripStateController* state_controller = nullptr,
      SpaceSelectorView::CreateCallback create_callback =
          SpaceSelectorView::CreateCallback(),
      ProfileToSpaceCallback profile_to_space_callback =
          ProfileToSpaceCallback(),
      CrossSpaceDropCallback cross_space_drop_callback =
          CrossSpaceDropCallback(),
      base::RepeatingCallback<::views::View*()> get_tab_strip = {});
  SpaceSidebarHostView(const SpaceSidebarHostView&) = delete;
  SpaceSidebarHostView& operator=(const SpaceSidebarHostView&) = delete;
  ~SpaceSidebarHostView() override;

  SpaceSelectorView* selector_for_testing() const { return selector_; }
  SpaceControlIndicator* control_indicator_for_testing() const {
    return control_indicator_;
  }
  bool compact_mode_for_testing() const { return compact_mode_; }
  TabDragTarget* GetCrossSpaceTabDragTarget(
      const gfx::Point& point_in_screen);
  TabDragTarget* GetCrossSpaceTabDragTargetForSidebar();
  std::optional<std::string> SpaceIdAtPointInScreen(
      const gfx::Point& point_in_screen) const;
  bool IsPointInVisibleSidebarBounds(const gfx::Point& point_in_screen) const;
  void SetCrossSpaceDropCallbackForTesting(CrossSpaceDropCallback callback);

  // Compact presentation follows the vertical-tab collapse state but does not
  // own collapse, resizing, animation, or persistence.
  void SetCompactPresentation(bool compact);

 private:
  void OnCollapseStateChanged(
      tabs::VerticalTabStripCollapseState collapse_state);

  raw_ptr<SpaceControlIndicator> control_indicator_ = nullptr;
  raw_ptr<SpaceSelectorView> selector_ = nullptr;
  class SpaceSidebarTabDropTarget;
  std::unique_ptr<SpaceSidebarTabDropTarget> cross_space_drop_target_;
  base::RepeatingCallback<::views::View*()> get_tab_strip_;
  bool compact_mode_ = false;
  base::CallbackListSubscription collapse_state_subscription_;
  base::WeakPtrFactory<SpaceSidebarHostView> weak_ptr_factory_{this};
};

}  // namespace cloud_chrome::views

#endif  // CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_SPACE_SIDEBAR_HOST_VIEW_H_
