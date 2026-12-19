// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/views/cloud_chrome/space_selector_view.h"

#include <iterator>
#include <optional>
#include <utility>

#include "base/functional/bind.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "ui/accessibility/ax_enums.mojom.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/events/event.h"
#include "ui/gfx/text_constants.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/controls/button/label_button.h"
#include "ui/views/focus/focus_manager.h"
#include "ui/views/layout/box_layout.h"
#include "ui/views/widget/widget.h"

namespace cloud_chrome::views {

namespace {

std::u16string GetSpaceButtonLabel(
    const spaces::SpaceSidebarController::SpaceEntry& entry) {
  std::u16string label = entry.display_name.empty()
                             ? u"Space " + base::UTF8ToUTF16(entry.space_id)
                             : base::UTF8ToUTF16(entry.display_name);
  if (entry.lease_expired) {
    label += u" (expired)";
  } else if (entry.has_lease) {
    switch (entry.lease_holder) {
      case spaces::SpaceControlLeaseRegistry::Holder::kHuman:
        label += u" (human control)";
        break;
      case spaces::SpaceControlLeaseRegistry::Holder::kAgent:
        label += u" (agent control)";
        break;
      case spaces::SpaceControlLeaseRegistry::Holder::kUnowned:
        label += u" (unowned)";
        break;
    }
  }
  return label;
}

}  // namespace

class SpaceSelectorView::SpaceButton final : public ::views::LabelButton {
  METADATA_HEADER(SpaceButton, ::views::LabelButton)

 public:
  SpaceButton(PressedCallback pressed_callback,
              base::RepeatingCallback<bool(ui::KeyboardCode)> navigation)
      : LabelButton(std::move(pressed_callback), std::u16string()),
        navigation_(std::move(navigation)) {}

  void Update(std::u16string label, bool selected, bool compact) {
    if (GetText() != label) {
      SetText(label);
      SetAccessibleName(label);
    }
    SetTooltipText(compact ? std::move(label) : std::u16string());
    GetViewAccessibility().SetIsSelected(selected);
    if (selected || selected_) {
      SetState(selected ? STATE_PRESSED : STATE_NORMAL);
    }
    selected_ = selected;
  }

  bool OnKeyPressed(const ui::KeyEvent& event) override {
    if (IsPlainKey(event) && navigation_.Run(event.key_code())) {
      return true;
    }
    return LabelButton::OnKeyPressed(event);
  }

  bool SkipDefaultKeyEventProcessing(const ui::KeyEvent& event) override {
    if (IsPlainKey(event)) {
      switch (event.key_code()) {
        case ui::VKEY_UP:
        case ui::VKEY_DOWN:
        case ui::VKEY_HOME:
        case ui::VKEY_END:
          return true;
        default:
          break;
      }
    }
    return LabelButton::SkipDefaultKeyEventProcessing(event);
  }

  KeyClickAction GetKeyClickActionForEvent(const ui::KeyEvent& event) override {
    if (event.key_code() == ui::VKEY_RETURN && IsPlainKey(event)) {
      return KeyClickAction::kOnKeyPress;
    }
    return LabelButton::GetKeyClickActionForEvent(event);
  }

 private:
  static bool IsPlainKey(const ui::KeyEvent& event) {
    return !event.IsShiftDown() && !event.IsControlDown() &&
           !event.IsAltDown() && !event.IsCommandDown();
  }

