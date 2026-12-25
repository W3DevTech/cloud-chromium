// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/views/cloud_chrome/space_overview_view.h"

#include <algorithm>
#include <utility>

#include "base/auto_reset.h"
#include "base/files/file_path.h"
#include "base/functional/bind.h"
#include "base/i18n/rtl.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "build/build_config.h"
#include "cc/paint/paint_flags.h"
#include "chrome/app/vector_icons/vector_icons.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_notices.h"
#include "chrome/browser/cloud_chrome/local_agent/agent_sign_in.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_service.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "chrome/browser/global_features.h"
#include "chrome/browser/cloud_chrome/spaces/space_window_switcher.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_model.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/tabs/dragging/drag_session_data.h"
#include "chrome/browser/ui/views/tabs/dragging/tab_drag_context.h"
#include "chrome/browser/ui/views/tabs/dragging/tab_drag_target.h"
#include "components/tabs/public/tab_interface.h"
#include "components/vector_icons/vector_icons.h"
#include "components/viz/common/frame_sinks/copy_output_request.h"
#include "components/viz/common/frame_sinks/copy_output_result.h"
#include "content/public/browser/web_contents.h"
#include "skia/ext/image_operations.h"
#include "third_party/skia/include/core/SkPath.h"
#include "third_party/skia/include/core/SkRRect.h"
#include "ui/base/l10n/l10n_util.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/models/image_model.h"
#include "ui/base/mojom/menu_source_type.mojom.h"
#include "ui/color/color_id.h"
#include "ui/color/color_provider.h"
#include "ui/compositor/layer.h"
#include "ui/events/event.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/animation/animation.h"
#include "ui/gfx/animation/tween.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/font_list.h"
#include "ui/gfx/geometry/rect_conversions.h"
#include "ui/gfx/geometry/skia_conversions.h"
#include "ui/gfx/geometry/transform.h"
#include "ui/gfx/image/image.h"
#include "ui/gfx/paint_vector_icon.h"
#include "ui/menus/simple_menu_model.h"
#include "ui/views/animation/animation_builder.h"
#include "ui/views/background.h"
#include "ui/views/controls/button/button.h"
#include "ui/views/controls/button/md_text_button.h"
#include "ui/views/layout/box_layout_view.h"
#include "ui/views/controls/button/image_button.h"
#include "ui/views/controls/button/image_button_factory.h"
#include "ui/views/controls/button/label_button.h"
#include "ui/views/controls/label.h"
#include "ui/views/controls/menu/menu_runner.h"
#include "ui/views/controls/textfield/textfield.h"
#include "ui/views/controls/textfield/textfield_controller.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/view_class_properties.h"
#include "ui/views/widget/widget.h"

namespace cloud_chrome::views {

namespace {

constexpr int kGridSideInset = 44;
constexpr int kGridTop = 56;
constexpr int kColumnGap = 22;
constexpr int kRowGap = 26;
constexpr int kLabelHeight = 28;
// The profile pill: its widest (a longer name is elided) and how far it
// reaches past the "+" tile, which the side inset leaves room for.
constexpr int kProfilePillMaxWidth = 280;
constexpr int kProfilePillOverhang = 28;
static_assert(kProfilePillOverhang < kGridSideInset);
constexpr int kThumbRadius = 10;
constexpr int kMaxThumbnailWidthPx = 960;
constexpr base::TimeDelta kZoomDuration = base::Milliseconds(400);
constexpr base::TimeDelta kFadeDuration = base::Milliseconds(250);
constexpr float kTileStartScale = 0.94f;

std::u16string ProfileDisplayName(Profile* profile) {
  if (!profile) {
    return std::u16string();
  }
  if (ProfileManager* manager = g_browser_process->profile_manager()) {
    if (ProfileAttributesEntry* entry =
            manager->GetProfileAttributesStorage()
                .GetProfileAttributesWithPath(profile->GetPath())) {
      // An agent's own temporary profile has an internal name.
      return entry->IsOmitted() && entry->IsEphemeral()
                 ? std::u16string(u"Empty profile")
                 : entry->GetName();
    }
  }
  return base::UTF8ToUTF16(profile->GetProfileUserName());
}

std::u16string ActiveTabTitle(BrowserWindowInterface* window) {
  tabs::TabInterface* tab = window ? window->GetActiveTabInterface() : nullptr;
  if (!tab || !tab->GetContents()) {
    return std::u16string();
  }
  return tab->GetContents()->GetTitle();
}

gfx::Transform TransformFromTo(const gfx::Rect& from, const gfx::Rect& to) {
  gfx::Transform transform;
  if (from.IsEmpty()) {
    return transform;
  }
  transform.Translate(to.x() - from.x(), to.y() - from.y());
  transform.Scale(static_cast<float>(to.width()) / from.width(),
                  static_cast<float>(to.height()) / from.height());
  return transform;
}

std::u16string QuickSwitchHint() {
#if BUILDFLAG(IS_MAC)
  return u"Hold ⌥ and press S repeatedly to quick-switch Spaces.";
#else
  return u"Hold Alt and press S repeatedly to quick-switch Spaces.";
#endif
}

bool IsAltKey(ui::KeyboardCode code) {
  return code == ui::VKEY_MENU || code == ui::VKEY_LMENU ||
         code == ui::VKEY_RMENU;
}

}  // namespace

void CaptureWidgetFrame(::views::Widget* widget,
                        base::OnceCallback<void(gfx::ImageSkia)> callback) {
  ui::Layer* layer = widget ? widget->GetLayer() : nullptr;
  if (!layer || layer->bounds().IsEmpty()) {
    std::move(callback).Run(gfx::ImageSkia());
    return;
  }
  auto request = std::make_unique<viz::CopyOutputRequest>(
      viz::CopyOutputRequest::ResultFormat::RGBA,
      viz::CopyOutputRequest::ResultDestination::kSystemMemory,
      base::BindOnce(
          [](base::OnceCallback<void(gfx::ImageSkia)> callback,
             std::unique_ptr<viz::CopyOutputResult> result) {
            if (!result || result->IsEmpty()) {
              std::move(callback).Run(gfx::ImageSkia());
              return;
            }
            auto scoped_bitmap = result->ScopedAccessSkBitmap();
            SkBitmap bitmap = scoped_bitmap.GetOutScopedBitmap();
            if (bitmap.drawsNothing()) {
              std::move(callback).Run(gfx::ImageSkia());
              return;
            }
            if (bitmap.width() > kMaxThumbnailWidthPx) {
              const int height =
                  bitmap.height() * kMaxThumbnailWidthPx / bitmap.width();
              bitmap = skia::ImageOperations::Resize(
                  bitmap, skia::ImageOperations::RESIZE_GOOD,
                  kMaxThumbnailWidthPx, std::max(1, height));
            }
            bitmap.setImmutable();
            std::move(callback).Run(
                gfx::ImageSkia::CreateFromBitmap(bitmap, 1.0f));
          },
          std::move(callback)));
  request->set_result_task_runner(
      base::SequencedTaskRunner::GetCurrentDefault());
  layer->RequestCopyOfOutput(std::move(request));
}

// Paints a Space frame (or a placeholder) clipped to rounded corners, with an
// optional outline ring.
class SpaceOverviewView::ThumbnailView : public ::views::View {
  METADATA_HEADER(ThumbnailView, ::views::View)

 public:
  ThumbnailView() = default;
  ~ThumbnailView() override = default;

  void SetImage(gfx::ImageSkia image) {
    image_ = std::move(image);
    SchedulePaint();
  }
  const gfx::ImageSkia& image() const { return image_; }
  void SetPlaceholderText(std::u16string text) {
    placeholder_text_ = std::move(text);
    SchedulePaint();
  }
  void SetRing(std::optional<ui::ColorId> color, int thickness) {
    ring_color_ = color;
    ring_thickness_ = thickness;
    SchedulePaint();
  }
  void SetDrawPlus(bool draw_plus) { draw_plus_ = draw_plus; }

