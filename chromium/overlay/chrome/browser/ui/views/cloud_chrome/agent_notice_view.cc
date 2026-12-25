// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/views/cloud_chrome/agent_notice_view.h"

#include <algorithm>
#include <utility>

#include "base/functional/bind.h"
#include "base/scoped_observation.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "cc/paint/paint_flags.h"
#include "chrome/browser/ui/color/chrome_color_id.h"
#include "components/vector_icons/vector_icons.h"
#include "ui/accessibility/ax_enums.mojom.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/color/color_id.h"
#include "ui/color/color_provider.h"
#include "ui/compositor/layer.h"
#include "ui/compositor/layer_animator.h"
#include "ui/compositor/scoped_layer_animation_settings.h"
#include "ui/events/event.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/animation/animation.h"
#include "ui/gfx/canvas.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/background.h"
#include "ui/views/border.h"
#include "ui/views/controls/button/image_button.h"
#include "ui/views/controls/button/image_button_factory.h"
#include "ui/views/controls/button/md_text_button.h"
#include "ui/views/controls/label.h"
#include "ui/views/focus/focus_manager.h"
#include "ui/views/layout/flex_layout_types.h"
#include "ui/views/layout/flex_layout_view.h"
#include "ui/views/style/typography.h"
#include "ui/views/view_class_properties.h"
#include "ui/views/view_observer.h"
#include "ui/views/view_utils.h"

namespace cloud_chrome::views {

namespace {

constexpr int kCardRadius = 12;
constexpr int kNoticeRadius = 8;
constexpr int kShadowElevation = 4;
constexpr base::TimeDelta kFadeIn = base::Milliseconds(150);
constexpr base::TimeDelta kFadeOut = base::Milliseconds(300);

// Around an inserted name or reason, so that a right-to-left one cannot
// reorder our words.
std::u16string Isolated(const std::u16string& text) {
  return base::StrCat({u"\u2068", text, u"\u2069"});
}

std::u16string ReasonText(const AgentNoticeRow& row) {
  if (row.waits_to_continue) {
    return u"An agent wants to continue here. Open the Space and press Hand "
           u"back to allow it.";
  }
  return row.reason.empty() ? std::u16string()
                            : base::StrCat({u"The agent says: \"",
                                            Isolated(row.reason), u"\""});
}

std::unique_ptr<::views::Label> MakeLabel(const std::u16string& text,
                                          int text_style,
                                          ui::ColorId color) {
  auto label = std::make_unique<::views::Label>(text);
  label->SetTextStyle(text_style);
  label->SetEnabledColor(color);
  label->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  label->SetElideBehavior(gfx::ELIDE_TAIL);
  return label;
}

std::unique_ptr<::views::BoxLayoutView> MakeRow(int spacing) {
  auto row = std::make_unique<::views::BoxLayoutView>();
  row->SetOrientation(::views::BoxLayout::Orientation::kHorizontal);
  row->SetCrossAxisAlignment(::views::BoxLayout::CrossAxisAlignment::kCenter);
  row->SetBetweenChildSpacing(spacing);
  return row;
}

class SpacesAttentionDot : public ::views::View, public ::views::ViewObserver {
  METADATA_HEADER(SpacesAttentionDot, ::views::View)

 public:
  static constexpr int kDot = 8;
  static constexpr int kRing = 2;

  SpacesAttentionDot() { SetCanProcessEventsWithinSubtree(false); }
  ~SpacesAttentionDot() override = default;

  void AddedToWidget() override {
    if (!observation_.IsObserving()) {
      observation_.Observe(parent());
    }
    Place();
  }

  void OnViewBoundsChanged(::views::View* observed) override { Place(); }
  void OnViewIsDeleting(::views::View* observed) override {
    observation_.Reset();
  }

  void OnPaint(gfx::Canvas* canvas) override {
    const ui::ColorProvider* colors = GetColorProvider();
    const gfx::PointF center(width() / 2.0f, height() / 2.0f);
    cc::PaintFlags flags;
    flags.setAntiAlias(true);
    flags.setColor(colors->GetColor(kColorToolbar));
    canvas->DrawCircle(center, kDot / 2.0f + kRing, flags);
    flags.setColor(colors->GetColor(ui::kColorSysPrimary));
    canvas->DrawCircle(center, kDot / 2.0f, flags);
  }

 private:
  // The top corner at the button's end; views mirror it for right-to-left.
  void Place() {
    const int size = kDot + 2 * kRing;
    SetBounds(parent()->width() - size, 0, size, size);
  }

