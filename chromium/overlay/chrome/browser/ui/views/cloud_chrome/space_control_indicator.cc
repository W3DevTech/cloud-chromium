// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/views/cloud_chrome/space_control_indicator.h"

#include <memory>
#include <optional>
#include <utility>

#include "base/functional/bind.h"
#include "chrome/browser/cloud_chrome/spaces/space_sidebar_controller.h"
#include "ui/accessibility/ax_enums.mojom.h"
#include "ui/events/event.h"
#include "ui/gfx/text_constants.h"
#include "ui/views/controls/button/md_text_button.h"
#include "ui/views/controls/label.h"
#include "ui/views/layout/box_layout.h"
#include "ui/base/metadata/metadata_impl_macros.h"

namespace cloud_chrome::views {

namespace {

constexpr std::u16string_view kNoSelectionText = u"No Space selected";
constexpr std::u16string_view kHumanControlText = u"Human control";
constexpr std::u16string_view kAgentControlText = u"Agent control";
constexpr std::u16string_view kExpiredOrUnownedText =
    u"Control expired or unowned";
constexpr std::u16string_view kTakeoverText = u"Take over";
constexpr std::u16string_view kTakeoverAccessibleName =
    u"Take over control";

std::u16string_view TextForState(SpaceControlIndicator::State state) {
  switch (state) {
    case SpaceControlIndicator::State::kNoSelection:
      return kNoSelectionText;
    case SpaceControlIndicator::State::kHumanControl:
      return kHumanControlText;
    case SpaceControlIndicator::State::kAgentControl:
      return kAgentControlText;
    case SpaceControlIndicator::State::kExpiredOrUnowned:
      return kExpiredOrUnownedText;
  }
  return kNoSelectionText;
}

}  // namespace

SpaceControlIndicator::SpaceControlIndicator(
    spaces::SpaceSidebarController* controller,
    base::RepeatingClosure takeover_callback)
    : controller_(controller ? controller->GetWeakPtr() : nullptr),
      takeover_callback_(std::move(takeover_callback)) {
  SetOrientation(::views::BoxLayout::Orientation::kHorizontal);
  SetCrossAxisAlignment(::views::BoxLayout::CrossAxisAlignment::kCenter);
  SetAccessibleRole(ax::mojom::Role::kStatus);

  status_label_ = AddChildView(std::make_unique<::views::Label>());
  status_label_->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  SetFlexForView(status_label_, 1);

  takeover_button_ = AddChildView(std::make_unique<::views::MdTextButton>(
      base::BindRepeating(&SpaceControlIndicator::OnTakeoverPressed,
                          weak_ptr_factory_.GetWeakPtr()),
      kTakeoverText));
  takeover_button_->SetAccessibleName(
      std::u16string(kTakeoverAccessibleName));

  if (controller_) {
    controller_subscription_ = controller_->RegisterOnChanged(
        base::BindRepeating(&SpaceControlIndicator::OnControllerChanged,
                            weak_ptr_factory_.GetWeakPtr()));
  }

  UpdateFromController();
}

SpaceControlIndicator::~SpaceControlIndicator() {
  weak_ptr_factory_.InvalidateWeakPtrs();
}

void SpaceControlIndicator::SetTakeoverCallback(
    base::RepeatingClosure takeover_callback) {
  takeover_callback_ = std::move(takeover_callback);
  UpdateTakeoverButton();
}

void SpaceControlIndicator::SetCompactMode(bool compact) {
  if (compact_mode_ == compact) {
    return;
  }
  compact_mode_ = compact;
  status_label_->SetElideBehavior(gfx::ELIDE_TAIL);
  takeover_button_->SetText(compact_mode_ ? u"…" : kTakeoverText);
  takeover_button_->SetAccessibleName(
      std::u16string(kTakeoverAccessibleName));
  takeover_button_->SetTooltipText(
      compact_mode_ ? std::u16string(kTakeoverAccessibleName)
                    : std::u16string());
  UpdateFromController();
}

void SpaceControlIndicator::OnControllerChanged() {
  UpdateFromController();
}

void SpaceControlIndicator::OnTakeoverPressed(const ::ui::Event&) {
  if (!takeover_callback_.is_null()) {
    takeover_callback_.Run();
  }
}

void SpaceControlIndicator::UpdateFromController() {
  state_ = State::kNoSelection;

  if (controller_) {
    const std::optional<std::string> selected_space =
        controller_->GetSelectedSpaceId();
    if (selected_space) {
      for (const spaces::SpaceSidebarController::SpaceEntry& entry :
           controller_->GetSnapshot()) {
        if (entry.space_id != *selected_space) {
          continue;
        }

        if (entry.lease_active &&
            entry.lease_holder ==
                spaces::SpaceControlLeaseRegistry::Holder::kHuman) {
          state_ = State::kHumanControl;
        } else if (entry.lease_active &&
                   entry.lease_holder ==
                       spaces::SpaceControlLeaseRegistry::Holder::kAgent) {
          state_ = State::kAgentControl;
        } else {
          state_ = State::kExpiredOrUnowned;
        }
        break;
      }
    }
  }

  status_text_ = std::u16string(TextForState(state_));
  status_label_->SetText(status_text_);
  status_label_->SetTooltipText(compact_mode_ ? status_text_
                                              : std::u16string());
  status_label_->SetAccessibleName(status_text_);
  SetAccessibleName(status_text_);
  UpdateTakeoverButton();
}

void SpaceControlIndicator::UpdateTakeoverButton() {
  const bool has_selected_space = state_ != State::kNoSelection;
  const bool can_request_takeover =
      has_selected_space && state_ != State::kHumanControl;
  takeover_button_->SetVisible(can_request_takeover);
  takeover_button_->SetEnabled(can_request_takeover &&
                               !takeover_callback_.is_null());
}

BEGIN_METADATA(SpaceControlIndicator)
END_METADATA

}  // namespace cloud_chrome::views