  void OnPaint(gfx::Canvas* canvas) override {
    const ui::ColorProvider* colors = GetColorProvider();
    const gfx::Rect bounds = GetLocalBounds();
    SkPath clip = SkPath::RRect(
        SkRRect::MakeRectXY(gfx::RectToSkRect(bounds), kThumbRadius,
                            kThumbRadius));
    canvas->Save();
    canvas->ClipPath(clip, /*do_anti_alias=*/true);
    if (!image_.isNull()) {
      canvas->DrawImageInt(image_, 0, 0, image_.width(), image_.height(),
                           bounds.x(), bounds.y(), bounds.width(),
                           bounds.height(), /*filter=*/true);
    } else if (colors) {
      canvas->DrawColor(colors->GetColor(ui::kColorSysSurface3));
      if (draw_plus_) {
        const int size = std::min(48, bounds.height() / 2);
        const gfx::ImageSkia plus = gfx::CreateVectorIcon(
            vector_icons::kAdd2Icon, size,
            colors->GetColor(ui::kColorSysOnSurfaceSubtle));
        canvas->DrawImageInt(plus, bounds.CenterPoint().x() - size / 2,
                             bounds.CenterPoint().y() - size / 2);
      } else if (!placeholder_text_.empty()) {
        canvas->DrawStringRectWithFlags(
            placeholder_text_, gfx::FontList().DeriveWithSizeDelta(1),
            colors->GetColor(ui::kColorSysOnSurfaceSubtle),
            gfx::Rect(bounds.x() + 12, bounds.y(), bounds.width() - 24,
                      bounds.height()),
            gfx::Canvas::TEXT_ALIGN_CENTER | gfx::Canvas::MULTI_LINE);
      }
    }
    canvas->Restore();

    if (ring_color_ && colors && ring_thickness_ > 0) {
      cc::PaintFlags flags;
      flags.setAntiAlias(true);
      flags.setStyle(cc::PaintFlags::kStroke_Style);
      flags.setStrokeWidth(ring_thickness_);
      flags.setColor(colors->GetColor(*ring_color_));
      gfx::RectF ring(bounds);
      ring.Inset(ring_thickness_ / 2.0f);
      canvas->DrawRoundRect(ring, kThumbRadius, flags);
    }
  }