  base::ScopedObservation<::views::View, ::views::ViewObserver> observation_{
      this};
};

BEGIN_METADATA(SpacesAttentionDot)
END_METADATA

}  // namespace

std::unique_ptr<::views::View> CreateSpacesAttentionDot() {
  return std::make_unique<SpacesAttentionDot>();
}

// ---------------------------------------------------------------- the card

AgentNoticeCardView::Callbacks::Callbacks() = default;
AgentNoticeCardView::Callbacks::Callbacks(const Callbacks&) = default;
AgentNoticeCardView::Callbacks::~Callbacks() = default;

AgentNoticeCardView::AgentNoticeCardView(Callbacks callbacks)
    : callbacks_(std::move(callbacks)) {
  SetPaintToLayer();
  layer()->SetFillsBoundsOpaquely(false);
  SetBackground(
      ::views::CreateRoundedRectBackground(ui::kColorSysSurface, kCardRadius));
  SetBorder(
      ::views::CreateRoundedRectBorder(1, kCardRadius, ui::kColorSysOutline));
  auto* layout = SetLayoutManager(std::make_unique<::views::BoxLayout>(
      ::views::BoxLayout::Orientation::kVertical, gfx::Insets::VH(9, 11), 2));
  layout->set_cross_axis_alignment(
      ::views::BoxLayout::CrossAxisAlignment::kStretch);
  shadow_ = std::make_unique<::views::ViewDecoration>(this);
  shadow_->SetShadow(kShadowElevation);
  shadow_->SetRoundedCornerRadius(kCardRadius);
  GetViewAccessibility().SetRole(ax::mojom::Role::kGroup);
  GetViewAccessibility().SetName(u"Agent needs you",
                                 ax::mojom::NameFrom::kAttribute);
}

AgentNoticeCardView::~AgentNoticeCardView() = default;

void AgentNoticeCardView::SetRows(const std::vector<AgentNoticeRow>& rows) {
  std::vector<AgentNoticeRow> next = rows;
  ::views::FocusManager* focus = GetFocusManager();
  ::views::View* focused = focus ? focus->GetFocusedView() : nullptr;
  if (focused && !Contains(focused)) {
    focused = nullptr;
  }
  // While the person is at the card a new request goes below the others, so
  // that no button moves under the pointer or the keyboard.
  if (focused || IsMouseHovered()) {
    auto place = [this](const AgentNoticeRow& row) {
      return std::ranges::find(rows_, row.space_id,
                               &AgentNoticeRow::space_id) -
             rows_.begin();
    };
    std::ranges::stable_sort(next, {}, place);
  }
  if (next == rows_) {
    return;
  }
  // The button that has focus, by what it does, to give it back afterwards.
  std::string focused_space;
  const bool on_show_all = focused && focused == show_all_;
  for (size_t i = 0; i < open_buttons_.size(); ++i) {
    if (focused == open_buttons_[i]) {
      focused_space = rows_[i].space_id;
    }
  }
  const bool had_focus = focused != nullptr;
  rows_ = std::move(next);
  Build();
  if (!had_focus || !dismiss_) {
    return;
  }
  ::views::View* target = dismiss_;
  if (on_show_all && show_all_) {
    target = show_all_;
  }
  for (size_t i = 0; i < open_buttons_.size(); ++i) {
    if (rows_[i].space_id == focused_space) {
      target = open_buttons_[i];
    }
  }
  // Keeps the pane's focus, and with it Escape and where it goes back to.
  SetPaneFocus(target);
}

// static
std::u16string AgentNoticeCardView::Announcement(const AgentNoticeRow& row) {
  std::u16string text = base::StrCat(
      {u"Agent needs you: ", Isolated(row.name), u", ",
       row.profile == u"Empty profile" ? std::u16string(u"empty profile")
                                       : u"profile " + Isolated(row.profile),
       u"."});
  const std::u16string reason = ReasonText(row);
  if (!reason.empty()) {
    base::StrAppend(&text, {u" ", reason});
  }
  return text;
}

void AgentNoticeCardView::Build() {
  open_buttons_.clear();
  dismiss_ = nullptr;
  show_all_ = nullptr;
  RemoveAllChildViews();
  if (rows_.empty()) {
    return;
  }
  const bool several = rows_.size() > 1;

  auto* header = AddChildView(MakeRow(8));
  auto* dot = header->AddChildView(std::make_unique<::views::View>());
  dot->SetPreferredSize(gfx::Size(8, 8));
  dot->SetBackground(
      ::views::CreateRoundedRectBackground(ui::kColorSysPrimary, 4));
  auto* title = header->AddChildView(MakeLabel(
      several ? base::NumberToString16(rows_.size()) + u" agents need you"
              : std::u16string(u"Agent needs you"),
      ::views::style::STYLE_BODY_3_MEDIUM, ui::kColorSysOnSurface));
  header->SetFlexForView(title, 1, /*use_min_size=*/true);
  auto dismiss = ::views::CreateVectorImageButtonWithNativeTheme(
      base::BindRepeating(
          [](AgentNoticeCardView* card) { card->callbacks_.dismiss.Run(); },
          base::Unretained(this)),
      vector_icons::kCloseIcon, 14);
  dismiss->SetPreferredSize(gfx::Size(24, 24));
  dismiss->SetImageHorizontalAlignment(::views::ImageButton::ALIGN_CENTER);
  dismiss->SetImageVerticalAlignment(::views::ImageButton::ALIGN_MIDDLE);
  dismiss->SetTooltipText(u"Dismiss");
  dismiss->GetViewAccessibility().SetName(u"Dismiss");
  dismiss_ = header->AddChildView(std::move(dismiss));

  auto open_button = [this](const AgentNoticeRow& row,
                            const std::u16string& label) {
    auto button = std::make_unique<::views::MdTextButton>(
        base::BindRepeating(
            [](AgentNoticeCardView* card, const std::string& space_id) {
              card->callbacks_.open.Run(space_id);
            },
            base::Unretained(this), row.space_id),
        label);
    button->SetStyle(ui::ButtonStyle::kTonal);
    button->GetViewAccessibility().SetName(u"Open Space " + row.name);
    return button;
  };
  auto reason_label = [](const AgentNoticeRow& row) {
    auto label = MakeLabel(ReasonText(row), ::views::style::STYLE_BODY_5,
                           ui::kColorSysOnSurfaceSubtle);
    label->SetMultiLine(true);
    label->SetAllowCharacterBreak(true);
    return label;
  };

  if (!several) {
    const AgentNoticeRow& row = rows_.front();
    AddChildView(MakeLabel(row.name, ::views::style::STYLE_BODY_3_MEDIUM,
                           ui::kColorSysOnSurface));
    AddChildView(MakeLabel(row.profile, ::views::style::STYLE_BODY_5,
                           ui::kColorSysOnSurfaceSubtle));
    if (!ReasonText(row).empty()) {
      AddChildView(reason_label(row));
    }
    auto* buttons = AddChildView(MakeRow(0));
    buttons->SetMainAxisAlignment(::views::BoxLayout::MainAxisAlignment::kEnd);
    buttons->SetInsideBorderInsets(gfx::Insets::TLBR(6, 0, 0, 0));
    open_buttons_.push_back(
        buttons->AddChildView(open_button(row, u"Open Space")));
    InvalidateLayout();
    return;
  }

  for (size_t i = 0; i < std::min(rows_.size(), kMaxRows); ++i) {
    const AgentNoticeRow& row = rows_[i];
    auto* line = AddChildView(MakeRow(8));
    line->SetInsideBorderInsets(gfx::Insets::TLBR(4, 0, 0, 0));
    auto* column =
        line->AddChildView(std::make_unique<::views::BoxLayoutView>());
    column->SetOrientation(::views::BoxLayout::Orientation::kVertical);
    // The texts give way, never the button: a flex without a minimum.
    line->SetFlexForView(column, 1);
    // The profile follows the name; only the name is cut short.
    auto* heading =
        column->AddChildView(std::make_unique<::views::FlexLayoutView>());
    heading->SetCrossAxisAlignment(::views::LayoutAlignment::kCenter);
    auto* name = heading->AddChildView(MakeLabel(
        row.name, ::views::style::STYLE_BODY_3_MEDIUM, ui::kColorSysOnSurface));
    name->SetProperty(
        ::views::kFlexBehaviorKey,
        ::views::FlexSpecification(::views::MinimumFlexSizeRule::kScaleToZero,
                                   ::views::MaximumFlexSizeRule::kPreferred));
    auto* profile = heading->AddChildView(
        MakeLabel(u" \u00b7 " + Isolated(row.profile),
                  ::views::style::STYLE_BODY_5, ui::kColorSysOnSurfaceSubtle));
    if (row.profile != u"Empty profile") {
      // Our own words are never cut short.
      profile->SetMaximumWidthSingleLine(
          AgentStartNoticeView::kMaxProfileWidth);
    }
    if (!ReasonText(row).empty()) {
      column->AddChildView(reason_label(row));
    }
    open_buttons_.push_back(line->AddChildView(open_button(row, u"Open")));
  }
  if (rows_.size() > kMaxRows) {
    auto* buttons = AddChildView(MakeRow(0));
    buttons->SetMainAxisAlignment(::views::BoxLayout::MainAxisAlignment::kEnd);
    buttons->SetInsideBorderInsets(gfx::Insets::TLBR(6, 0, 0, 0));
    auto show_all = std::make_unique<::views::MdTextButton>(
        base::BindRepeating(
            [](AgentNoticeCardView* card) { card->callbacks_.show_all.Run(); },
            base::Unretained(this)),
        u"Show all in Spaces");
    show_all->SetStyle(ui::ButtonStyle::kText);
    show_all_ = buttons->AddChildView(std::move(show_all));
  }
  InvalidateLayout();
}

std::vector<std::u16string> AgentNoticeCardView::TextsForTesting() const {
  std::vector<std::u16string> texts;
  auto walk = [&](auto&& self, const ::views::View* view) -> void {
    if (const auto* label = ::views::AsViewClass<::views::Label>(view)) {
      texts.emplace_back(label->GetText());
      return;
    }
    if (::views::IsViewClass<::views::MdTextButton>(view)) {
      return;
    }
    for (const ::views::View* child : view->children()) {
      self(self, child);
    }
  };
  walk(walk, this);
  return texts;
}

std::vector<::views::LabelButton*>
AgentNoticeCardView::open_buttons_for_testing() const {
  return std::vector<::views::LabelButton*>(open_buttons_.begin(),
                                            open_buttons_.end());
}

bool AgentNoticeCardView::AcceleratorPressed(
    const ui::Accelerator& accelerator) {
  // The pane gives focus back to where it was.
  const bool handled =
      ::views::AccessiblePaneView::AcceleratorPressed(accelerator);
  if (handled && accelerator.key_code() == ui::VKEY_ESCAPE) {
    callbacks_.dismiss.Run();
  }
  return handled;
}

bool AgentNoticeCardView::OnKeyPressed(const ui::KeyEvent& event) {
  // A button that was clicked or tabbed to, without the pane having focus.
  if (event.key_code() == ui::VKEY_ESCAPE) {
    callbacks_.dismiss.Run();
    return true;
  }
  return false;
}

BEGIN_METADATA(AgentNoticeCardView)
END_METADATA

// -------------------------------------------------------- the start notice

AgentStartNoticeView::AgentStartNoticeView() {
  SetPaintToLayer();
  layer()->SetFillsBoundsOpaquely(false);
  SetCanProcessEventsWithinSubtree(false);
  SetOrientation(::views::BoxLayout::Orientation::kHorizontal);
  SetInsideBorderInsets(gfx::Insets::VH(4, 10));
  SetBetweenChildSpacing(4);
  SetBackground(::views::CreateRoundedRectBackground(ui::kColorSysSurface,
                                                     kNoticeRadius));
  SetBorder(::views::CreateRoundedRectBorder(1, kNoticeRadius,
                                             ui::kColorSysDivider));
  text_ = AddChildView(MakeLabel(std::u16string(), ::views::style::STYLE_BODY_5,
                                 ui::kColorSysOnSurfaceSubtle));
  SetFlexForView(text_, 1, /*use_min_size=*/false);
  profile_ =
      AddChildView(MakeLabel(std::u16string(), ::views::style::STYLE_BODY_5,
                             ui::kColorSysOnSurfaceSubtle));
  profile_->SetMaximumWidthSingleLine(kMaxProfileWidth);
  SetVisible(false);
}

AgentStartNoticeView::~AgentStartNoticeView() = default;

void AgentStartNoticeView::Show(const std::u16string& text,
                                const std::u16string& profile) {
  text_->SetText(text);
  profile_->SetText(profile.empty() ? std::u16string()
                                    : u"\u00b7 " + Isolated(profile));
  profile_->SetVisible(!profile.empty());
  if (showing_) {
    return;
  }
  showing_ = true;
  fade_timer_.Stop();
  SetVisible(true);
  if (gfx::Animation::PrefersReducedMotion()) {
    layer()->SetOpacity(1);
    return;
  }
  layer()->SetOpacity(0);
  ui::ScopedLayerAnimationSettings settings(layer()->GetAnimator());
  settings.SetTransitionDuration(kFadeIn);
  layer()->SetOpacity(1);
}

void AgentStartNoticeView::Hide(bool animate) {
  if (!showing_ && animate) {
    return;
  }
  showing_ = false;
  if (!animate || gfx::Animation::PrefersReducedMotion()) {
    OnFadedOut();
    return;
  }
  {
    ui::ScopedLayerAnimationSettings settings(layer()->GetAnimator());
    settings.SetTransitionDuration(kFadeOut);
    layer()->SetOpacity(0);
  }
  fade_timer_.Start(FROM_HERE, kFadeOut,
                    base::BindOnce(&AgentStartNoticeView::OnFadedOut,
                                   base::Unretained(this)));
}

void AgentStartNoticeView::OnFadedOut() {
  fade_timer_.Stop();
  SetVisible(false);
}

BEGIN_METADATA(AgentStartNoticeView)
END_METADATA

}  // namespace cloud_chrome::views
