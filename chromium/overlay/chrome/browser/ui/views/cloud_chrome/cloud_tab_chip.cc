// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/views/cloud_chrome/cloud_tab_chip.h"

#include <memory>
#include <optional>
#include <utility>

#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/strings/strcat.h"
#include "base/strings/utf_string_conversions.h"
#include "build/build_config.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_sessions.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_helper.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_targets.h"
#include "chrome/browser/ui/actions/chrome_action_id.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/page_action/page_action_controller.h"
#include "chrome/browser/ui/tabs/public/tab_features.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/views/location_bar/location_bar_view.h"
#include "components/constrained_window/constrained_window_views.h"
#include "components/tabs/public/tab_interface.h"
#include "content/public/browser/web_contents.h"
#include "ui/base/clipboard/scoped_clipboard_writer.h"
#include "ui/base/models/dialog_model.h"
#include "ui/base/mojom/dialog_button.mojom.h"
#include "ui/views/bubble/bubble_dialog_model_host.h"
#include "ui/views/widget/widget.h"

namespace cloud_chrome {
namespace {

using cloud_tabs::CloudTabHelper;
using State = CloudTabHelper::State;

constexpr base::TimeDelta kSlowStart = base::Seconds(3);

constexpr char16_t kRemoved[] = u"Removed computer";
constexpr char16_t kRemovedText[] =
    u"That computer was removed from this browser.";

#if BUILDFLAG(IS_MAC)
constexpr char16_t kOpenHere[] = u"Open on This Mac";
constexpr char16_t kBringBack[] = u"Bring Tab Back to This Mac";
constexpr char16_t kStay[] = u"Stay on this Mac";
constexpr char16_t kRunning[] =
    u"This page is running in the cloud, not on your Mac.";
#else
constexpr char16_t kOpenHere[] = u"Open on This Computer";
constexpr char16_t kBringBack[] = u"Bring Tab Back to This Computer";
constexpr char16_t kStay[] = u"Stay on this computer";
constexpr char16_t kRunning[] =
    u"This page is running in the cloud, not on your computer.";
#endif

// The name of the own computer the tab is on, or nothing for the cloud. A
// removed computer has none any more.
std::optional<std::u16string> ComputerOf(const CloudTabHelper& cloud) {
  if (cloud.machine_id() == cloud_tabs::kHostedMachineId) {
    return std::nullopt;
  }
  return base::UTF8ToUTF16(cloud_tabs::MachineName(cloud.machine_id()));
}

}  // namespace

CloudTabChip::CloudTabChip(tabs::TabInterface& tab,
                           page_actions::PageActionController& page_actions)
    : tabs::ContentsObservingTabFeature(tab), page_actions_(page_actions) {
  Watch(tab.GetContents());
}

CloudTabChip::~CloudTabChip() {
  Close(dialog_);
  Close(bubble_);
}

// static
CloudTabChip* CloudTabChip::From(tabs::TabInterface& tab) {
  return tab.GetTabFeatures() ? tab.GetTabFeatures()->cloud_tab_chip()
                              : nullptr;
}

// static
void CloudTabChip::Activate(BrowserWindowInterface* browser) {
  tabs::TabInterface* tab = browser->GetActiveTabInterface();
  if (CloudTabChip* chip = tab ? From(*tab) : nullptr) {
    chip->OnClicked();
  }
}

void CloudTabChip::OnDiscardContents(tabs::TabInterface* tab,
                                     content::WebContents* old_contents,
                                     content::WebContents* new_contents) {
  tabs::ContentsObservingTabFeature::OnDiscardContents(tab, old_contents,
                                                       new_contents);
  Watch(new_contents);
}

CloudTabHelper* CloudTabChip::helper() {
  return web_contents() ? CloudTabHelper::FromWebContents(web_contents())
                        : nullptr;
}

void CloudTabChip::Watch(content::WebContents* contents) {
  // Also the owner a restored or newly opened cloud tab connects to.
  CloudTabHelper::CreateForWebContents(contents);
  state_subscription_ =
      CloudTabHelper::FromWebContents(contents)->AddStateCallback(
          base::BindRepeating(&CloudTabChip::Update, base::Unretained(this)));
}

void CloudTabChip::Update() {
  CloudTabHelper* cloud = helper();
  if (!cloud) {
    return;
  }
  if (cloud->state() == State::kAsking) {
    if (!dialog_) {
      AskAboutTypedText();
    }
  } else {
    Close(dialog_);
  }
  const bool failed = cloud->state() == State::kFailed;
  const std::optional<std::u16string> computer = ComputerOf(*cloud);
  if (cloud->moving()) {
    Close(bubble_);
    if (!starting_) {
      SetChip(computer ? base::StrCat({u"Opening on ", *computer, u"…"})
                       : u"Opening in cloud…",
              u"Cancel the move");
      if (!slow_start_.IsRunning()) {
        slow_start_.Start(FROM_HERE, kSlowStart,
                          base::BindOnce(&CloudTabChip::ShowStarting,
                                         base::Unretained(this)));
      }
    }
  } else {
    slow_start_.Stop();
    starting_ = false;
    if (failed) {
      SetChip(u"Try again", base::UTF8ToUTF16(cloud->error()));
    } else if (cloud->showing_cloud() && !computer) {
      SetChip(u"Cloud", u"This tab is running in the cloud");
    } else if (cloud->showing_cloud() && computer->empty()) {
      SetChip(kRemoved, kRemovedText);
    } else if (cloud->showing_cloud()) {
      SetChip(*computer,
              base::StrCat({u"This tab is running on ", *computer}));
    } else {
      Close(bubble_);
      SetChip(std::u16string(), std::u16string());
    }
  }
  if (failed && !failed_ && tab().IsActivated()) {
    ShowBubble();
  }
  failed_ = failed;
}

// static
void CloudTabChip::Close(base::WeakPtr<::views::Widget>& widget) {
  // Later, as this can run inside the widget's own button handler.
  if (widget) {
    widget->Close();
    widget = nullptr;
  }
}

void CloudTabChip::ShowStarting() {
  CloudTabHelper* cloud = helper();
  if (!cloud) {
    return;
  }
  starting_ = true;
  const std::optional<std::u16string> computer = ComputerOf(*cloud);
  SetChip(computer ? base::StrCat({u"Starting on ", *computer, u"…"})
                   : u"Starting cloud…",
          u"Cancel the move");
}

void CloudTabChip::SetChip(const std::u16string& text,
                           const std::u16string& tooltip) {
  if (!page_actions_->ActionExists(kActionCloudTab)) {
    return;
  }
  text_ = text;
  tooltip_ = tooltip;
  if (text.empty()) {
    page_actions_->HideSuggestionChip(kActionCloudTab);
    page_actions_->Hide(kActionCloudTab);
    return;
  }
  page_actions_->OverrideText(kActionCloudTab, text);
  page_actions_->OverrideTooltip(kActionCloudTab, tooltip);
  page_actions_->Show(kActionCloudTab);
  page_actions_->ShowSuggestionChip(
      kActionCloudTab,
      {.should_animate = false, .should_announce_chip = true});
}

void CloudTabChip::OnClicked() {
  CloudTabHelper* cloud = helper();
  if (!cloud) {
    return;
  }
  if (cloud->moving()) {
    cloud->CancelMove();
  } else if (cloud->state() == State::kFailed) {
    Close(bubble_);
    cloud->Move(base::DoNothing());
  } else if (cloud->showing_cloud()) {
    ShowBubble();
  }
}

void CloudTabChip::AskAboutTypedText() {
  auto model =
      ui::DialogModel::Builder()
          .SetInternalName("CloudTabMoveDialog")
          .SetTitle(u"Move this tab?")
          .AddParagraph(ui::DialogModelLabel(
              u"Text you typed on this page will not move."))
          .AddOkButton(
              base::BindOnce(
                  [](base::WeakPtr<CloudTabChip> self) {
                    if (self && self->helper()) {
                      self->helper()->ConfirmMove();
                    }
                  },
                  weak_factory_.GetWeakPtr()),
              ui::DialogModel::Button::Params().SetLabel(u"Move anyway"))
          .AddCancelButton(
              base::BindOnce(
                  [](base::WeakPtr<CloudTabChip> self) {
                    if (self && self->helper() &&
                        self->helper()->state() == State::kAsking) {
                      self->helper()->CancelMove();
                    }
                  },
                  weak_factory_.GetWeakPtr()),
              ui::DialogModel::Button::Params().SetLabel(kStay))
          // Enter must not be what loses the text.
          .OverrideDefaultButton(ui::mojom::DialogButton::kCancel)
          .SetCloseActionCallback(base::BindOnce(
              [](base::WeakPtr<CloudTabChip> self) {
                if (self && self->helper() &&
                    self->helper()->state() == State::kAsking) {
                  self->helper()->CancelMove();
                }
              },
              weak_factory_.GetWeakPtr()))
          .Build();
  dialog_ =
      constrained_window::ShowWebModal(std::move(model), web_contents())
          ->GetWeakPtr();
}

void CloudTabChip::ShowBubble() {
  CloudTabHelper* cloud = helper();
  BrowserView* view = BrowserView::GetBrowserViewForBrowser(
      tab().GetBrowserWindowInterface());
  if (!cloud || !view || !view->GetLocationBarView()) {
    return;
  }
  const bool failed = cloud->state() == State::kFailed;
  const std::u16string error = base::UTF8ToUTF16(cloud->error());
  const std::optional<std::u16string> computer = ComputerOf(*cloud);
  const bool removed = computer && computer->empty();
  std::u16string title = u"Cloud tab";
  std::u16string running = kRunning;
  if (removed) {
    title = kRemoved;
    running = kRemovedText;
  } else if (computer) {
    title = *computer;
    running = base::StrCat({u"This page is running on ", *computer, u"."});
  }
  running = base::UTF8ToUTF16(
      cloud->WithBringBackNote(base::UTF16ToUTF8(running)));
  ui::DialogModel::Builder builder;
  builder.SetInternalName("CloudTabBubble")
      .SetTitle(failed ? u"The tab did not move" : title)
      .AddParagraph(ui::DialogModelLabel(failed ? error : running)
                        .set_allow_character_break())
      .AddOkButton(
          base::BindOnce(
              [](base::WeakPtr<CloudTabChip> self, bool failed) {
                if (!self || !self->helper()) {
                  return;
                }
                if (failed) {
                  self->helper()->Move(base::DoNothing());
                } else {
                  self->helper()->BringBack();
                }
              },
              weak_factory_.GetWeakPtr(), failed),
          ui::DialogModel::Button::Params().SetLabel(failed    ? u"Try again"
                                                     : removed ? kOpenHere
                                                               : kBringBack));
  if (failed) {
    builder.AddCancelButton(
        base::BindOnce(
            [](const std::u16string& text) {
              ui::ScopedClipboardWriter(ui::ClipboardBuffer::kCopyPaste)
                  .WriteText(text);
            },
            error),
        ui::DialogModel::Button::Params().SetLabel(u"Copy"));
  }
  auto host = std::make_unique<::views::BubbleDialogModelHost>(
      builder.Build(), view->GetLocationBarView(),
      ::views::BubbleBorder::TOP_RIGHT);
  Close(bubble_);
  ::views::Widget* widget =
      ::views::BubbleDialogDelegate::CreateBubbleDeprecated(
          std::move(host),
          ::views::Widget::InitParams::NATIVE_WIDGET_OWNS_WIDGET);
  bubble_ = widget->GetWeakPtr();
  widget->Show();
}

}  // namespace cloud_chrome