 private:
  gfx::ImageSkia image_;
  std::u16string placeholder_text_;
  std::optional<ui::ColorId> ring_color_;
  int ring_thickness_ = 0;
  bool draw_plus_ = false;
};

BEGIN_METADATA(SpaceOverviewView, ThumbnailView)
END_METADATA

// One Space: live or captured frame, its name and its profile.
class SpaceOverviewView::TileView : public ::views::Button,
                                    public ::views::TextfieldController {
  METADATA_HEADER(TileView, ::views::Button)

 public:
  TileView(SpaceOverviewView* overview, BrowserWindowInterface* window)
      : ::views::Button(base::BindRepeating(&TileView::OnPressed,
                                            base::Unretained(this))),
        overview_(overview),
        window_(window) {
    SetFocusBehavior(FocusBehavior::ALWAYS);
    thumbnail_ = AddChildView(std::make_unique<ThumbnailView>());
    thumbnail_->SetCanProcessEventsWithinSubtree(false);
    name_ = AddChildView(std::make_unique<::views::Label>());
    name_->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    name_->SetEnabledColor(ui::kColorSysOnSurface);
    name_->SetFontList(gfx::FontList().DeriveWithWeight(gfx::Font::Weight::MEDIUM));
    // The grid animates on its own transparent layer.
    name_->SetSubpixelRenderingEnabled(false);
    // Before the name while an agent in this Space needs the person.
    dot_ = AddChildView(std::make_unique<::views::View>());
    dot_->SetBackground(
        ::views::CreateRoundedRectBackground(ui::kColorSysPrimary, 4));
    dot_->SetCanProcessEventsWithinSubtree(false);
    profile_ = AddChildView(std::make_unique<::views::Label>());
    profile_->SetHorizontalAlignment(gfx::ALIGN_RIGHT);
    profile_->SetEnabledColor(ui::kColorSysOnSurfaceSubtle);
    profile_->SetSubpixelRenderingEnabled(false);
    name_field_ = AddChildView(std::make_unique<::views::Textfield>());
    name_field_->set_controller(this);
    name_field_->SetVisible(false);
    name_field_->GetViewAccessibility().SetName(u"Space name");
    close_ = AddChildView(::views::CreateVectorImageButtonWithNativeTheme(
        base::BindRepeating(&TileView::OnClosePressed,
                            base::Unretained(this)),
        vector_icons::kCloseIcon, 14));
    close_->SetTooltipText(u"Close Space");
    close_->GetViewAccessibility().SetName(u"Close Space");
    close_->SetVisible(false);
    // Over the picture, while an agent in this Space waits for a password.
    ask_ = AddChildView(std::make_unique<::views::BoxLayoutView>());
    ask_->SetOrientation(::views::BoxLayout::Orientation::kVertical);
    ask_->SetCrossAxisAlignment(
        ::views::BoxLayout::CrossAxisAlignment::kCenter);
    ask_->SetInsideBorderInsets(gfx::Insets::VH(6, 10));
    ask_->SetBetweenChildSpacing(4);
    ask_->SetBackground(
        ::views::CreateRoundedRectBackground(ui::kColorSysSurface, 8));
    ask_->SetPaintToLayer();
    ask_->layer()->SetFillsBoundsOpaquely(false);
    ask_label_ = ask_->AddChildView(std::make_unique<::views::Label>());
    ask_label_->SetMultiLine(true);
    ask_label_->SetAllowCharacterBreak(true);
    ask_label_->SetEnabledColor(ui::kColorSysOnSurface);
    ask_label_->SetSubpixelRenderingEnabled(false);
    type_it_ = ask_->AddChildView(std::make_unique<::views::MdTextButton>(
        base::BindRepeating(&TileView::OnTypeIt, base::Unretained(this)),
        u"Type it"));
    type_it_->SetStyle(ui::ButtonStyle::kTonal);
    ask_->SetVisible(false);
    Refresh();
  }
  ~TileView() override = default;

  ::views::MdTextButton* type_it_for_testing() const {
    return ask_->GetVisible() ? type_it_.get() : nullptr;
  }
  std::u16string ask_text_for_testing() const {
    return ask_->GetVisible() ? std::u16string(ask_label_->GetText())
                              : std::u16string();
  }

  BrowserWindowInterface* window() const { return window_; }
  ::views::Textfield* name_field() const { return name_field_; }
  ThumbnailView* thumbnail() const { return thumbnail_; }

  void Refresh() {
    spaces::SpaceWindowSwitcher* switcher = overview_->switcher_;
    const std::u16string name = switcher->GetName(window_);
    name_->SetText(name);
    const local_agent::SecretAsk* ask = overview_->AskFor(window_);
    std::u16string question;
    if (ask) {
      question = base::StrCat(
          {ask->kind == local_agent::SecretAsk::Kind::kCode
               ? u"Needs a code for \u2068"
               : u"Needs a password for \u2068",
           ask->site, u"\u2069"});
      ask_id_ = ask->id;
    }
    ask_label_->SetText(question);
    ask_->SetVisible(!!ask && !name_field_->GetVisible());
    type_it_->GetViewAccessibility().SetName(
        ask ? base::StrCat({u"Type it: ", question}) : u"Type it");
    const bool needs_you = overview_->NeedsPerson(window_);
    dot_->SetVisible(needs_you && !name_field_->GetVisible());
    const std::u16string profile = ProfileDisplayName(window_->GetProfile());
    profile_->SetText(needs_you ? u"Needs you \u00b7 " + profile : profile);
    thumbnail_->SetImage(switcher->GetThumbnail(window_));
    thumbnail_->SetPlaceholderText(ActiveTabTitle(window_));
    GetViewAccessibility().SetName(name + u", " + profile +
                                   (needs_you ? u", needs you" : u"") +
                                   (question.empty() ? u"" : u", " + question));
    InvalidateLayout();
  }

  void SetRingState(bool current, bool highlighted) {
    current_ = current;
    highlighted_ = highlighted;
    UpdateRing();
  }

  void SetEditMode(bool edit_mode) {
    if (!edit_mode && name_field_->GetVisible()) {
      CommitName();
    }
    close_->SetVisible(edit_mode);
    name_field_->SetVisible(edit_mode);
    name_->SetVisible(!edit_mode);
    dot_->SetVisible(!edit_mode && overview_->NeedsPerson(window_));
    if (edit_mode) {
      name_field_->SetText(overview_->switcher_->GetName(window_));
    }
    InvalidateLayout();
  }

  void CommitName() {
    std::u16string text(name_field_->GetText());
    {
      // The tile already shows the new name, so the overview must not rebuild
      // (and delete this tile) when the switcher reports the change.
      base::AutoReset<bool> committing(&overview_->committing_name_, true);
      overview_->switcher_->SetName(window_, std::move(text));
    }
    name_->SetText(overview_->switcher_->GetName(window_));
  }

  // views::Button:
  void Layout(PassKey) override {
    const gfx::Rect bounds = GetLocalBounds();
    const int thumb_height = std::max(0, bounds.height() - kLabelHeight);
    thumbnail_->SetBounds(0, 0, bounds.width(), thumb_height);
    const int label_y = thumb_height + 6;
    const int half = bounds.width() / 2;
    // The mark is words, so it gets the room it needs, up to two thirds.
    const int profile_x =
        dot_->GetVisible()
            ? bounds.width() - 4 -
                  std::min(profile_->GetPreferredSize().width(),
                           bounds.width() * 2 / 3)
            : half;
    const int name_x = dot_->GetVisible() ? 16 : 4;
    dot_->SetBounds(4, label_y + (kLabelHeight - 8 - 8) / 2, 8, 8);
    name_->SetBounds(name_x, label_y, std::max(0, profile_x - name_x - 8),
                     kLabelHeight - 8);
    name_field_->SetBounds(0, label_y - 2, half + 20, kLabelHeight - 4);
    profile_->SetBounds(profile_x, label_y, bounds.width() - profile_x - 4,
                        kLabelHeight - 8);
    close_->SetBounds(bounds.width() - 30, 6, 24, 24);
    const int ask_width = std::max(0, bounds.width() - 16);
    const int ask_height =
        std::min(ask_->GetHeightForWidth(ask_width), thumb_height);
    ask_->SetBounds(8, std::max(0, thumb_height - ask_height - 8), ask_width,
                    ask_height);
  }

  void OnMouseEntered(const ui::MouseEvent& event) override {
    hovered_ = true;
    UpdateRing();
  }
  void OnMouseExited(const ui::MouseEvent& event) override {
    hovered_ = false;
    UpdateRing();
  }
  bool OnMousePressed(const ui::MouseEvent& event) override {
    if (overview_->edit_mode()) {
      // In edit mode a press on the tile (its thumbnail or label gutter, not
      // the rename field or the close button, which get their own events)
      // begins a potential reorder drag. Focus moves to the tile so
      // Ctrl/Cmd+Shift+Left/Right reorder it.
      drag_active_ = true;
      RequestFocus();
      return true;
    }
    if (event.GetClickCount() == 2 &&
        event.y() >= thumbnail_->bounds().bottom()) {
      overview_->SetEditMode(true);
      name_field_->RequestFocus();
      name_field_->SelectAll(false);
      return true;
    }
    return ::views::Button::OnMousePressed(event);
  }

  bool OnMouseDragged(const ui::MouseEvent& event) override {
    if (drag_active_) {
      overview_->ContinueTileDrag(this, event);
      return true;
    }
    return ::views::Button::OnMouseDragged(event);
  }

  void OnMouseReleased(const ui::MouseEvent& event) override {
    if (drag_active_) {
      drag_active_ = false;
      overview_->EndTileDrag();
      return;
    }
    ::views::Button::OnMouseReleased(event);
  }

  void OnMouseCaptureLost() override {
    drag_active_ = false;
    ::views::Button::OnMouseCaptureLost();
  }

  bool OnKeyPressed(const ui::KeyEvent& event) override {
    if (overview_->edit_mode() && event.IsShiftDown() &&
        (event.IsControlDown() || event.IsCommandDown()) &&
        (event.key_code() == ui::VKEY_LEFT ||
         event.key_code() == ui::VKEY_RIGHT)) {
      const bool forward =
          (event.key_code() == ui::VKEY_RIGHT) != base::i18n::IsRTL();
      overview_->ReorderTileByWindow(window_, forward ? 1 : -1);
      return true;
    }
    return ::views::Button::OnKeyPressed(event);
  }

  // views::TextfieldController:
  bool HandleKeyEvent(::views::Textfield* sender,
                      const ui::KeyEvent& key_event) override {
    if (key_event.type() == ui::EventType::kKeyPressed &&
        key_event.key_code() == ui::VKEY_RETURN) {
      CommitName();
      overview_->RequestFocus();
      return true;
    }
    return false;
  }

 private:
  void OnPressed(const ui::Event& event) {
    if (overview_->edit_mode()) {
      return;
    }
    overview_->Pick(window_);
  }
  void OnClosePressed() { overview_->switcher_->CloseSpace(window_); }
  void OnTypeIt() { overview_->TypeIt(ask_id_); }

  void UpdateRing() {
    if (highlighted_) {
      thumbnail_->SetRing(ui::kColorSysPrimary, 3);
    } else if (current_) {
      thumbnail_->SetRing(hovered_ ? ui::kColorSysOnSurfaceSubtle
                                   : ui::kColorSysNeutralOutline,
                          3);
    } else if (hovered_) {
      thumbnail_->SetRing(ui::kColorSysOnSurfaceSubtle, 2);
    } else {
      thumbnail_->SetRing(ui::kColorSysTonalOutline, 1);
    }
  }

  raw_ptr<SpaceOverviewView> overview_;
  raw_ptr<BrowserWindowInterface> window_;
  raw_ptr<ThumbnailView> thumbnail_ = nullptr;
  raw_ptr<::views::Label> name_ = nullptr;
  raw_ptr<::views::View> dot_ = nullptr;
  raw_ptr<::views::Label> profile_ = nullptr;
  raw_ptr<::views::Textfield> name_field_ = nullptr;
  raw_ptr<::views::ImageButton> close_ = nullptr;
  bool current_ = false;
  bool highlighted_ = false;
  bool hovered_ = false;
  // True while this tile is being dragged to reorder in edit mode.
  bool drag_active_ = false;
  raw_ptr<::views::BoxLayoutView> ask_ = nullptr;
  raw_ptr<::views::Label> ask_label_ = nullptr;
  raw_ptr<::views::MdTextButton> type_it_ = nullptr;
  std::string ask_id_;
};

BEGIN_METADATA(SpaceOverviewView, TileView)
END_METADATA

// The trailing "+" tile. Clicking it creates a Space in the current profile;
// hovering shows the profile pill that opens "Create Space with".
class SpaceOverviewView::AddTileView : public ::views::Button {
  METADATA_HEADER(AddTileView, ::views::Button)

