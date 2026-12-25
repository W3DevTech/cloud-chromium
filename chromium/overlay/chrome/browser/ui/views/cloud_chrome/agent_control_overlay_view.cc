// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/views/cloud_chrome/agent_control_overlay_view.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "base/functional/bind.h"
#include "cc/paint/paint_flags.h"
#include "third_party/skia/include/core/SkPath.h"
#include "third_party/skia/include/core/SkPathBuilder.h"
#include "ui/accessibility/ax_enums.mojom.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/color/color_id.h"
#include "ui/compositor/layer.h"
#include "ui/compositor/layer_animator.h"
#include "ui/compositor/scoped_layer_animation_settings.h"
#include "ui/gfx/animation/animation.h"
#include "ui/gfx/animation/tween.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/color_utils.h"
#include "ui/gfx/geometry/insets.h"
#include "ui/gfx/geometry/transform.h"
#include "ui/gfx/geometry/vector2d_f.h"
#include "ui/gfx/text_constants.h"
#include "ui/views/view_targeter.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/background.h"
#include "ui/views/border.h"
#include "ui/views/controls/button/md_text_button.h"
#include "ui/views/layout/box_layout.h"
#include "ui/views/style/typography.h"

namespace cloud_chrome::views {

namespace {

using agent_control::PrimaryAction;
using agent_control::Presentation;

// The actor overlay's colours (chrome/browser/resources/actor_overlay).
constexpr SkColor kBorderBlue = SkColorSetRGB(0x1B, 0x6E, 0xF3);
constexpr SkColor kGlowBlue = SkColorSetRGB(0x4C, 0x8D, 0xF6);
constexpr SkColor kPersonGreen = SkColorSetRGB(0x1E, 0x8E, 0x3E);

constexpr int kBorderWidth = 3;
constexpr int kGlowWidth = 24;
constexpr int kBarBottomMargin = 28;
constexpr int kBarSideMargin = 24;
constexpr base::TimeDelta kRingDuration = base::Milliseconds(450);

void SetTransformAnimated(::views::View* view,
                          const gfx::Transform& transform,
                          base::TimeDelta duration) {
  ui::Layer* layer = view->layer();
  if (!layer) {
    return;
  }
  ui::ScopedLayerAnimationSettings settings(layer->GetAnimator());
  settings.SetTransitionDuration(duration);
  settings.SetTweenType(gfx::Tween::EASE_IN_OUT_2);
  settings.SetPreemptionStrategy(
      ui::LayerAnimator::IMMEDIATELY_SET_NEW_TARGET);
  layer->SetTransform(transform);
}

void MakeLayeredAndTransparent(::views::View* view) {
  view->SetPaintToLayer();
  view->layer()->SetFillsBoundsOpaquely(false);
  // Nothing in the overlay except the bar takes an event.
  view->SetCanProcessEventsWithinSubtree(false);
}

}  // namespace

// ---------------------------------------------------------------- the glow

AgentGlowView::AgentGlowView() {
  SetPaintToLayer();
  layer()->SetFillsBoundsOpaquely(false);
  SetCanProcessEventsWithinSubtree(false);
  SetVisible(false);
  throb_.SetThrobDuration(base::Milliseconds(1800));
}

AgentGlowView::~AgentGlowView() = default;

void AgentGlowView::SetGlowActive(bool active, bool pulse) {
  active_ = active;
  SetVisible(active);
  if (active && pulse) {
    if (!throb_.is_animating()) {
      throb_.StartThrobbing(-1);
    }
  } else {
    throb_.Stop();
    pulse_ = 1.0f;
    SchedulePaint();
  }
}

void AgentGlowView::AnimationProgressed(const gfx::Animation* animation) {
  // Only the soft glow breathes; the crisp edge stays solid.
  pulse_ = static_cast<float>(throb_.GetCurrentValue());
  SchedulePaint();
}

namespace {
gfx::RectF Inset(const gfx::Rect& bounds, float inset) {
  gfx::RectF rect(bounds);
  rect.Inset(inset);
  return rect;
}
}  // namespace

void AgentGlowView::OnPaint(gfx::Canvas* canvas) {
  const gfx::Rect bounds = GetLocalBounds();
  cc::PaintFlags flags;
  flags.setStyle(cc::PaintFlags::kStroke_Style);
  flags.setStrokeWidth(1);
  flags.setAntiAlias(false);
  // A soft glow that fades towards the middle of the window, then a crisp edge.
  const float breath = 0.65f + 0.35f * pulse_;
  for (int i = kGlowWidth - 1; i >= kBorderWidth; --i) {
    const float t = 1.0f - static_cast<float>(i) / kGlowWidth;
    flags.setColor(SkColorSetA(
        kGlowBlue, static_cast<SkAlpha>(190.0f * t * t * breath)));
    canvas->DrawRect(Inset(bounds, i + 0.5f), flags);
  }
  flags.setColor(kBorderBlue);
  for (int i = 0; i < kBorderWidth; ++i) {
    canvas->DrawRect(Inset(bounds, i + 0.5f), flags);
  }
}

BEGIN_METADATA(AgentGlowView)
END_METADATA

// -------------------------------------------------------------- the cursor

AgentCursorView::AgentCursorView() {
  MakeLayeredAndTransparent(this);
  SetSize(gfx::Size(kSize, kSize));
  SetVisible(false);
}

AgentCursorView::~AgentCursorView() = default;

void AgentCursorView::OnPaint(gfx::Canvas* canvas) {
  // The actor overlay's pointer, as a polygon: tip at the top left.
  SkPathBuilder builder;
  builder.moveTo(0, 0)
      .lineTo(0, 17)
      .lineTo(4.6f, 13.2f)
      .lineTo(8.2f, 21)
      .lineTo(11.2f, 19.7f)
      .lineTo(7.6f, 12.2f)
      .lineTo(13.2f, 12.2f)
      .close();
  const SkPath path = builder.detach();
  canvas->Save();
  canvas->Translate(gfx::Vector2d(kTipOffset, kTipOffset));
  // A blue halo, like the actor overlay's drop shadow.
  cc::PaintFlags halo;
  halo.setAntiAlias(true);
  halo.setStyle(cc::PaintFlags::kStroke_Style);
  halo.setStrokeJoin(cc::PaintFlags::kRound_Join);
  halo.setStrokeWidth(7);
  halo.setColor(SkColorSetA(kGlowBlue, 70));
  canvas->DrawPath(path, halo);
  halo.setStrokeWidth(4);
  halo.setColor(SkColorSetA(kBorderBlue, 120));
  canvas->DrawPath(path, halo);
  cc::PaintFlags outline;
  outline.setAntiAlias(true);
  outline.setStyle(cc::PaintFlags::kStroke_Style);
  outline.setStrokeJoin(cc::PaintFlags::kRound_Join);
  outline.setStrokeWidth(2);
  outline.setColor(SK_ColorWHITE);
  canvas->DrawPath(path, outline);
  cc::PaintFlags fill;
  fill.setAntiAlias(true);
  fill.setStyle(cc::PaintFlags::kFill_Style);
  fill.setColor(SK_ColorBLACK);
  canvas->DrawPath(path, fill);
  canvas->Restore();
}

BEGIN_METADATA(AgentCursorView)
END_METADATA

AgentClickRingView::AgentClickRingView() {
  MakeLayeredAndTransparent(this);
  SetSize(gfx::Size(kSize, kSize));
  SetVisible(false);
}

AgentClickRingView::~AgentClickRingView() = default;

void AgentClickRingView::OnPaint(gfx::Canvas* canvas) {
  cc::PaintFlags flags;
  flags.setAntiAlias(true);
  flags.setStyle(cc::PaintFlags::kStroke_Style);
  flags.setStrokeWidth(3);
  flags.setColor(kBorderBlue);
  canvas->DrawCircle(gfx::PointF(kSize / 2.0f, kSize / 2.0f), kSize / 2.0f - 3,
                     flags);
  flags.setStyle(cc::PaintFlags::kFill_Style);
  flags.setColor(SkColorSetA(kGlowBlue, 60));
  canvas->DrawCircle(gfx::PointF(kSize / 2.0f, kSize / 2.0f), kSize / 2.0f - 3,
                     flags);
}

BEGIN_METADATA(AgentClickRingView)
END_METADATA

AgentCursorChipView::AgentCursorChipView() {
  MakeLayeredAndTransparent(this);
  SetOrientation(::views::BoxLayout::Orientation::kHorizontal);
  SetInsideBorderInsets(gfx::Insets::VH(4, 10));
  SetBackground(::views::CreateRoundedRectBackground(SK_ColorWHITE, 9));
  SetBorder(::views::CreateRoundedRectBorder(1, 9, kBorderBlue));
  label_ = AddChildView(std::make_unique<::views::Label>());
  label_->SetEnabledColor(SkColorSetRGB(0x20, 0x21, 0x24));
  label_->SetAutoColorReadabilityEnabled(false);
  label_->SetSubpixelRenderingEnabled(false);
  label_->SetBackgroundColor(SK_ColorWHITE);
  label_->SetElideBehavior(gfx::ELIDE_TAIL);
  label_->SetMaximumWidthSingleLine(kMaxWidth - 22);
  SetVisible(false);
}

AgentCursorChipView::~AgentCursorChipView() = default;

void AgentCursorChipView::SetText(const std::u16string& text) {
  label_->SetText(text);
}

std::u16string_view AgentCursorChipView::text() const {
  return label_->GetText();
}

BEGIN_METADATA(AgentCursorChipView)
END_METADATA

// ----------------------------------------------------------------- the bar

AgentControlBarView::Callbacks::Callbacks() = default;
AgentControlBarView::Callbacks::Callbacks(const Callbacks&) = default;
AgentControlBarView::Callbacks& AgentControlBarView::Callbacks::operator=(
    const Callbacks&) = default;
AgentControlBarView::Callbacks::~Callbacks() = default;

AgentControlBarView::AgentControlBarView(Callbacks callbacks)
    : callbacks_(std::move(callbacks)) {
  SetPaintToLayer();
  layer()->SetFillsBoundsOpaquely(false);
  SetOrientation(::views::BoxLayout::Orientation::kHorizontal);
  SetCrossAxisAlignment(::views::BoxLayout::CrossAxisAlignment::kCenter);
  SetBetweenChildSpacing(12);
  SetInsideBorderInsets(gfx::Insets::VH(10, 16));
  SetBackground(::views::CreateRoundedRectBackground(ui::kColorSysSurface, 16, 1));
  SetBorder(::views::CreateRoundedRectBorder(1, 16, ui::kColorSysOutline));
  SetAccessibleRole(ax::mojom::Role::kGroup);
  GetViewAccessibility().SetName(u"Agent control");

  dot_ = AddChildView(std::make_unique<::views::View>());
  dot_->SetPreferredSize(gfx::Size(10, 10));
  dot_->SetBackground(::views::CreateRoundedRectBackground(kBorderBlue, 5));

  auto* text_column = AddChildView(std::make_unique<::views::BoxLayoutView>());
  text_column->SetOrientation(::views::BoxLayout::Orientation::kVertical);
  text_column->SetCrossAxisAlignment(
      ::views::BoxLayout::CrossAxisAlignment::kStart);
  SetFlexForView(text_column, 1);
  auto* status_row =
      text_column->AddChildView(std::make_unique<::views::BoxLayoutView>());
  status_row->SetOrientation(::views::BoxLayout::Orientation::kHorizontal);
  status_row->SetCrossAxisAlignment(
      ::views::BoxLayout::CrossAxisAlignment::kCenter);
  status_label_ = status_row->AddChildView(std::make_unique<::views::Label>());
  status_label_->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  status_label_->SetTextStyle(::views::style::STYLE_BODY_3_MEDIUM);
  status_label_->SetElideBehavior(gfx::ELIDE_TAIL);
  status_label_->SetMaximumWidthSingleLine(kMaxWidth - 260);
  status_label_->SetEnabledColor(ui::kColorSysOnSurface);
  // A label of its own, so that status and announcements keep their texts.
  profile_label_ = status_row->AddChildView(std::make_unique<::views::Label>());
  profile_label_->SetTextStyle(::views::style::STYLE_BODY_5);
  profile_label_->SetElideBehavior(gfx::ELIDE_TAIL);
  profile_label_->SetMaximumWidthSingleLine(140);
  profile_label_->SetEnabledColor(ui::kColorSysOnSurfaceSubtle);
  profile_label_->SetVisible(false);
  detail_label_ =
      text_column->AddChildView(std::make_unique<::views::Label>());
  detail_label_->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  detail_label_->SetTextStyle(::views::style::STYLE_BODY_5);
  // Whole, also when it is what an agent asks the person to do.
  detail_label_->SetMultiLine(true);
  detail_label_->SetAllowCharacterBreak(true);
  detail_label_->SetMaximumWidth(kMaxWidth - 260);
  detail_label_->SetEnabledColor(ui::kColorSysOnSurfaceSubtle);

  primary_button_ = AddChildView(std::make_unique<::views::MdTextButton>(
      base::BindRepeating(&AgentControlBarView::OnPrimaryPressed,
                          base::Unretained(this)),
      u"Take over"));
  primary_button_->SetStyle(ui::ButtonStyle::kProminent);
  stop_button_ = AddChildView(std::make_unique<::views::MdTextButton>(
      base::BindRepeating(
          [](AgentControlBarView* bar) {
            if (bar->callbacks_.stop) {
              bar->callbacks_.stop.Run();
            }
          },
          base::Unretained(this)),
      u"Stop"));
  stop_button_->GetViewAccessibility().SetName(u"Stop the agent");
}

AgentControlBarView::~AgentControlBarView() = default;

void AgentControlBarView::OnPrimaryPressed() {
  // Only the button's own press gets here: the bar is native UI, and a page
  // has no way to press it.
  if (primary_action_ == PrimaryAction::kTakeOver && callbacks_.take_over) {
    callbacks_.take_over.Run();
  } else if (primary_action_ == PrimaryAction::kHandBack &&
             callbacks_.hand_back) {
    callbacks_.hand_back.Run();
  }
}

void AgentControlBarView::SetPresentation(const Presentation& presentation) {
  primary_action_ = presentation.primary;
  status_label_->SetText(presentation.status);
  detail_label_->SetText(presentation.detail);
  detail_label_->SetVisible(!presentation.detail.empty());
  detail_label_->SetTooltipText(presentation.detail);
  profile_label_->SetText(u" \u00b7 \u2068" + presentation.profile + u"\u2069");
  profile_label_->SetVisible(!presentation.profile.empty());
  GetViewAccessibility().SetDescription(
      presentation.profile.empty() ? std::u16string()
                                   : u"Profile: " + presentation.profile,
      presentation.profile.empty()
          ? ax::mojom::DescriptionFrom::kAttributeExplicitlyEmpty
          : ax::mojom::DescriptionFrom::kAriaDescription);
  dot_->SetBackground(::views::CreateRoundedRectBackground(
      presentation.glow_visible ? kBorderBlue : kPersonGreen, 5));
  primary_button_->SetVisible(presentation.primary != PrimaryAction::kNone);
  if (presentation.primary == PrimaryAction::kHandBack) {
    primary_button_->SetText(u"Hand back");
    primary_button_->GetViewAccessibility().SetName(
        u"Hand control back to the agent");
  } else {
    primary_button_->SetText(u"Take over");
    primary_button_->GetViewAccessibility().SetName(u"Take over control");
  }
  primary_button_->SetTooltipText(
      std::u16string(primary_button_->GetText()) + u" (" +
      agent_control::TakeOverShortcutText() + u")");
  primary_button_->SetEnabled(presentation.primary_enabled);
  stop_button_->SetEnabled(presentation.stop_enabled);
  if (presentation.announcement != last_announcement_) {
    last_announcement_ = presentation.announcement;
    if (!last_announcement_.empty() && GetWidget()) {
      GetViewAccessibility().AnnounceText(last_announcement_);
    }
  }
  InvalidateLayout();
}

BEGIN_METADATA(AgentControlBarView)
END_METADATA

// -------------------------------------------------------------- the overlay

AgentControlOverlayView::AgentControlOverlayView(
    agent_control::AgentControlSession* session,
    ContentsRectProvider contents_rect,
    WatchingProvider watching)
    : session_(session),
      contents_rect_(std::move(contents_rect)),
      watching_(std::move(watching)) {
  // The overlay itself paints nothing; every part has its own layer. It is
  // added last to its parent, so it is above the page.
  SetVisible(false);
  SetEventTargeter(std::make_unique<::views::ViewTargeter>(this));
  glow_ = AddChildView(std::make_unique<AgentGlowView>());
  ring_ = AddChildView(std::make_unique<AgentClickRingView>());
  cursor_ = AddChildView(std::make_unique<AgentCursorView>());
  chip_ = AddChildView(std::make_unique<AgentCursorChipView>());
  AgentControlBarView::Callbacks callbacks;
  callbacks.take_over = base::BindRepeating(
      &agent_control::AgentControlSession::Takeover,
      base::Unretained(session_.get()));
  callbacks.hand_back = base::BindRepeating(
      &agent_control::AgentControlSession::HandBack,
      base::Unretained(session_.get()));
  callbacks.stop = base::BindRepeating(
      &agent_control::AgentControlSession::Stop,
      base::Unretained(session_.get()));
  bar_ = AddChildView(
      std::make_unique<AgentControlBarView>(std::move(callbacks)));
  session_->AddObserver(this);
  ApplyPresentation(session_->presentation());
}

AgentControlOverlayView::~AgentControlOverlayView() {
  session_->RemoveObserver(this);
}

void AgentControlOverlayView::Refresh() {
  ApplyPresentation(session_->presentation());
}

void AgentControlOverlayView::OnPresentationChanged(
    const Presentation& presentation) {
  ApplyPresentation(presentation);
}

void AgentControlOverlayView::ApplyPresentation(
    const Presentation& presentation) {
  SetVisible(presentation.bar_visible);
  const bool pulse = watching_.Run() && !gfx::Animation::PrefersReducedMotion();
  glow_->SetGlowActive(presentation.glow_visible, pulse);
  bar_->SetPresentation(presentation);
  cursor_allowed_ = presentation.cursor_allowed;
  if (!cursor_allowed_) {
    HideCursor();
  }
  InvalidateLayout();
}

void AgentControlOverlayView::Layout(PassKey) {
  const gfx::Rect local = GetLocalBounds();
  glow_->SetBoundsRect(local);
  chip_->SetSize(chip_->GetPreferredSize());
  const int available = std::max(0, local.width() - 2 * kBarSideMargin);
  const gfx::Size preferred = bar_->GetPreferredSize();
  const int width =
      std::min({AgentControlBarView::kMaxWidth, available, preferred.width()});
  const int height = bar_->GetHeightForWidth(width);
  bar_->SetBoundsRect(gfx::Rect((local.width() - width) / 2,
                                std::max(0, local.height() - height -
                                                kBarBottomMargin),
                                width, height));
}

bool AgentControlOverlayView::DoesIntersectRect(const ::views::View* target,
                                                const gfx::Rect& rect) const {
  DCHECK_EQ(target, this);
  // Only the bar can be pressed. Everything else passes through to the page
  // (and to the input gate that keeps the person's clicks away from it while an
  // agent is in control).
  return bar_->GetVisible() && bar_->bounds().Intersects(rect);
}

gfx::PointF AgentControlOverlayView::MapToWindow(
    const agent_control::ActionPosition& position,
    const gfx::Rect& contents) const {
  // The position is in the page's viewport (CSS pixels). A viewer that shows a
  // scaled picture (a cloud Space) or a zoomed page maps it through the
  // viewport size the control plane sent along.
  const double viewport_width =
      position.viewport_width.value_or(contents.width());
  const double viewport_height =
      position.viewport_height.value_or(contents.height());
  const double x = contents.x() + position.x * contents.width() / viewport_width;
  const double y =
      contents.y() + position.y * contents.height() / viewport_height;
  return gfx::PointF(
      static_cast<float>(std::clamp<double>(x, contents.x(), contents.right())),
      static_cast<float>(
          std::clamp<double>(y, contents.y(), contents.bottom())));
}

void AgentControlOverlayView::OnCursorTarget(
    const agent_control::CursorTarget& target) {
  if (!cursor_allowed_) {
    return;
  }
  gfx::Rect contents = contents_rect_.Run();
  if (contents.IsEmpty()) {
    contents = GetLocalBounds();
  }
  if (contents.IsEmpty()) {
    // No size yet (the window is not laid out): nothing to place the cursor on.
    return;
  }
  const gfx::PointF destination = MapToWindow(target.position, contents);
  const bool watching = watching_.Run();
  const bool reduced = gfx::Animation::PrefersReducedMotion();

  // A glide that was still running ends here: its action is shown as arrived so
  // the agent is not held up for it.
  if (arrival_timer_.IsRunning()) {
    arrival_timer_.Stop();
    session_->CursorPresented(arriving_action_id_);
  }

  base::TimeDelta duration;
  if (!cursor_shown_ || !cursor_target_) {
    // First move: start from the top corner nearest to the target (the actor
    // overlay does the same), unless nobody is looking or motion is reduced.
    const gfx::PointF start(
        destination.x() < contents.CenterPoint().x()
            ? static_cast<float>(contents.x())
            : static_cast<float>(contents.right()),
        static_cast<float>(contents.y()));
    cursor_target_ = start;
    cursor_->SetVisible(true);
    SetTransformAnimated(
        cursor_,
        gfx::Transform::MakeTranslation(start.x() - AgentCursorView::kTipOffset,
                                        start.y() - AgentCursorView::kTipOffset),
        base::TimeDelta());
    cursor_shown_ = true;
  }
  if (watching) {
    const gfx::Vector2dF delta = destination - *cursor_target_;
    duration = agent_control::GlideDuration(delta.Length(), reduced);
  }
  MoveCursorTo(target, destination, duration);
}

void AgentControlOverlayView::MoveCursorTo(
    const agent_control::CursorTarget& target,
    gfx::PointF destination,
    base::TimeDelta duration) {
  cursor_target_ = destination;
  cursor_->SetVisible(true);
  SetTransformAnimated(
      cursor_,
      gfx::Transform::MakeTranslation(
          destination.x() - AgentCursorView::kTipOffset,
          destination.y() - AgentCursorView::kTipOffset),
      duration);
  chip_->SetText(target.label);
  chip_->SetVisible(!target.label.empty());
  chip_->SetSize(chip_->GetPreferredSize());
  PlaceChip(destination, duration);

  const bool show_click = target.kind == agent_control::ActionKind::kClick;
  arriving_action_id_ = target.action_id;
  if (duration.is_zero()) {
    OnCursorArrived(target.action_id, show_click);
    return;
  }
  arrival_timer_.Start(
      FROM_HERE, duration,
      base::BindOnce(&AgentControlOverlayView::OnCursorArrived,
                     weak_factory_.GetWeakPtr(), target.action_id,
                     show_click));
}

void AgentControlOverlayView::PlaceChip(gfx::PointF tip,
                                        base::TimeDelta duration) {
  // To the lower right of the tip; on the other side when it would leave the
  // page area (the actor overlay's rule).
  gfx::Rect contents = contents_rect_.Run();
  if (contents.IsEmpty()) {
    contents = GetLocalBounds();
  }
  const gfx::Size size = chip_->size();
  float x = tip.x() + 20;
  float y = tip.y() + 16;
  if (x + size.width() > contents.right() &&
      tip.x() - 8 - size.width() >= contents.x()) {
    x = tip.x() - 8 - size.width();
  }
  if (y + size.height() > contents.bottom() &&
      tip.y() - 8 - size.height() >= contents.y()) {
    y = tip.y() - 8 - size.height();
  }
  SetTransformAnimated(chip_, gfx::Transform::MakeTranslation(x, y), duration);
}

void AgentControlOverlayView::OnCursorArrived(std::string action_id,
                                              bool show_click) {
  if (show_click) {
    ShowClickRing(cursor_target_.value_or(gfx::PointF()));
  }
  // The agent may click now.
  session_->CursorPresented(action_id);
}

void AgentControlOverlayView::ShowClickRing(gfx::PointF at) {
  const bool animate = watching_.Run() && !gfx::Animation::PrefersReducedMotion();
  const float half = AgentClickRingView::kSize / 2.0f;
  auto ring_transform = [&](float scale) {
    gfx::Transform transform = gfx::Transform::MakeTranslation(at.x(), at.y());
    transform.Scale(scale, scale);
    transform.Translate(-half, -half);
    return transform;
  };
  ring_->SetVisible(true);
  ring_->layer()->SetOpacity(0.95f);
  SetTransformAnimated(ring_, ring_transform(animate ? 0.4f : 1.0f),
                       base::TimeDelta());
  if (animate) {
    ui::ScopedLayerAnimationSettings settings(ring_->layer()->GetAnimator());
    settings.SetTransitionDuration(kRingDuration);
    settings.SetTweenType(gfx::Tween::EASE_OUT);
    settings.SetPreemptionStrategy(
        ui::LayerAnimator::IMMEDIATELY_SET_NEW_TARGET);
    ring_->layer()->SetTransform(ring_transform(1.6f));
    ring_->layer()->SetOpacity(0.0f);
  }
  // Reduced motion: the ring appears at once, stays a moment and goes.
  ring_timer_.Start(FROM_HERE,
                    animate ? kRingDuration : base::Milliseconds(500),
                    base::BindOnce(
                        [](base::WeakPtr<AgentControlOverlayView> view) {
                          if (view) {
                            view->ring_->SetVisible(false);
                          }
                        },
                        weak_factory_.GetWeakPtr()));
}

void AgentControlOverlayView::HideCursor() {
  if (arrival_timer_.IsRunning()) {
    arrival_timer_.Stop();
    // The agent is not held up for a cursor that is gone.
    session_->CursorPresented(arriving_action_id_);
  }
  cursor_->SetVisible(false);
  chip_->SetVisible(false);
  ring_->SetVisible(false);
  ring_timer_.Stop();
  cursor_shown_ = false;
  cursor_target_.reset();
}

BEGIN_METADATA(AgentControlOverlayView)
END_METADATA

}  // namespace cloud_chrome::views
