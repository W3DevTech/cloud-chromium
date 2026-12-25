// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/views/cloud_chrome/agent_secret_card_view.h"

#include <algorithm>
#include <limits>
#include <utility>

#include "base/functional/bind.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "chrome/browser/cloud_chrome/agent_control/control_view.h"
#include "components/vector_icons/vector_icons.h"
#include "ui/accessibility/ax_enums.mojom.h"
#include "ui/base/ime/text_input_type.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/ui_base_types.h"
#include "ui/color/color_id.h"
#include "ui/events/event.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/background.h"
#include "ui/views/border.h"
#include "ui/views/controls/button/checkbox.h"
#include "ui/views/controls/button/image_button.h"
#include "ui/views/controls/button/image_button_factory.h"
#include "ui/views/controls/button/md_text_button.h"
#include "ui/views/controls/label.h"
#include "ui/views/controls/scroll_view.h"
#include "ui/views/controls/textfield/textfield.h"
#include "ui/views/layout/box_layout.h"
#include "ui/views/layout/box_layout_view.h"
#include "ui/views/style/typography.h"
#include "ui/views/view_class_properties.h"
#include "ui/views/view_utils.h"

namespace cloud_chrome::views {

namespace {

using local_agent::SecretAsk;

constexpr int kRadius = 12;
// The corners that touch the toolbar and the Spaces button.
constexpr int kTopRadius = 4;
constexpr int kShadowElevation = 6;
constexpr char16_t kEmptyProfile[] =
    u"This task runs in an empty profile, so your saved passwords are not "
    u"used.";

// A name as the card shows it, which cannot reorder our words.
std::u16string Named(const std::u16string& text) {
  return base::StrCat(
      {u"\u2068",
       agent_control::SanitizeDisplayText(base::UTF16ToUTF8(text), 80),
       u"\u2069"});
}

// The site is never cut and never cleaned: the browser made it.
std::u16string Site(const std::u16string& site) {
  return base::StrCat({u"\u2068", site, u"\u2069"});
}

std::u16string Title(SecretAsk::Kind kind, const std::u16string& site) {
  return base::StrCat(
      {kind == SecretAsk::Kind::kCode ? u"Code for " : u"Password for ",
       Site(site)});
}

std::unique_ptr<::views::Label> Text(
    const std::u16string& text,
    int style = ::views::style::STYLE_BODY_5,
    ui::ColorId color = ui::kColorSysOnSurfaceSubtle) {
  auto label = std::make_unique<::views::Label>(text);
  label->SetTextStyle(style);
  label->SetEnabledColor(color);
  label->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  label->SetMultiLine(true);
  label->SetAllowCharacterBreak(true);
  return label;
}

std::unique_ptr<::views::Label> Fact(const std::u16string& text) {
  return Text(text, ::views::style::STYLE_BODY_4, ui::kColorSysOnSurface);
}

std::unique_ptr<::views::Label> Warning(const std::u16string& text) {
  return Text(text, ::views::style::STYLE_BODY_4_MEDIUM, ui::kColorSysError);
}

void SetUpCard(::views::View* view) {
  view->SetPaintToLayer();
  view->layer()->SetFillsBoundsOpaquely(false);
  const gfx::RoundedCornersF corners(kTopRadius, kTopRadius, kRadius, kRadius);
  view->SetBackground(::views::CreateRoundedRectBackground(
      ui::kColorSysSurface, corners, 0));
  view->SetBorder(
      ::views::CreateRoundedRectBorder(1, kTopRadius, ui::kColorSysOutline));
}

}  // namespace

AgentSecretCardView::Callbacks::Callbacks() = default;
AgentSecretCardView::Callbacks::Callbacks(const Callbacks&) = default;
AgentSecretCardView::Callbacks::~Callbacks() = default;

AgentSecretCardView::AgentSecretCardView(const SecretAsk& ask,
                                         Callbacks callbacks)
    : ask_id_(ask.id),
      kind_(ask.kind),
      site_(ask.site),
      shared_domain_(ask.shared_domain),
      profile_name_(ask.profile_name),
      known_username_(ask.username),
      saved_usernames_(ask.saved_usernames),
      code_boxes_(ask.code_boxes),
      callbacks_(std::move(callbacks)) {
  SetUpCard(this);
  auto* layout = SetLayoutManager(std::make_unique<::views::BoxLayout>(
      ::views::BoxLayout::Orientation::kVertical));
  layout->set_cross_axis_alignment(
      ::views::BoxLayout::CrossAxisAlignment::kStretch);
  shadow_ = std::make_unique<::views::ViewDecoration>(this);
  shadow_->SetShadow(kShadowElevation);
  shadow_->SetRoundedCornerRadius(kRadius);
  GetViewAccessibility().SetRole(ax::mojom::Role::kDialog);
  GetViewAccessibility().SetName(Title(kind_, site_),
                                 ax::mojom::NameFrom::kAttribute);
  Build(ask);
  // In a low window the words scroll, never the buttons.
  layout->SetFlexForView(scroll_, 1);
  AddPreTargetHandler(&press_watcher_);
  AddAccelerator(ui::Accelerator(ui::VKEY_ESCAPE, ui::EF_NONE));
  SetTakesKeyboard(false);
  Refresh();
}

AgentSecretCardView::~AgentSecretCardView() {
  RemovePreTargetHandler(&press_watcher_);
}

void AgentSecretCardView::Build(const SecretAsk& ask) {
  scroll_ = AddChildView(std::make_unique<::views::ScrollView>());
  scroll_->SetBackgroundColor(std::nullopt);
  scroll_->SetDrawOverflowIndicator(true);
  // Bounded, so that the contents take the card's width and their own height,
  // and scroll in a window too low for them.
  scroll_->ClipHeightTo(0, std::numeric_limits<int>::max());
  scroll_->SetHorizontalScrollBarMode(
      ::views::ScrollView::ScrollBarMode::kDisabled);
  auto content = std::make_unique<::views::BoxLayoutView>();
  content->SetOrientation(::views::BoxLayout::Orientation::kVertical);
  content->SetCrossAxisAlignment(
      ::views::BoxLayout::CrossAxisAlignment::kStretch);
  content->SetInsideBorderInsets(gfx::Insets::TLBR(12, 14, 6, 14));
  content->SetBetweenChildSpacing(6);
  content_ = scroll_->SetContents(std::move(content));

  auto* header =
      content_->AddChildView(std::make_unique<::views::BoxLayoutView>());
  header->SetCrossAxisAlignment(
      ::views::BoxLayout::CrossAxisAlignment::kStart);
  header->SetBetweenChildSpacing(8);
  auto* title = header->AddChildView(Text(Title(kind_, site_),
                                          ::views::style::STYLE_HEADLINE_5,
                                          ui::kColorSysOnSurface));
  header->SetFlexForView(title, 1);
  auto close = ::views::CreateVectorImageButtonWithNativeTheme(
      Press(base::BindRepeating(
          [](AgentSecretCardView* card) { card->callbacks_.put_away.Run(); },
          base::Unretained(this))),
      vector_icons::kCloseIcon, 14);
  close->SetPreferredSize(gfx::Size(24, 24));
  close->SetImageHorizontalAlignment(::views::ImageButton::ALIGN_CENTER);
  close->SetImageVerticalAlignment(::views::ImageButton::ALIGN_MIDDLE);
  close->SetTooltipText(u"Later");
  close->GetViewAccessibility().SetName(u"Later");
  close_ = header->AddChildView(std::move(close));
  controls_.push_back(close_);

  content_->AddChildView(Text(base::StrCat(
      {u"For the agent's task \"", Named(ask.task_name), u"\" \u00b7 ",
       ask.empty_profile ? std::u16string(u"Empty profile")
                         : Named(profile_name_)})));
  if (kind_ == SecretAsk::Kind::kUnlock) {
    content_->AddChildView(Fact(base::StrCat(
        {u"Unlock to use your saved password for ", Site(site_), u"."})));
  }
  if (kind_ == SecretAsk::Kind::kCode) {
    content_->AddChildView(Fact(
        u"Enter the code the site sent you or that your app shows. It is used "
        u"once."));
  }
  if (ask.empty_profile) {
    content_->AddChildView(Fact(kEmptyProfile));
  } else if (ask.no_saved_password) {
    content_->AddChildView(Fact(base::StrCat(
        {u"No saved password for this site in ", Named(profile_name_),
         u"."})));
  }
  new_site_ = content_->AddChildView(
      Warning(u"You have not visited this site before today"));
  if (!ask.sends_to.empty()) {
    content_->AddChildView(Warning(
        base::StrCat({u"This page sends it to ", Site(ask.sends_to)})));
  }
  if (ask.saved_failed) {
    content_->AddChildView(Warning(u"The saved password did not work"));
  } else if (ask.refused) {
    content_->AddChildView(Warning(base::StrCat(
        {u"The agent says the site did not accept the last ",
         kind_ == SecretAsk::Kind::kCode ? u"code" : u"password"})));
  }
  if (!ask.opened_from.empty()) {
    content_->AddChildView(
        Fact(base::StrCat({u"Opened from ", Site(ask.opened_from)})));
  }
  if (!ask.reason.empty()) {
    content_->AddChildView(Text(base::StrCat(
        {u"The agent says: \"\u2068", ask.reason, u"\u2069\""})));
  }
  for (const SecretAsk::OtherLogin& other : ask.other_logins) {
    auto button = std::make_unique<::views::MdTextButton>(
        Press(base::BindRepeating(
            [](AgentSecretCardView* card, const std::string& id) {
              card->callbacks_.use_other.Run(id);
            },
            base::Unretained(this), other.id)),
        base::StrCat({u"Use the password saved for ", Site(other.host), u" (",
                      Named(other.username), u")"}));
    button->SetStyle(ui::ButtonStyle::kTonal);
    button->SetElideBehavior(gfx::ELIDE_MIDDLE);
    button->SetTooltipText(base::StrCat(
        {u"Use the password saved for ", other.host, u" (", other.username,
         u")"}));
    others_.push_back(content_->AddChildView(std::move(button)));
    controls_.push_back(others_.back().get());
  }

  auto field = [this](const std::u16string& label, ::views::View* parent) {
    auto text = std::make_unique<::views::Textfield>();
    text->set_controller(this);
    text->GetViewAccessibility().SetName(label);
    auto* added = parent->AddChildView(std::move(text));
    controls_.push_back(added);
    return added;
  };
  auto caption = [this](const std::u16string& label) {
    content_->AddChildView(Text(label, ::views::style::STYLE_BODY_5,
                                ui::kColorSysOnSurface));
  };
  if (kind_ == SecretAsk::Kind::kPassword && !known_username_.empty()) {
    content_->AddChildView(
        Fact(base::StrCat({u"Account: ", Named(known_username_)})));
  }
  if (kind_ == SecretAsk::Kind::kLogin) {
    caption(u"Email or username");
    username_ = field(u"Email or username", content_);
    username_->SetText(known_username_);
  }
  if (kind_ != SecretAsk::Kind::kUnlock) {
    const bool code = kind_ == SecretAsk::Kind::kCode;
    const std::u16string label = code               ? u"Code"
                                 : ask.new_password ? u"New password"
                                 : ask.old_password ? u"Current password"
                                                    : u"Password";
    caption(label);
    auto* row =
        content_->AddChildView(std::make_unique<::views::BoxLayoutView>());
    row->SetCrossAxisAlignment(
        ::views::BoxLayout::CrossAxisAlignment::kCenter);
    row->SetBetweenChildSpacing(6);
    secret_ = field(label, row);
    row->SetFlexForView(secret_, 1);
    if (!code) {
      secret_->SetTextInputType(ui::TEXT_INPUT_TYPE_PASSWORD);
      auto show = std::make_unique<::views::MdTextButton>(
          Press(base::BindRepeating(&AgentSecretCardView::ToggleShown,
                                    base::Unretained(this))),
          u"Show");
      show->SetStyle(ui::ButtonStyle::kText);
      show->GetViewAccessibility().SetName(u"Show password");
      show_ = row->AddChildView(std::move(show));
      controls_.push_back(show_);
    }
  }
  elsewhere_ = content_->AddChildView(Warning(std::u16string()));
  elsewhere_->SetVisible(false);
  if (ask.can_save) {
    auto save = std::make_unique<::views::Checkbox>(
        std::u16string(), base::BindRepeating(&AgentSecretCardView::Refresh,
                                              base::Unretained(this)));
    save->SetMultiLine(true);
    save_ = content_->AddChildView(std::move(save));
    controls_.push_back(save_);
  }
  limit_ = content_->AddChildView(Text(std::u16string()));
  content_->AddChildView(
      Text(u"Not expecting this? Choose Don't sign in."));

  auto* more_row =
      content_->AddChildView(std::make_unique<::views::BoxLayoutView>());
  auto more = std::make_unique<::views::MdTextButton>(
      Press(base::BindRepeating(
          [](AgentSecretCardView* card) { card->callbacks_.next.Run(); },
          base::Unretained(this))),
      u"1 more waiting");
  more->SetStyle(ui::ButtonStyle::kText);
  more_ = more_row->AddChildView(std::move(more));
  more_->SetVisible(false);
  controls_.push_back(more_);

  buttons_ = AddChildView(std::make_unique<::views::BoxLayoutView>());
  auto* buttons = buttons_.get();
  buttons->SetInsideBorderInsets(gfx::Insets::TLBR(0, 14, 12, 14));
  buttons->SetMainAxisAlignment(::views::BoxLayout::MainAxisAlignment::kEnd);
  buttons->SetBetweenChildSpacing(8);
  auto decline = std::make_unique<::views::MdTextButton>(
      Press(base::BindRepeating(
          [](AgentSecretCardView* card) { card->callbacks_.decline.Run(); },
          base::Unretained(this))),
      u"Don't sign in");
  decline->SetStyle(ui::ButtonStyle::kTonal);
  decline_ = buttons->AddChildView(std::move(decline));
  controls_.push_back(decline_);
  auto fill = std::make_unique<::views::MdTextButton>(
      Press(base::BindRepeating(&AgentSecretCardView::Submit,
                                base::Unretained(this))),
      kind_ == SecretAsk::Kind::kUnlock ? u"Unlock" : u"Fill in");
  fill->SetStyle(ui::ButtonStyle::kProminent);
  fill_ = buttons->AddChildView(std::move(fill));
  controls_.push_back(fill_);
}

void AgentSecretCardView::Update(const SecretAsk& ask, size_t waiting) {
  bool changed = false;
  if (new_site_->GetVisible() != ask.new_site) {
    new_site_->SetVisible(ask.new_site);
    changed = true;
  }
  const bool more = waiting > 0;
  if (more_->GetVisible() != more) {
    more_->SetVisible(more);
    more_->parent()->SetVisible(more);
    changed = true;
  }
  more_->parent()->SetVisible(more);
  if (more) {
    more_->SetText(base::NumberToString16(waiting) + u" more waiting");
  }
  Refresh();
  if (changed) {
    InvalidateLayout();
  }
}

void AgentSecretCardView::Refresh() {
  if (save_) {
    const std::u16string username =
        username_ ? std::u16string(username_->GetText()) : known_username_;
    save_->SetText(
        std::ranges::contains(saved_usernames_, username)
            ? std::u16string(u"Replace the saved password")
            : base::StrCat({u"Save in ", Named(profile_name_),
                            u", for you and for agents"}));
  }
  std::u16string only = Site(site_);
  if (!shared_domain_.empty()) {
    only = base::StrCat({Site(shared_domain_), u" and its subdomains"});
  }
  if (kind_ == SecretAsk::Kind::kCode) {
    limit_->SetText(base::StrCat(
        {u"The browser fills this in once, only on this page of ", Site(site_),
         u". It does not show the code to the agent. The site gets it."}));
  } else if (kind_ == SecretAsk::Kind::kUnlock) {
    limit_->SetText(base::StrCat(
        {u"The browser fills it in only on ", only,
         u". It does not show the password to the agent. The site gets it."}));
  } else {
    const std::u16string until =
        save_ && save_->GetChecked()
            ? base::StrCat({u". Agents can use it in ", Named(profile_name_),
                            u" until you delete it."})
            : std::u16string(
                  u", until this agent is finished or you close the browser.");
    limit_->SetText(base::StrCat(
        {u"The browser fills this in only on ", only, until,
         u" It does not show the password to the agent. The site gets it."}));
  }
  const std::u16string other =
      secret_ && kind_ != SecretAsk::Kind::kCode
          ? callbacks_.saved_elsewhere.Run(std::u16string(secret_->GetText()))
          : std::u16string();
  const std::u16string warning =
      other.empty() ? std::u16string()
                    : base::StrCat({u"This is your saved password for ",
                                    Site(other)});
  if (warning != elsewhere_->GetText()) {
    elsewhere_->SetText(warning);
    elsewhere_->SetVisible(!warning.empty());
    if (!warning.empty()) {
      elsewhere_->GetViewAccessibility().AnnounceAlert(warning);
    }
    InvalidateLayout();
    if (parent()) {
      parent()->InvalidateLayout();
    }
  }
  fill_->SetEnabled(CanFill());
}

std::u16string AgentSecretCardView::Secret() const {
  return secret_ ? std::u16string(secret_->GetText()) : std::u16string();
}

bool AgentSecretCardView::CanFill() const {
  if (kind_ == SecretAsk::Kind::kUnlock) {
    return true;
  }
  std::u16string value = Secret();
  if (kind_ == SecretAsk::Kind::kCode) {
    base::RemoveChars(value, base::kWhitespaceUTF16, &value);
    // One character for each box of the page.
    return !value.empty() &&
           (code_boxes_ == 1 ||
            value.size() == static_cast<size_t>(code_boxes_));
  }
  // A login is both: without a user name the card would only come back.
  if (username_ && base::TrimWhitespace(username_->GetText(), base::TRIM_ALL)
                       .empty()) {
    return false;
  }
  return !value.empty();
}

bool AgentSecretCardView::Allowed(const ui::Event& event) {
  return !protector_.IsPossiblyUnintendedInteraction(event,
                                                     /*allow_key_events=*/false);
}

base::RepeatingCallback<void(const ui::Event&)> AgentSecretCardView::Press(
    base::RepeatingClosure action) {
  return base::BindRepeating(
      [](AgentSecretCardView* card, base::RepeatingClosure action,
         const ui::Event& event) {
        if (card->Allowed(event)) {
          action.Run();
        }
      },
      base::Unretained(this), std::move(action));
}

void AgentSecretCardView::Submit() {
  if (kind_ == SecretAsk::Kind::kUnlock) {
    callbacks_.unlock.Run();
    return;
  }
  if (!CanFill()) {
    return;
  }
  callbacks_.answer.Run(
      username_ ? std::u16string(username_->GetText()) : std::u16string(),
      Secret(), save_ && save_->GetChecked());
}

void AgentSecretCardView::ToggleShown() {
  const bool shown =
      secret_->GetTextInputType() == ui::TEXT_INPUT_TYPE_PASSWORD;
  secret_->SetTextInputType(shown ? ui::TEXT_INPUT_TYPE_TEXT
                                  : ui::TEXT_INPUT_TYPE_PASSWORD);
  show_->SetText(shown ? u"Hide" : u"Show");
  show_->GetViewAccessibility().SetName(shown ? u"Hide password"
                                              : u"Show password");
}

void AgentSecretCardView::Clear() {
  for (::views::Textfield* field : {username_.get(), secret_.get()}) {
    if (field) {
      field->SetText(std::u16string());
    }
  }
}

int AgentSecretCardView::FullHeight(int width) const {
  // With the border, or the last pixels would scroll.
  const int inside = width - GetInsets().width();
  return content_->GetHeightForWidth(inside) +
         buttons_->GetHeightForWidth(inside) + GetInsets().height();
}

// static
std::u16string AgentSecretCardView::Announcement(const SecretAsk& ask) {
  const std::u16string start = base::StrCat(
      {u"The agent working on ", Named(ask.task_name), u" needs "});
  switch (ask.kind) {
    case SecretAsk::Kind::kCode:
      return base::StrCat(
          {start, u"a code for ", Site(ask.site), u". Press F6 to type it."});
    case SecretAsk::Kind::kUnlock:
      return base::StrCat({start, u"your saved password for ", Site(ask.site),
                           u" unlocked. Press F6."});
    case SecretAsk::Kind::kLogin:
    case SecretAsk::Kind::kPassword:
      return base::StrCat({start, u"a password for ", Site(ask.site),
                           u". Press F6 to type it."});
  }
}

std::vector<std::u16string> AgentSecretCardView::TextsForTesting() const {
  std::vector<std::u16string> texts;
  auto walk = [&](auto&& self, const ::views::View* view) -> void {
    if (!view->GetVisible()) {
      return;
    }
    std::u16string text;
    if (const auto* label = ::views::AsViewClass<::views::Label>(view)) {
      text = label->GetText();
    } else if (const auto* button =
                   ::views::AsViewClass<::views::LabelButton>(view)) {
      text = button->GetText();
    } else {
      for (const ::views::View* child : view->children()) {
        self(self, child);
      }
      return;
    }
    std::erase_if(text,
                  [](char16_t c) { return c == 0x2068 || c == 0x2069; });
    if (!text.empty()) {
      texts.push_back(std::move(text));
    }
  };
  walk(walk, content_);
  walk(walk, buttons_);
  return texts;
}

std::vector<::views::LabelButton*>
AgentSecretCardView::other_buttons_for_testing() const {
  return std::vector<::views::LabelButton*>(others_.begin(), others_.end());
}

void AgentSecretCardView::SetTakesKeyboard(bool takes) {
  for (::views::View* control : controls_) {
    control->SetFocusBehavior(takes ? FocusBehavior::ALWAYS
                                    : FocusBehavior::NEVER);
  }
  // The scroll view is never a stop of its own.
  scroll_->SetFocusBehavior(FocusBehavior::NEVER);
}

bool AgentSecretCardView::HasFocusInside() const {
  const ::views::FocusManager* focus = GetFocusManager();
  return focus && focus->GetFocusedView() &&
         Contains(focus->GetFocusedView());
}

bool AgentSecretCardView::SetPaneFocusAndFocusDefault() {
  SetTakesKeyboard(true);
  const bool focused =
      ::views::AccessiblePaneView::SetPaneFocusAndFocusDefault();
  if (!focused) {
    SetTakesKeyboard(false);
  }
  return focused;
}

::views::View* AgentSecretCardView::GetDefaultFocusableChild() {
  if (username_ && username_->GetText().empty()) {
    return username_;
  }
  return secret_ ? static_cast<::views::View*>(secret_.get())
                 : static_cast<::views::View*>(fill_.get());
}

void AgentSecretCardView::FocusWatcher::OnDidChangeFocus(
    ::views::View* focused_before,
    ::views::View* focused_now) {
  if (focused_now && !card_->Contains(focused_now)) {
    card_->SetTakesKeyboard(false);
  }
}

void AgentSecretCardView::AddedToWidget() {
  ::views::AccessiblePaneView::AddedToWidget();
  focus_manager_ = GetFocusManager();
  if (focus_manager_) {
    focus_manager_->AddFocusChangeListener(&focus_watcher_);
  }
  protector_.VisibilityChanged(GetVisible());
}

void AgentSecretCardView::RemovedFromWidget() {
  if (focus_manager_) {
    focus_manager_->RemoveFocusChangeListener(&focus_watcher_);
    focus_manager_ = nullptr;
  }
  ::views::AccessiblePaneView::RemovedFromWidget();
}

void AgentSecretCardView::VisibilityChanged(::views::View* starting_from,
                                            bool visible) {
  ::views::AccessiblePaneView::VisibilityChanged(starting_from, visible);
  protector_.VisibilityChanged(IsDrawn());
}

void AgentSecretCardView::OnBoundsChanged(const gfx::Rect& previous_bounds) {
  ::views::AccessiblePaneView::OnBoundsChanged(previous_bounds);
  // Moved, not only grown: something else may now be under the pointer.
  if (previous_bounds.origin() != origin() && !previous_bounds.IsEmpty()) {
    protector_.MaybeUpdateViewProtectedTimeStamp(/*force=*/true);
  }
}

bool AgentSecretCardView::AcceleratorPressed(
    const ui::Accelerator& accelerator) {
  if (accelerator.key_code() == ui::VKEY_ESCAPE) {
    // With the pane's focus this gives it back to where it was.
    ::views::AccessiblePaneView::AcceleratorPressed(accelerator);
    callbacks_.put_away.Run();
    return true;
  }
  return ::views::AccessiblePaneView::AcceleratorPressed(accelerator);
}

bool AgentSecretCardView::CanHandleAccelerators() const {
  return GetVisible() && HasFocusInside();
}

bool AgentSecretCardView::HandleKeyEvent(::views::Textfield* sender,
                                         const ui::KeyEvent& event) {
  if (event.type() != ui::EventType::kKeyPressed) {
    return false;
  }
  if (event.key_code() == ui::VKEY_ESCAPE) {
    callbacks_.put_away.Run();
    return true;
  }
  if (event.key_code() == ui::VKEY_RETURN) {
    if (sender == username_ && secret_->GetText().empty()) {
      secret_->RequestFocus();
    } else if (sender == secret_ && username_ &&
               username_->GetText().empty()) {
      username_->RequestFocus();
    } else if (Allowed(event)) {
      Submit();
    }
    return true;
  }
  return false;
}

void AgentSecretCardView::ContentsChanged(::views::Textfield* sender,
                                          const std::u16string& new_contents) {
  Refresh();
}

void AgentSecretCardView::PressWatcher::OnMouseEvent(ui::MouseEvent* event) {
  if (event->type() == ui::EventType::kMousePressed) {
    card_->SetTakesKeyboard(true);
  }
}

void AgentSecretCardView::PressWatcher::OnGestureEvent(ui::GestureEvent* event) {
  if (event->type() == ui::EventType::kGestureTapDown) {
    card_->SetTakesKeyboard(true);
  }
}

BEGIN_METADATA(AgentSecretCardView)
END_METADATA

AgentSecretEndedView::AgentSecretEndedView(
    const std::u16string& text,
    base::RepeatingCallback<void(bool)> closed)
    : text_(text), closed_(std::move(closed)) {
  SetUpCard(this);
  auto* layout = SetLayoutManager(std::make_unique<::views::BoxLayout>(
      ::views::BoxLayout::Orientation::kVertical, gfx::Insets::VH(12, 14), 6));
  layout->set_cross_axis_alignment(
      ::views::BoxLayout::CrossAxisAlignment::kStretch);
  AddChildView(Fact(text_));
  AddChildView(Text(u"Press Esc or click here to go on."));
  SetFocusBehavior(FocusBehavior::ALWAYS);
  GetViewAccessibility().SetRole(ax::mojom::Role::kAlertDialog);
  GetViewAccessibility().SetName(text_, ax::mojom::NameFrom::kAttribute);
}

AgentSecretEndedView::~AgentSecretEndedView() = default;

bool AgentSecretEndedView::OnKeyPressed(const ui::KeyEvent& event) {
  if (event.key_code() == ui::VKEY_ESCAPE) {
    closed_.Run(/*focus_page=*/true);
  }
  return true;
}

bool AgentSecretEndedView::OnMousePressed(const ui::MouseEvent& event) {
  closed_.Run(/*focus_page=*/true);
  return true;
}

void AgentSecretEndedView::OnGestureEvent(ui::GestureEvent* event) {
  if (event->type() == ui::EventType::kGestureTap) {
    closed_.Run(/*focus_page=*/true);
    event->SetHandled();
  }
}

bool AgentSecretEndedView::SkipDefaultKeyEventProcessing(
    const ui::KeyEvent& event) {
  // Tab and Escape come here too, not to the focus manager or the browser.
  return true;
}

void AgentSecretEndedView::AddedToWidget() {
  focus_manager_ = GetFocusManager();
  if (focus_manager_) {
    focus_manager_->AddFocusChangeListener(this);
  }
}

void AgentSecretEndedView::RemovedFromWidget() {
  if (focus_manager_) {
    focus_manager_->RemoveFocusChangeListener(this);
    focus_manager_ = nullptr;
  }
}

void AgentSecretEndedView::OnDidChangeFocus(::views::View* focused_before,
                                            ::views::View* focused_now) {
  // Null: the window is left, and the focus comes back with it.
  if (focused_before == this && focused_now && focused_now != this) {
    closed_.Run(/*focus_page=*/false);
  }
}

BEGIN_METADATA(AgentSecretEndedView)
END_METADATA

std::unique_ptr<::views::View> CreateAgentSecretFullscreenNotice(
    SecretAsk::Kind kind) {
  auto notice = std::make_unique<::views::BoxLayoutView>();
  notice->SetInsideBorderInsets(gfx::Insets::VH(8, 12));
  notice->SetOrientation(::views::BoxLayout::Orientation::kVertical);
  notice->SetCrossAxisAlignment(
      ::views::BoxLayout::CrossAxisAlignment::kStretch);
  SetUpCard(notice.get());
  notice->SetCanProcessEventsWithinSubtree(false);
  notice->AddChildView(Fact(base::StrCat(
      {u"An agent needs ",
       kind == SecretAsk::Kind::kCode ? u"a code" : u"a password",
       u". Leave full screen to type it"})));
  return notice;
}

}  // namespace cloud_chrome::views