  base::RepeatingCallback<bool(ui::KeyboardCode)> navigation_;
  bool selected_ = false;
};

BEGIN_METADATA(SpaceSelectorView, SpaceButton)
END_METADATA

SpaceSelectorView::SpaceSelectorView(spaces::SpaceSidebarController* controller,
                                     SelectionCallback selection_callback,
                                     CreateCallback create_callback)
    : controller_(controller ? controller->GetWeakPtr() : nullptr),
      selection_callback_(std::move(selection_callback)),
      create_callback_(std::move(create_callback)) {
  SetLayoutManager(std::make_unique<::views::BoxLayout>(
      ::views::BoxLayout::Orientation::kVertical));
  GetViewAccessibility().SetRole(ax::mojom::Role::kGroup);
  GetViewAccessibility().SetName(u"Spaces");
  if (create_callback_) {
    create_button_ = AddChildView(std::make_unique<::views::LabelButton>(
        base::BindRepeating(&SpaceSelectorView::OnCreatePressed,
                            weak_ptr_factory_.GetWeakPtr()),
        u"Create local Space"));
    create_button_->SetAccessibleName(u"Create local Space");
  }

  if (controller) {
    controller_subscription_ = controller->RegisterOnChanged(
        base::BindRepeating(&SpaceSelectorView::OnSourceChanged,
                            weak_ptr_factory_.GetWeakPtr()));
  }
  Rebuild();
}

SpaceSelectorView::~SpaceSelectorView() {
  weak_ptr_factory_.InvalidateWeakPtrs();
}

::views::LabelButton* SpaceSelectorView::space_button_for_testing(
    std::string_view space_id) const {
  auto it = space_buttons_.find(space_id);
  return it == space_buttons_.end() ? nullptr : it->second;
}

std::optional<std::string> SpaceSelectorView::SpaceIdAtPointInScreen(
    const gfx::Point& point_in_screen) const {
  for (const auto& [space_id, button] : space_buttons_) {
    if (button && button->GetVisible() &&
        button->GetBoundsInScreen().Contains(point_in_screen)) {
      return space_id;
    }
  }
  return std::nullopt;
}

void SpaceSelectorView::SetCompactMode(bool compact) {
  if (compact_mode_ == compact) {
    return;
  }
  compact_mode_ = compact;
  GetViewAccessibility().SetName(compact_mode_ ? u"Spaces (collapsed)"
                                               : u"Spaces");
  for (const auto& [space_id, button] : space_buttons_) {
    button->SetElideBehavior(gfx::ELIDE_TAIL);
    button->SetTooltipText(compact_mode_ ? std::u16string(button->GetText())
                                         : std::u16string());
  }
  if (create_button_) {
    create_button_->SetTooltipText(compact ? u"Create local Space"
                                           : std::u16string());
  }
}

void SpaceSelectorView::Rebuild() {
  rebuild_pending_ = false;
  if (!controller_) {
    space_buttons_.clear();
    RemoveAllChildViews();
    GetViewAccessibility().SetName(u"Spaces unavailable");
    return;
  }

  const auto* focus_manager = GetFocusManager();
  const auto* focused =
      focus_manager ? focus_manager->GetFocusedView() : nullptr;
  decltype(space_buttons_) next_buttons;
  size_t position = 0;
  for (const spaces::SpaceSidebarController::SpaceEntry& entry :
       controller_->GetSnapshot()) {
    SpaceButton* button = nullptr;
    if (auto existing = space_buttons_.extract(entry.space_id);
        !existing.empty()) {
      button = existing.mapped();
    } else {
      button = AddChildView(std::make_unique<SpaceButton>(
          base::BindRepeating(&SpaceSelectorView::OnSpacePressed,
                              weak_ptr_factory_.GetWeakPtr(), entry.space_id),
          base::BindRepeating(
              [](base::WeakPtr<SpaceSelectorView> selector,
                 const std::string& source_space, ui::KeyboardCode key) {
                return selector &&
                       selector->MoveKeyboardFocus(source_space, key);
              },
              weak_ptr_factory_.GetWeakPtr(), entry.space_id)));
      button->SetElideBehavior(gfx::ELIDE_TAIL);
    }
    button->Update(GetSpaceButtonLabel(entry), entry.selected, compact_mode_);
    ReorderChildView(button, position++);
    next_buttons.emplace(entry.space_id, button);
  }

  std::optional<std::string> removed_focused_space;
  for (auto& [id, obsolete] : space_buttons_) {
    if (focused == obsolete) {
      removed_focused_space = id;
    }
    SpaceButton* button = obsolete;
    obsolete = nullptr;
    RemoveChildViewT(button);
  }
  space_buttons_ = std::move(next_buttons);
  if (removed_focused_space && !space_buttons_.empty() && GetWidget() &&
      GetWidget()->IsActive()) {
    auto next = space_buttons_.lower_bound(*removed_focused_space);
    if (next == space_buttons_.end()) {
      next = std::prev(next);
    }
    next->second->RequestFocus();
  }
}

void SpaceSelectorView::OnSourceChanged() {
  if (rebuild_pending_) {
    return;
  }
  rebuild_pending_ = true;
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(&SpaceSelectorView::Rebuild,
                                weak_ptr_factory_.GetWeakPtr()));
}

void SpaceSelectorView::OnSpacePressed(std::string space_id) {
  if (!controller_ ||
      controller_->SelectSpace(space_id) !=
          spaces::SpaceSidebarController::SelectionResult::kSelected) {
    return;
  }
  // The ButtonController releases its visual press on activation even if the
  // model was already selected and does not emit a change notification.
  OnSourceChanged();
  if (selection_callback_) {
    selection_callback_.Run(std::move(space_id));
  }
}

void SpaceSelectorView::OnCreatePressed() {
  if (create_callback_) {
    create_callback_.Run();
  }
}

bool SpaceSelectorView::MoveKeyboardFocus(std::string_view source_space,
                                          ui::KeyboardCode key) {
  auto row = space_buttons_.find(source_space);
  if (row == space_buttons_.end()) {
    return false;
  }
  const auto first = space_buttons_.begin();
  const auto end = space_buttons_.end();
  switch (key) {
    case ui::VKEY_UP:
      row = row == first ? std::prev(end) : std::prev(row);
      break;
    case ui::VKEY_DOWN:
      if (++row == end) {
        row = first;
      }
      break;
    case ui::VKEY_HOME:
      row = first;
      break;
    case ui::VKEY_END:
      row = std::prev(end);
      break;
    default:
      return false;
  }
  row->second->RequestFocus();
  return true;
}

BEGIN_METADATA(SpaceSelectorView)
END_METADATA

}  // namespace cloud_chrome::views
