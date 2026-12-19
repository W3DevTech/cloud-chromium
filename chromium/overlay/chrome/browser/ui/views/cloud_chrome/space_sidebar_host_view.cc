// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/views/cloud_chrome/space_sidebar_host_view.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <utility>

#include "base/callback_list.h"
#include "base/functional/bind.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/tabs/vertical_tab_strip_state_controller.h"
#include "chrome/browser/ui/views/tabs/dragging/drag_session_data.h"
#include "chrome/browser/ui/views/tabs/dragging/tab_drag_target.h"
#include "content/public/browser/web_contents.h"
#include "ui/accessibility/ax_enums.mojom.h"
#include "ui/base/metadata/metadata_impl_macros.h"

namespace cloud_chrome::views {

class SpaceSidebarHostView::SpaceSidebarTabDropTarget final
    : public TabDragTarget {
 public:
  SpaceSidebarTabDropTarget(SpaceSidebarHostView* host,
                            ProfileToSpaceCallback profile_to_space_callback,
                            CrossSpaceDropCallback drop_callback)
      : host_(host),
        profile_to_space_callback_(std::move(profile_to_space_callback)),
        drop_callback_(std::move(drop_callback)) {}

  ~SpaceSidebarTabDropTarget() override { will_destroy_callbacks_.Notify(); }

  void OnTabDragEntered() override {}

  TabDragContext* OnTabDragUpdated(DragController& controller,
                                   const gfx::Point& point_in_screen) override {
    last_point_in_screen_ = point_in_screen;
    eligible_ = false;
    in_sidebar_ = host_->IsPointInVisibleSidebarBounds(point_in_screen);
    destination_space_id_.clear();
    source_space_id_.clear();
    const DragSessionData& session = controller.GetSessionData();
    if (session.num_dragging_tabs() != 1 || !session.dragging_groups.empty() ||
        !profile_to_space_callback_ || !drop_callback_) {
      return nullptr;
    }

    content::WebContents* contents = session.source_dragged_contents();
    if (!contents) {
      return nullptr;
    }
    const auto source_space_id = profile_to_space_callback_.Run(
        Profile::FromBrowserContext(contents->GetBrowserContext()));
    const auto destination_space_id =
        host_->selector_->SpaceIdAtPointInScreen(point_in_screen);
    const GURL& url = contents->GetLastCommittedURL();
    if (!source_space_id || !source_space_id->starts_with("local-") ||
        !url.SchemeIsHTTPOrHTTPS() || url.has_username() ||
        url.has_password()) {
      in_sidebar_ = false;
      return nullptr;
    }
    if (destination_space_id && destination_space_id->starts_with("local-") &&
        *source_space_id != *destination_space_id) {
      source_space_id_ = *source_space_id;
      destination_space_id_ = *destination_space_id;
      eligible_ = true;
    }
    if (!eligible_ && !in_sidebar_) {
      return nullptr;
    }
    // Keep the tab attached while it crosses the sidebar's empty space and
    // only allow a drop when a different local Space row is selected.
    return const_cast<TabDragContext*>(controller.GetAttachedContext());
  }

  void OnTabDragExited(const gfx::Point& point_in_screen) override {
    eligible_ = false;
    in_sidebar_ = false;
    destination_space_id_.clear();
  }

  void OnTabDragEnded() override {
    eligible_ = false;
    in_sidebar_ = false;
    destination_space_id_.clear();
    source_space_id_.clear();
  }

  bool CanDropTab() override { return eligible_; }

  bool ShouldMoveAttachedTabs() const override {
    return !eligible_ && !in_sidebar_;
  }

  void HandleTabDrop(DragController& controller) override {
    eligible_ = false;
    const DragSessionData& session = controller.GetSessionData();
    content::WebContents* contents = session.source_dragged_contents();
    if (!contents || !profile_to_space_callback_ || !drop_callback_) {
      return;
    }
    const auto current_source_space = profile_to_space_callback_.Run(
        Profile::FromBrowserContext(contents->GetBrowserContext()));
    const auto current_destination =
        host_->selector_->SpaceIdAtPointInScreen(last_point_in_screen_);
    const GURL url = contents->GetLastCommittedURL();
    if (!current_source_space || !current_destination ||
        !current_source_space->starts_with("local-") ||
        !current_destination->starts_with("local-") ||
        *current_source_space != source_space_id_ ||
        *current_destination != destination_space_id_ ||
        *current_source_space == *current_destination ||
        !url.SchemeIsHTTPOrHTTPS() || url.has_username() ||
        url.has_password()) {
      return;
    }
    drop_callback_.Run(*current_destination, url, contents->GetTitle());
  }

  base::CallbackListSubscription RegisterWillDestroyCallback(
      base::OnceClosure callback) override {
    return will_destroy_callbacks_.Add(std::move(callback));
  }

  void SetDropCallbackForTesting(CrossSpaceDropCallback callback) {
    drop_callback_ = std::move(callback);
  }

 private:
  raw_ptr<SpaceSidebarHostView> host_;
  ProfileToSpaceCallback profile_to_space_callback_;
  CrossSpaceDropCallback drop_callback_;
  base::OnceCallbackList<void()> will_destroy_callbacks_;
  std::string source_space_id_;
  std::string destination_space_id_;
  gfx::Point last_point_in_screen_;
  bool eligible_ = false;
  bool in_sidebar_ = false;
};

SpaceSidebarHostView::SpaceSidebarHostView(
    spaces::SpaceSidebarController* controller,
    SelectionCallback selection_callback,
    base::RepeatingClosure takeover_callback,
    tabs::VerticalTabStripStateController* state_controller,
    SpaceSelectorView::CreateCallback create_callback,
    ProfileToSpaceCallback profile_to_space_callback,
    CrossSpaceDropCallback cross_space_drop_callback,
    base::RepeatingCallback<::views::View*()> get_tab_strip)
    : get_tab_strip_(std::move(get_tab_strip)) {
  SetOrientation(::views::BoxLayout::Orientation::kVertical);
  SetCrossAxisAlignment(::views::BoxLayout::CrossAxisAlignment::kStretch);
  // AXNodeData requires a concrete role before assigning an accessible name.
  SetAccessibleRole(ax::mojom::Role::kNavigation);
  SetAccessibleName(u"Space navigation");

  control_indicator_ = AddChildView(std::make_unique<SpaceControlIndicator>(
      controller, std::move(takeover_callback)));
  selector_ = AddChildView(std::make_unique<SpaceSelectorView>(
      controller, std::move(selection_callback), std::move(create_callback)));
  cross_space_drop_target_ = std::make_unique<SpaceSidebarTabDropTarget>(
      this, std::move(profile_to_space_callback),
      std::move(cross_space_drop_callback));
  SetFlexForView(selector_, 1);
  SetVisible(controller != nullptr);

  if (state_controller) {
    OnCollapseStateChanged(state_controller->GetCollapseState());
    collapse_state_subscription_ = state_controller->RegisterOnCollapseChanged(
        base::BindRepeating(&SpaceSidebarHostView::OnCollapseStateChanged,
                            weak_ptr_factory_.GetWeakPtr()));
  }
}

SpaceSidebarHostView::~SpaceSidebarHostView() {
  collapse_state_subscription_ = base::CallbackListSubscription();
  weak_ptr_factory_.InvalidateWeakPtrs();
}

void SpaceSidebarHostView::SetCompactPresentation(bool compact) {
  if (compact_mode_ == compact) {
    return;
  }
  compact_mode_ = compact;
  SetAccessibleName(compact_mode_ ? u"Space navigation (collapsed)"
                                  : u"Space navigation");
  control_indicator_->SetCompactMode(compact_mode_);
  selector_->SetCompactMode(compact_mode_);
}

TabDragTarget* SpaceSidebarHostView::GetCrossSpaceTabDragTarget(
    const gfx::Point& point_in_screen) {
  if (!cross_space_drop_target_ || !selector_ ||
      !selector_->SpaceIdAtPointInScreen(point_in_screen)) {
    return nullptr;
  }
  return cross_space_drop_target_.get();
}

TabDragTarget* SpaceSidebarHostView::GetCrossSpaceTabDragTargetForSidebar() {
  return cross_space_drop_target_ && selector_ && IsDrawn()
             ? cross_space_drop_target_.get()
             : nullptr;
}

bool SpaceSidebarHostView::IsPointInVisibleSidebarBounds(
    const gfx::Point& point_in_screen) const {
  if (!IsDrawn()) {
    return false;
  }
  gfx::Rect visible_bounds = GetVisibleBounds();
  if (visible_bounds.IsEmpty()) {
    return false;
  }
  ::views::View::ConvertRectToScreen(this, &visible_bounds);
  if (visible_bounds.Contains(point_in_screen)) {
    return true;
  }

  // The host is installed directly in VerticalTabStripRegionView, above
  // Chromium's native tab strip. Bridge only their external-margin gap so a
  // single local-Space drag stays attached between those adjacent children.
  const ::views::View* tab_strip = get_tab_strip_ ? get_tab_strip_.Run() : nullptr;
  if (!tab_strip || tab_strip->GetVisibleBounds().IsEmpty()) {
    return false;
  }
  const gfx::Rect sidebar_bounds = GetBoundsInScreen();
  const gfx::Rect tab_strip_bounds = tab_strip->GetBoundsInScreen();
  const int overlap_left = std::max(sidebar_bounds.x(), tab_strip_bounds.x());
  const int overlap_right =
      std::min(sidebar_bounds.right(), tab_strip_bounds.right());
  if (overlap_left >= overlap_right ||
      sidebar_bounds.bottom() >= tab_strip_bounds.y()) {
    return false;
  }
  const gfx::Rect margin_corridor(
      overlap_left, sidebar_bounds.bottom(), overlap_right - overlap_left,
      tab_strip_bounds.y() - sidebar_bounds.bottom());
  return margin_corridor.Contains(point_in_screen);
}

std::optional<std::string> SpaceSidebarHostView::SpaceIdAtPointInScreen(
    const gfx::Point& point_in_screen) const {
  return selector_ ? selector_->SpaceIdAtPointInScreen(point_in_screen)
                   : std::nullopt;
}

void SpaceSidebarHostView::SetCrossSpaceDropCallbackForTesting(
    CrossSpaceDropCallback callback) {
  if (cross_space_drop_target_) {
    cross_space_drop_target_->SetDropCallbackForTesting(std::move(callback));
  }
}

void SpaceSidebarHostView::OnCollapseStateChanged(
    tabs::VerticalTabStripCollapseState collapse_state) {
  SetCompactPresentation(collapse_state !=
                         tabs::VerticalTabStripCollapseState::kExpanded);
}

BEGIN_METADATA(SpaceSidebarHostView)
END_METADATA

}  // namespace cloud_chrome::views