 public:
  explicit AddTileView(SpaceOverviewView* overview)
      : ::views::Button(base::BindRepeating(
            [](SpaceOverviewView* overview) {
              overview->CreateSpaceInProfile(nullptr);
            },
            base::Unretained(overview))),
        overview_(overview) {
    thumbnail_ = AddChildView(std::make_unique<ThumbnailView>());
    thumbnail_->SetDrawPlus(true);
    thumbnail_->SetCanProcessEventsWithinSubtree(false);
    thumbnail_->SetRing(ui::kColorSysTonalOutline, 1);
    GetViewAccessibility().SetName(u"New Space");
    SetTooltipText(u"New Space");
  }
  ~AddTileView() override = default;

  void Layout(PassKey) override {
    thumbnail_->SetBounds(0, 0, width(),
                          std::max(0, height() - kLabelHeight));
  }
  void OnMouseEntered(const ui::MouseEvent& event) override {
    overview_->profile_pill_->SetVisible(true);
  }
  void OnMouseExited(const ui::MouseEvent& event) override {
    overview_->ScheduleProfilePillUpdate();
  }

 private:
  raw_ptr<SpaceOverviewView> overview_;
  raw_ptr<ThumbnailView> thumbnail_ = nullptr;
};

BEGIN_METADATA(SpaceOverviewView, AddTileView)
END_METADATA

// SP-04: accepts a dragged tab while the overview is open. Hovering a droppable
// tile (another Space's, with a movable http(s) URL) makes the drop eligible;
// anywhere else over the overview only keeps the dragged tab attached, so a
// release inside the overlay never tears a floating window out from under it.
class SpaceOverviewView::SpaceTabDropTarget : public TabDragTarget {
 public:
  explicit SpaceTabDropTarget(SpaceOverviewView* overview)
      : overview_(overview) {}

  SpaceTabDropTarget(const SpaceTabDropTarget&) = delete;
  SpaceTabDropTarget& operator=(const SpaceTabDropTarget&) = delete;
  ~SpaceTabDropTarget() override { will_destroy_callbacks_.Notify(); }

  // TabDragTarget:
  void OnTabDragEntered() override {}

  TabDragContext* OnTabDragUpdated(
      TabDragTarget::DragController& controller,
      const gfx::Point& point_in_screen) override {
    eligible_ = false;
    in_overview_ = false;
    destination_ = nullptr;
    const DragSessionData& session = controller.GetSessionData();
    if (session.num_dragging_tabs() != 1 || !session.dragging_groups.empty()) {
      return nullptr;
    }
    content::WebContents* contents = session.source_dragged_contents();
    if (!contents) {
      return nullptr;
    }
    if (!overview_->GetBoundsInScreen().Contains(point_in_screen)) {
      return nullptr;
    }
    in_overview_ = true;
    const GURL url = contents->GetLastCommittedURL();
    BrowserWindowInterface* source =
        overview_->switcher_->GetSpaceForWebContents(contents);
    BrowserWindowInterface* destination =
        overview_->GetTileWindowAtPointInScreen(point_in_screen);
    if (source && destination && destination != source &&
        url.SchemeIsHTTPOrHTTPS() && !url.has_username() &&
        !url.has_password()) {
      destination_ = destination->GetWeakPtr();
      eligible_ = true;
    }
    // Keep the tab attached while it crosses the overview.
    return const_cast<TabDragContext*>(controller.GetAttachedContext());
  }

  void OnTabDragExited(const gfx::Point& point_in_screen) override {
    eligible_ = false;
    in_overview_ = false;
    destination_ = nullptr;
  }

  void OnTabDragEnded() override {
    eligible_ = false;
    in_overview_ = false;
    destination_ = nullptr;
  }

  bool CanDropTab() override { return eligible_; }

  bool ShouldMoveAttachedTabs() const override {
    return !eligible_ && !in_overview_;
  }

  void HandleTabDrop(TabDragTarget::DragController& controller) override {
    eligible_ = false;
    in_overview_ = false;
    // The destination Space can close between the last drag update and the
    // release; a WeakPtr (and the IsSpace/IsDeleteScheduled re-checks below)
    // keeps this from using a dangling window.
    base::WeakPtr<BrowserWindowInterface> destination_weak = destination_;
    destination_ = nullptr;
    const DragSessionData& session = controller.GetSessionData();
    content::WebContents* contents = session.source_dragged_contents();
    BrowserWindowInterface* destination = destination_weak.get();
    if (!destination || !contents || destination->IsDeleteScheduled() ||
        !overview_->switcher_->IsSpace(destination)) {
      return;
    }
    BrowserWindowInterface* source =
        overview_->switcher_->GetSpaceForWebContents(contents);
    if (!source || source == destination) {
      return;
    }
    const GURL url = contents->GetLastCommittedURL();
    if (!url.SchemeIsHTTPOrHTTPS() || url.has_username() ||
        url.has_password()) {
      return;
    }
    if (source->GetProfile() == destination->GetProfile()) {
      // Same profile: move the tab itself through the drag controller, so the
      // drag bookkeeping stays consistent. The detached tab model (with its
      // features) is inserted into the target Space's tab strip, the way
      // "Move to another window" does; the tab becomes the target's active
      // tab and the target window stays hidden.
      std::unique_ptr<tabs::TabModel> detached =
          controller.DetachTabAtForInsertion(session.source_view_index_);
      TabStripModel* target_model = destination->GetTabStripModel();
      if (!detached || !target_model) {
        return;
      }
      target_model->InsertDetachedTabAt(target_model->count(),
                                        std::move(detached),
                                        AddTabTypes::ADD_ACTIVE);
      return;
    }
    // Different profile: the URL-only transfer (see TransferTabToSpace).
    overview_->RunTabDropCallback(source, destination, contents);
  }

  base::CallbackListSubscription RegisterWillDestroyCallback(
      base::OnceClosure callback) override {
    return will_destroy_callbacks_.Add(std::move(callback));
  }

 private:
  raw_ptr<SpaceOverviewView> overview_;
  base::OnceCallbackList<void()> will_destroy_callbacks_;
  base::WeakPtr<BrowserWindowInterface> destination_;
  bool eligible_ = false;
  bool in_overview_ = false;
};

SpaceOverviewView::SpaceOverviewView(BrowserWindowInterface* browser,
                                     spaces::SpaceWindowSwitcher* switcher,
                                     ClosedCallback closed_callback)
    : browser_(browser),
      switcher_(switcher),
      closed_callback_(std::move(closed_callback)) {
  SetFocusBehavior(FocusBehavior::ALWAYS);
  SetProperty(::views::kViewIgnoredByLayoutKey, true);
  SetPaintToLayer();
  layer()->SetFillsBoundsOpaquely(true);
  SetBackground(::views::CreateSolidBackground(ui::kColorSysBase));
  GetViewAccessibility().SetRole(ax::mojom::Role::kDialog);
  GetViewAccessibility().SetName(u"Spaces");

  header_ = AddChildView(std::make_unique<::views::Label>());
  header_->SetEnabledColor(ui::kColorSysOnSurfaceSubtle);
  header_->SetFontList(
      gfx::FontList().DeriveWithSizeDelta(1).DeriveWithWeight(
          gfx::Font::Weight::SEMIBOLD));

  auto edit = ::views::CreateVectorImageButtonWithNativeTheme(
      base::BindRepeating(
          [](SpaceOverviewView* overview) {
            overview->SetEditMode(!overview->edit_mode());
          },
          base::Unretained(this)),
      vector_icons::kEditIcon, 14);
  edit->SetTooltipText(u"Edit Spaces");
  edit->GetViewAccessibility().SetName(u"Edit Spaces");
  edit_button_ = AddChildView(std::move(edit));

  auto close = ::views::CreateVectorImageButtonWithNativeTheme(
      base::BindRepeating(&SpaceOverviewView::Cancel, base::Unretained(this)),
      kGridViewIcon, 18);
  close->SetTooltipText(u"Close Spaces");
  close->GetViewAccessibility().SetName(u"Close Spaces");
  close_button_ = AddChildView(std::move(close));

  grid_ = AddChildView(std::make_unique<::views::View>());
  grid_->SetPaintToLayer();
  grid_->layer()->SetFillsBoundsOpaquely(false);

  auto hint = std::make_unique<::views::LabelButton>(
      ::views::Button::PressedCallback(), QuickSwitchHint());
  hint->SetImageModel(::views::Button::STATE_NORMAL,
                      ui::ImageModel::FromVectorIcon(
                          vector_icons::kKeyboardIcon,
                          ui::kColorSysOnSurfaceSubtle, 20));
  hint->SetEnabledTextColors(ui::kColorSysOnSurfaceSubtle);
  hint->SetBackground(::views::CreateRoundedRectBackground(
      ui::kColorSysSurface2, 12));
  hint->SetBorder(::views::CreateEmptyBorder(gfx::Insets::VH(12, 18)));
  hint->SetFocusBehavior(FocusBehavior::NEVER);
  hint->SetCanProcessEventsWithinSubtree(false);
  hint_ = AddChildView(std::move(hint));

  auto pill = std::make_unique<::views::LabelButton>(
      base::BindRepeating(&SpaceOverviewView::ShowCreateMenu,
                          base::Unretained(this)),
      std::u16string());
  pill->SetBackground(::views::CreateRoundedRectBackground(
      ui::kColorSysSurface4, 999));
  pill->SetBorder(::views::CreateEmptyBorder(gfx::Insets::VH(5, 10)));
  pill->SetEnabledTextColors(ui::kColorSysOnSurface);
  pill->SetVisible(false);
  pill->GetViewAccessibility().SetName(u"Create Space with");
  // grid_ has its own layer, which covers anything painted into this view's
  // layer. The pill overlaps a tile, so it needs a layer of its own, above the
  // grid's (it is added after grid_).
  pill->SetPaintToLayer();
  pill->layer()->SetFillsBoundsOpaquely(false);
  pill->SetTextSubpixelRenderingEnabled(false);
  // Keeps the arrow at the end of a long name.
  pill->SetElideBehavior(gfx::ELIDE_MIDDLE);
  // The pill reaches past the tile, so the pointer can leave it without
  // entering the tile again.
  profile_pill_state_subscription_ = pill->AddStateChangedCallback(
      base::BindRepeating(&SpaceOverviewView::ScheduleProfilePillUpdate,
                          base::Unretained(this)));
  profile_pill_ = AddChildView(std::move(pill));

  // SP-04: a tab dropped on another profile's Space tile transfers through the
  // switcher's URL-only transfer path; tests may override this to record the
  // request.
  tab_drop_callback_ = base::BindRepeating(
      [](spaces::SpaceWindowSwitcher* switcher, BrowserWindowInterface* source,
         BrowserWindowInterface* target, content::WebContents* contents) {
        switcher->TransferTabToSpace(source, target, contents);
      },
      base::Unretained(switcher));
  tab_drop_target_ = std::make_unique<SpaceTabDropTarget>(this);

  switcher_subscription_ = switcher_->RegisterOnChanged(base::BindRepeating(
      [](SpaceOverviewView* overview) {
        if (!overview->animating_ && !overview->closing_ &&
            !overview->reordering_ && !overview->committing_name_) {
          overview->Rebuild();
        }
      },
      base::Unretained(this)));
  if (local_agent::LocalAgentService* service =
          local_agent::LocalAgentService::Get()) {
    asks_subscription_ =
        service->sign_in().RegisterOnChanged(base::BindRepeating(
            [](SpaceOverviewView* overview) {
              for (TileView* tile : overview->tiles_) {
                tile->Refresh();
              }
            },
            base::Unretained(this)));
  }
  if (agent_control::AgentNotices* notices = Notices()) {
    notices_subscription_ = notices->RegisterOnChanged(base::BindRepeating(
        [](SpaceOverviewView* overview) {
          for (TileView* tile : overview->tiles_) {
            tile->Refresh();
          }
        },
        base::Unretained(this)));
  }
}

SpaceOverviewView::~SpaceOverviewView() = default;

const local_agent::SecretAsk* SpaceOverviewView::AskFor(
    BrowserWindowInterface* window) const {
  local_agent::LocalAgentService* service =
      local_agent::LocalAgentService::Get();
  if (!service) {
    return nullptr;
  }
  for (const local_agent::SecretAsk* ask : service->sign_in().OpenAsks()) {
    const auto space = service->GetAgentSpace(ask->space_id);
    if (space && space->window == window) {
      return ask;
    }
  }
  return nullptr;
}

void SpaceOverviewView::TypeIt(const std::string& ask_id) {
  if (local_agent::LocalAgentService* service =
          local_agent::LocalAgentService::Get()) {
    service->sign_in().BringUp(ask_id);
  }
  // Back to the person's own Space, where the card is.
  Pick(browser_);
}

::views::MdTextButton* SpaceOverviewView::tile_type_it_for_testing(
    size_t index) const {
  return index < tiles_.size() ? tiles_[index]->type_it_for_testing() : nullptr;
}

std::u16string SpaceOverviewView::tile_question_for_testing(
    size_t index) const {
  return index < tiles_.size() ? tiles_[index]->ask_text_for_testing()
                               : std::u16string();
}

agent_control::AgentNotices* SpaceOverviewView::Notices() const {
  GlobalFeatures* features = g_browser_process->GetFeatures();
  return features && features->space_browser_service()
             ? features->space_browser_service()->agent_notices()
             : nullptr;
}

bool SpaceOverviewView::NeedsPerson(BrowserWindowInterface* window) const {
  agent_control::AgentNotices* notices = Notices();
  if (!notices) {
    return false;
  }
  const auto dots = notices->Dots(browser_);
  return std::ranges::any_of(
      dots, [&](const agent_control::PersonNeed& need) {
        return need.window == window;
      });
}

BrowserWindowInterface* SpaceOverviewView::tile_window_for_testing(
    size_t index) const {
  return index < tiles_.size() ? tiles_[index]->window() : nullptr;
}

::views::View* SpaceOverviewView::add_tile_for_testing() const {
  return add_tile_;
}

::views::Textfield* SpaceOverviewView::tile_name_field_for_testing(
    size_t index) const {
  return index < tiles_.size() ? tiles_[index]->name_field() : nullptr;
}

::views::View* SpaceOverviewView::tile_view_for_testing(size_t index) const {
  return index < tiles_.size()
             ? static_cast<::views::View*>(tiles_[index].get())
             : nullptr;
}

void SpaceOverviewView::SetTabDropCallbackForTesting(
    TabDropCallback callback) {
  tab_drop_callback_ = std::move(callback);
}

BrowserWindowInterface* SpaceOverviewView::GetTileWindowAtPointInScreen(
    const gfx::Point& point_in_screen) const {
  for (TileView* tile : tiles_) {
    if (tile->GetVisible() &&
        tile->GetBoundsInScreen().Contains(point_in_screen)) {
      return tile->window();
    }
  }
  return nullptr;
}

TabDragTarget* SpaceOverviewView::GetTabDragTarget(
    const gfx::Point& point_in_screen) {
  if (!tab_drop_target_ || closing_ || animating_ || !GetVisible()) {
    return nullptr;
  }
  if (!GetBoundsInScreen().Contains(point_in_screen)) {
    return nullptr;
  }
  return tab_drop_target_.get();
}

void SpaceOverviewView::RunTabDropCallback(BrowserWindowInterface* source,
                                           BrowserWindowInterface* target,
                                           content::WebContents* contents) {
  if (tab_drop_callback_) {
    tab_drop_callback_.Run(source, target, contents);
  }
}

void SpaceOverviewView::ReorderTile(size_t from_index, size_t to_index) {
  if (from_index >= tiles_.size() || to_index >= tiles_.size() ||
      from_index == to_index) {
    return;
  }
  TileView* moved = tiles_[from_index];
  const bool had_focus = moved->HasFocus();
  {
    // The switcher change fires the change subscription; `reordering_` keeps
    // it from Rebuilding the grid and destroying `moved` mid-drag.
    base::AutoReset<bool> reordering(&reordering_, true);
    switcher_->ReorderSpace(moved->window(), to_index);
  }
  // Mirror the new order in the grid without recreating views; "+" stays last.
  grid_->ReorderChildView(moved, static_cast<int>(to_index));
  raw_ptr<TileView> moved_ref = tiles_[from_index];
  tiles_.erase(tiles_.begin() + static_cast<ptrdiff_t>(from_index));
  tiles_.insert(tiles_.begin() + static_cast<ptrdiff_t>(to_index), moved_ref);
  InvalidateLayout();
  DeprecatedLayoutImmediately();
  if (had_focus) {
    moved->RequestFocus();
  }
}

void SpaceOverviewView::ReorderTileByWindow(BrowserWindowInterface* window,
                                            int offset) {
  if (offset == 0 || tiles_.size() < 2) {
    return;
  }
  for (size_t index = 0; index < tiles_.size(); ++index) {
    if (tiles_[index]->window() != window) {
      continue;
    }
    const size_t count = tiles_.size();
    const int target =
        std::clamp(static_cast<int>(index) + offset, 0,
                   static_cast<int>(count) - 1);
    ReorderTile(index, static_cast<size_t>(target));
    return;
  }
}

size_t SpaceOverviewView::GetTileIndexAtPointInGrid(
    const gfx::Point& point_in_grid) const {
  size_t best = tiles_.size();
  int64_t best_distance_sq = 0;
  for (size_t index = 0; index < tiles_.size(); ++index) {
    const gfx::Vector2d distance =
        point_in_grid - tiles_[index]->bounds().CenterPoint();
    const int64_t distance_sq =
        static_cast<int64_t>(distance.x()) * distance.x() +
        static_cast<int64_t>(distance.y()) * distance.y();
    if (best == tiles_.size() || distance_sq < best_distance_sq) {
      best = index;
      best_distance_sq = distance_sq;
    }
  }
  return best;
}

void SpaceOverviewView::ContinueTileDrag(TileView* tile,
                                         const ui::MouseEvent& event) {
  if (!edit_mode_ || tiles_.size() < 2) {
    return;
  }
  gfx::Point point_in_grid = event.location();
  ::views::View::ConvertPointToTarget(tile, grid_, &point_in_grid);
  const size_t target = GetTileIndexAtPointInGrid(point_in_grid);
  if (target >= tiles_.size()) {
    return;
  }
  const auto current = static_cast<size_t>(std::distance(
      tiles_.begin(), std::find(tiles_.begin(), tiles_.end(), tile)));
  if (current < tiles_.size() && target != current) {
    ReorderTile(current, target);
  }
}

void SpaceOverviewView::EndTileDrag() {
  if (tiles_.empty()) {
    return;
  }
  InvalidateLayout();
}

void SpaceOverviewView::Rebuild() {
  // Drop the raw pointers before the views they point to are destroyed.
  tiles_.clear();
  add_tile_ = nullptr;
  grid_->RemoveAllChildViews();
  for (BrowserWindowInterface* window : switcher_->GetSpaces()) {
    tiles_.push_back(
        grid_->AddChildView(std::make_unique<TileView>(this, window)));
    tiles_.back()->SetEditMode(edit_mode_);
  }
  add_tile_ = grid_->AddChildView(std::make_unique<AddTileView>(this));

  Profile* profile = browser_->GetProfile();
  profile_pill_->SetText(ProfileDisplayName(profile) + u" ⌄");
  if (ProfileManager* manager = g_browser_process->profile_manager()) {
    if (ProfileAttributesEntry* entry =
            manager->GetProfileAttributesStorage().GetProfileAttributesWithPath(
                profile->GetPath())) {
      profile_pill_->SetImageModel(
          ::views::Button::STATE_NORMAL,
          ui::ImageModel::FromImage(entry->GetAvatarIcon(16)));
    }
  }
  if (highlighted_index_ && *highlighted_index_ >= tiles_.size()) {
    highlighted_index_.reset();
  }
  UpdateHeader();
  UpdateHighlight();
  InvalidateLayout();
}

void SpaceOverviewView::UpdateHeader() {
  const size_t count = tiles_.size();
  header_->SetText(base::NumberToString16(count) +
                   (count == 1 ? u" Space" : u" Spaces"));
}

size_t SpaceOverviewView::CurrentIndex() const {
  for (size_t i = 0; i < tiles_.size(); ++i) {
    if (tiles_[i]->window() == browser_) {
      return i;
    }
  }
  return 0;
}

void SpaceOverviewView::UpdateHighlight() {
  const size_t current = CurrentIndex();
  for (size_t i = 0; i < tiles_.size(); ++i) {
    tiles_[i]->SetRingState(i == current, highlighted_index_ == i);
  }
}

int SpaceOverviewView::GetColumnCount() const {
  if (width() >= 1000) {
    return 4;
  }
  if (width() >= 760) {
    return 3;
  }
  return 2;
}

gfx::Rect SpaceOverviewView::GetTileThumbBoundsInOverview(size_t index) const {
  ::views::View* tile =
      index < tiles_.size() ? static_cast<::views::View*>(tiles_[index].get())
                            : static_cast<::views::View*>(add_tile_.get());
  if (!tile) {
    return gfx::Rect();
  }
  gfx::Rect thumb(tile->width(), std::max(0, tile->height() - kLabelHeight));
  thumb.Offset(tile->x() + grid_->x(), tile->y() + grid_->y());
  return thumb;
}

void SpaceOverviewView::Layout(PassKey) {
  const gfx::Rect bounds = GetLocalBounds();
  const gfx::Size header_size = header_->GetPreferredSize();
  const int header_x = (bounds.width() - header_size.width()) / 2 - 12;
  header_->SetBounds(header_x, 16, header_size.width(), header_size.height());
  edit_button_->SetBounds(header_->bounds().right() + 6, 14, 24, 24);
  if (close_button_anchor_ && !close_button_anchor_->IsEmpty()) {
    close_button_->SetBoundsRect(*close_button_anchor_);
  } else {
    close_button_->SetBounds(bounds.width() - 46, 8, 34, 34);
  }

  const int columns = GetColumnCount();
  const int grid_width = std::max(0, bounds.width() - 2 * kGridSideInset);
  grid_->SetBounds(kGridSideInset, kGridTop, grid_width,
                   std::max(0, bounds.height() - kGridTop));
  const int tile_width =
      std::max(1, (grid_width - kColumnGap * (columns - 1)) / columns);
  const float aspect = bounds.width() > 0
                           ? static_cast<float>(bounds.height()) / bounds.width()
                           : 0.62f;
  const int thumb_height = static_cast<int>(tile_width * aspect);
  const int tile_height = thumb_height + kLabelHeight;
  int index = 0;
  for (::views::View* child : grid_->children()) {
    const int row = index / columns;
    int column = index % columns;
    if (base::i18n::IsRTL()) {
      column = columns - 1 - column;
    }
    child->SetBounds(column * (tile_width + kColumnGap),
                     row * (tile_height + kRowGap), tile_width, tile_height);
    ++index;
  }

  if (add_tile_) {
    const gfx::Rect add_thumb = GetTileThumbBoundsInOverview(tiles_.size());
    const gfx::Size pill_size = profile_pill_->GetPreferredSize();
    // No wider than the "+" tile and its overhang, so that a long name covers
    // neither the tile before it nor the window's edge. These are logical
    // coordinates, which Views mirrors in RTL.
    const int pill_width =
        std::min({pill_size.width(), kProfilePillMaxWidth,
                  add_thumb.width() + kProfilePillOverhang});
    profile_pill_->SetBounds(
        add_thumb.right() + kProfilePillOverhang - pill_width,
        add_thumb.bottom() - pill_size.height() / 2, pill_width,
        pill_size.height());
  }

  const gfx::Size hint_size = hint_->GetPreferredSize();
  hint_->SetBounds((bounds.width() - hint_size.width()) / 2,
                   bounds.height() - hint_size.height() - 22,
                   hint_size.width(), hint_size.height());
}

void SpaceOverviewView::Open(bool animate) {
  Rebuild();
  // Capture the live window before the overlay is painted over it.
  SetVisible(false);
  CaptureWidgetFrame(
      browser_->GetWindow() ? GetWidget() : nullptr,
      base::BindOnce(&SpaceOverviewView::OnCurrentFrameCaptured,
                     weak_ptr_factory_.GetWeakPtr(), animate));
}

void SpaceOverviewView::OnCurrentFrameCaptured(bool animate,
                                               gfx::ImageSkia frame) {
  if (closing_) {
    return;
  }
  if (!frame.isNull()) {
    current_frame_ = frame;
    switcher_->SetThumbnail(browser_, frame);
  }
  Rebuild();
  SetVisible(true);
  DeprecatedLayoutImmediately();
  RequestFocus();
  if (animate && !frame.isNull() && !gfx::Animation::PrefersReducedMotion()) {
    AnimateOpen(frame);
  }
}

void SpaceOverviewView::AnimateOpen(const gfx::ImageSkia& frame) {
  const size_t current = CurrentIndex();
  if (current >= tiles_.size()) {
    return;
  }
  animating_ = true;
  zoom_view_ = AddChildView(std::make_unique<ThumbnailView>());
  zoom_view_->SetImage(frame);
  zoom_view_->SetBoundsRect(GetLocalBounds());
  zoom_view_->SetPaintToLayer();
  zoom_view_->SetCanProcessEventsWithinSubtree(false);
  tiles_[current]->thumbnail()->SetVisible(false);

  gfx::Transform start_grid;
  const gfx::PointF center(grid_->width() / 2.0f, grid_->height() / 2.0f);
  start_grid.Translate(center.x() * (1 - kTileStartScale),
                       center.y() * (1 - kTileStartScale));
  start_grid.Scale(kTileStartScale, kTileStartScale);
  grid_->layer()->SetTransform(start_grid);
  grid_->layer()->SetOpacity(0.0f);

  const gfx::Transform zoom_to = TransformFromTo(
      zoom_view_->bounds(), GetTileThumbBoundsInOverview(current));
  ::views::AnimationBuilder()
      .OnEnded(base::BindOnce(
          [](base::WeakPtr<SpaceOverviewView> overview, size_t current) {
            if (!overview) {
              return;
            }
            if (overview->zoom_view_) {
              overview->RemoveChildViewT(overview->zoom_view_.ExtractAsDangling());
            }
            if (current < overview->tiles_.size()) {
              overview->tiles_[current]->thumbnail()->SetVisible(true);
            }
            overview->animating_ = false;
          },
          weak_ptr_factory_.GetWeakPtr(), current))
      .Once()
      .SetDuration(kZoomDuration)
      .SetTransform(zoom_view_.get(), zoom_to, gfx::Tween::FAST_OUT_SLOW_IN)
      .At(base::TimeDelta())
      .SetDuration(kFadeDuration)
      .SetOpacity(grid_.get(), 1.0f, gfx::Tween::EASE_OUT)
      .SetTransform(grid_.get(), gfx::Transform(), gfx::Tween::EASE_OUT);
}

void SpaceOverviewView::ZoomIntoAndFinish(size_t index,
                                          base::OnceClosure finish) {
  if (index >= tiles_.size() || gfx::Animation::PrefersReducedMotion()) {
    std::move(finish).Run();
    return;
  }
  animating_ = true;
  gfx::ImageSkia image = tiles_[index]->thumbnail()->image();
  zoom_view_ = AddChildView(std::make_unique<ThumbnailView>());
  zoom_view_->SetImage(image);
  zoom_view_->SetPlaceholderText(ActiveTabTitle(tiles_[index]->window()));
  zoom_view_->SetBoundsRect(GetLocalBounds());
  zoom_view_->SetPaintToLayer();
  zoom_view_->SetCanProcessEventsWithinSubtree(false);
  zoom_view_->layer()->SetTransform(TransformFromTo(
      zoom_view_->bounds(), GetTileThumbBoundsInOverview(index)));
  tiles_[index]->thumbnail()->SetVisible(false);

  ::views::AnimationBuilder()
      .OnEnded(std::move(finish))
      .Once()
      .SetDuration(kZoomDuration)
      .SetTransform(zoom_view_.get(), gfx::Transform(),
                    gfx::Tween::FAST_OUT_SLOW_IN)
      .At(base::TimeDelta())
      .SetDuration(kFadeDuration)
      .SetOpacity(grid_.get(), 0.0f, gfx::Tween::EASE_OUT);
}

void SpaceOverviewView::Pick(BrowserWindowInterface* window) {
  if (animating_ || closing_) {
    return;
  }
  size_t index = tiles_.size();
  for (size_t i = 0; i < tiles_.size(); ++i) {
    if (tiles_[i]->window() == window) {
      index = i;
    }
  }
  if (index == tiles_.size()) {
    return;
  }
  in_quick_switch_ = false;
  base::WeakPtr<BrowserWindowInterface> target =
      window == browser_ ? base::WeakPtr<BrowserWindowInterface>()
                         : window->GetWeakPtr();
  ZoomIntoAndFinish(
      index, base::BindOnce(
                 [](base::WeakPtr<SpaceOverviewView> overview,
                    base::WeakPtr<BrowserWindowInterface> target) {
                   if (overview) {
                     overview->FinishClose(target.get());
                   }
                 },
                 weak_ptr_factory_.GetWeakPtr(), std::move(target)));
}

void SpaceOverviewView::FinishClose(BrowserWindowInterface* target) {
  if (closing_) {
    return;
  }
  closing_ = true;
  animating_ = false;
  if (edit_mode_) {
    SetEditMode(false);
  }
  if (target) {
    // Swap first so this window is hidden before the overlay is removed.
    switcher_->SwitchTo(target);
  }
  if (closed_callback_) {
    std::move(closed_callback_).Run();
  }
}

void SpaceOverviewView::Cancel() {
  if (closing_) {
    return;
  }
  if (animating_) {
    return;
  }
  in_quick_switch_ = false;
  Pick(browser_);
}

void SpaceOverviewView::StartOrAdvanceQuickSwitch(bool reverse) {
  if (closing_ || animating_) {
    return;
  }
  if (!in_quick_switch_) {
    in_quick_switch_ = true;
    if (!GetVisible() || tiles_.empty()) {
      Rebuild();
      SetVisible(true);
      DeprecatedLayoutImmediately();
    }
    RequestFocus();
    highlighted_index_ = CurrentIndex();
  }
  if (tiles_.empty()) {
    return;
  }
  const size_t count = tiles_.size();
  const size_t from = highlighted_index_.value_or(CurrentIndex());
  size_t next = from;
  do {
    next = reverse ? (next + count - 1) % count : (next + 1) % count;
    // Not to an agent's Space the person has never opened, unless it needs
    // them. A click in the overview still goes there.
  } while (next != from &&
           spaces::SpaceBrowserService::IsAgentOnlyWindow(
               tiles_[next]->window()) &&
           !NeedsPerson(tiles_[next]->window()));
  highlighted_index_ = next;
  UpdateHighlight();
}

void SpaceOverviewView::CreateSpaceInProfile(Profile* profile) {
  if (closing_) {
    return;
  }
  if (!profile) {
    profile = browser_->GetProfile();
  }
  closing_ = true;
  switcher_->CreateSpace(profile, base::DoNothing());
  if (closed_callback_) {
    std::move(closed_callback_).Run();
  }
}

void SpaceOverviewView::CreateSpaceForProfilePath(const base::FilePath& path) {
  ProfileManager* manager = g_browser_process->profile_manager();
  if (!manager) {
    return;
  }
  if (Profile* profile = manager->GetProfileByPath(path)) {
    CreateSpaceInProfile(profile);
    return;
  }
  manager->LoadProfileByPath(
      path, /*incognito=*/false,
      base::BindOnce(
          [](base::WeakPtr<SpaceOverviewView> overview, Profile* profile) {
            if (overview && profile) {
              overview->CreateSpaceInProfile(profile);
            }
          },
          weak_ptr_factory_.GetWeakPtr()));
}

std::vector<base::FilePath> SpaceOverviewView::GetProfilePaths() const {
  std::vector<base::FilePath> paths;
  ProfileManager* manager = g_browser_process->profile_manager();
  if (!manager) {
    return paths;
  }
  for (ProfileAttributesEntry* entry :
       manager->GetProfileAttributesStorage()
           .GetAllProfilesAttributesSortedForDisplay()) {
    // Hidden profiles (a local agent's own) are not offered for new Spaces.
    if (entry->IsOmitted()) {
      continue;
    }
    paths.push_back(entry->GetPath());
  }
  return paths;
}

std::vector<std::u16string>
SpaceOverviewView::GetCreateMenuProfileNamesForTesting() const {
  std::vector<std::u16string> names;
  ProfileManager* manager = g_browser_process->profile_manager();
  for (const base::FilePath& path : GetProfilePaths()) {
    if (ProfileAttributesEntry* entry =
            manager->GetProfileAttributesStorage()
                .GetProfileAttributesWithPath(path)) {
      names.push_back(entry->GetName());
    }
  }
  return names;
}

namespace {

class CreateSpaceMenuModel : public ui::SimpleMenuModel,
                             public ui::SimpleMenuModel::Delegate {
 public:
  explicit CreateSpaceMenuModel(
      base::RepeatingCallback<void(int)> on_command)
      : ui::SimpleMenuModel(this), on_command_(std::move(on_command)) {}

  void ExecuteCommand(int command_id, int event_flags) override {
    on_command_.Run(command_id);
  }

 private:
  base::RepeatingCallback<void(int)> on_command_;
};

}  // namespace

void SpaceOverviewView::ShowCreateMenu() {
  menu_profile_paths_ = GetProfilePaths();
  auto model = std::make_unique<CreateSpaceMenuModel>(
      base::BindRepeating(&SpaceOverviewView::OnCreateMenuCommand,
                          weak_ptr_factory_.GetWeakPtr()));
  model->AddTitle(u"Create Space with");
  ProfileManager* manager = g_browser_process->profile_manager();
  for (size_t i = 0; i < menu_profile_paths_.size(); ++i) {
    ProfileAttributesEntry* entry =
        manager->GetProfileAttributesStorage().GetProfileAttributesWithPath(
            menu_profile_paths_[i]);
    if (!entry) {
      continue;
    }
    model->AddItemWithIcon(static_cast<int>(i), entry->GetName(),
                           ui::ImageModel::FromImage(entry->GetAvatarIcon(16)));
  }
  ui::SimpleMenuModel* model_ptr = model.get();
  menu_runner_ = std::make_unique<::views::MenuRunner>(
      model_ptr, ::views::MenuRunner::HAS_MNEMONICS,
      base::BindRepeating(
          [](base::WeakPtr<SpaceOverviewView> overview) {
            if (overview) {
              overview->menu_runner_.reset();
              overview->ScheduleProfilePillUpdate();
            }
          },
          weak_ptr_factory_.GetWeakPtr()));
  // The model must outlive the runner; keep it alive with the runner.
  model_ptr = model.release();
  menu_model_holder_.reset(model_ptr);
  menu_runner_->RunMenuAt(GetWidget(), nullptr,
                          profile_pill_->GetAnchorBoundsInScreen(),
                          ::views::MenuAnchorPosition::kTopLeft,
                          ui::mojom::MenuSourceType::kMouse);
}

void SpaceOverviewView::ScheduleProfilePillUpdate() {
  // Posted, so that a move between the tile and the pill has arrived.
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(&SpaceOverviewView::UpdateProfilePill,
                                weak_ptr_factory_.GetWeakPtr()));
}

void SpaceOverviewView::UpdateProfilePill() {
  // The menu is anchored to the pill and hides it when it closes.
  if (menu_runner_) {
    return;
  }
  profile_pill_->SetVisible((add_tile_ && add_tile_->IsMouseHovered()) ||
                            profile_pill_->IsMouseHovered());
}

void SpaceOverviewView::ShowCreateMenuForTesting() {
  ShowCreateMenu();
}

void SpaceOverviewView::OnCreateMenuCommand(int command_id) {
  if (command_id < 0 ||
      static_cast<size_t>(command_id) >= menu_profile_paths_.size()) {
    return;
  }
  CreateSpaceForProfilePath(menu_profile_paths_[command_id]);
}

void SpaceOverviewView::SetCloseButtonAnchor(const gfx::Rect& bounds) {
  close_button_anchor_ = bounds;
  InvalidateLayout();
}

void SpaceOverviewView::SetEditMode(bool edit_mode) {
  edit_mode_ = edit_mode;
  for (TileView* tile : tiles_) {
    tile->SetEditMode(edit_mode);
  }
}

bool SpaceOverviewView::OnKeyPressed(const ui::KeyEvent& event) {
  const bool reverse = event.IsShiftDown();
  switch (event.key_code()) {
    case ui::VKEY_S:
      if (event.IsAltDown()) {
        StartOrAdvanceQuickSwitch(reverse);
        return true;
      }
      return false;
    case ui::VKEY_ESCAPE:
      if (edit_mode_) {
        SetEditMode(false);
        return true;
      }
      highlighted_index_.reset();
      Cancel();
      return true;
    case ui::VKEY_RIGHT:
    case ui::VKEY_LEFT: {
      if (tiles_.empty()) {
        return true;
      }
      const bool forward = (event.key_code() == ui::VKEY_RIGHT) !=
                           base::i18n::IsRTL();
      const size_t count = tiles_.size();
      const size_t from = highlighted_index_.value_or(CurrentIndex());
      highlighted_index_ =
          forward ? (from + 1) % count : (from + count - 1) % count;
      UpdateHighlight();
      return true;
    }
    case ui::VKEY_RETURN:
      if (highlighted_index_ && *highlighted_index_ < tiles_.size()) {
        Pick(tiles_[*highlighted_index_]->window());
        return true;
      }
      return false;
    default:
      return false;
  }
}

bool SpaceOverviewView::OnKeyReleased(const ui::KeyEvent& event) {
  if (in_quick_switch_ && IsAltKey(event.key_code())) {
    if (highlighted_index_ && *highlighted_index_ < tiles_.size()) {
      Pick(tiles_[*highlighted_index_]->window());
    } else {
      Cancel();
    }
    return true;
  }
  return false;
}

bool SpaceOverviewView::OnMousePressed(const ui::MouseEvent& event) {
  // Swallow clicks on the backdrop so they never reach the page below.
  return true;
}

void SpaceOverviewView::OnThemeChanged() {
  ::views::View::OnThemeChanged();
  SchedulePaint();
}

BEGIN_METADATA(SpaceOverviewView)
END_METADATA

}  // namespace cloud_chrome::views
