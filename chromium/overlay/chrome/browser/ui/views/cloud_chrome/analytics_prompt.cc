// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/views/cloud_chrome/analytics_prompt.h"

#include <memory>
#include <utility>

#include "base/functional/bind.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_browser.h"
#include "chrome/browser/cloud_chrome/first_run_landing.h"
#include "chrome/browser/cloud_chrome/onboarding/onboarding_host.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/tab_list/tab_list_interface.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/tabs/public/tab_dialog_manager.h"
#include "components/tabs/public/tab_interface.h"
#include "content/public/browser/page_navigator.h"
#include "content/public/browser/web_contents.h"
#include "ui/base/interaction/element_identifier.h"
#include "ui/base/mojom/dialog_button.mojom.h"
#include "ui/base/mojom/ui_base_types.mojom-shared.h"
#include "ui/base/mojom/window_open_disposition.mojom.h"
#include "ui/base/models/dialog_model.h"
#include "ui/base/page_transition_types.h"
#include "ui/views/bubble/bubble_dialog_model_host.h"
#include "ui/views/controls/link.h"
#include "ui/views/layout/layout_provider.h"
#include "ui/views/view_class_properties.h"

namespace cloud_chrome::views {

BASE_FEATURE(kCloudChromeAnalyticsPrompt, base::FEATURE_DISABLED_BY_DEFAULT);

namespace {

constexpr char16_t kTitle[] = u"Share anonymous usage statistics?";
constexpr char16_t kWhatIsCounted[] =
    u"CloudChromium can count which features are used, and a fixed error code "
    u"when something fails, together with this version and your operating "
    u"system. It uses a random number that is not linked to your account or "
    u"System ID.";
constexpr char16_t kWhatIsNever[] =
    u"It never sends web addresses, page titles, searches, names of Spaces or "
    u"tabs, prompts, page content, screenshots, your email or your System ID.";
constexpr char16_t kYouChoose[] =
    u"Nothing is sent unless you choose Share statistics. You can change this "
    u"at any time in Settings, under CloudChromium account.";
constexpr char16_t kShareLabel[] = u"Share statistics";
constexpr char16_t kNoThanksLabel[] = u"No thanks";
constexpr char16_t kLinkLabel[] = u"What is collected and how it is handled";

// Whether any tab of any window shows the first-run page. It asks the same
// question itself, and another tab is active during its sign-in.
bool IsOnboardingOpen() {
  const GURL onboarding(cloud_chrome::kOnboardingUrl);
  // In its own window, or in a tab.
  bool open = cloud_chrome::onboarding::OnboardingHost::Get() != nullptr;
  GlobalBrowserCollection::GetInstance()->ForEach(
      [&](BrowserWindowInterface* window) {
        if (TabListInterface* tabs = TabListInterface::From(window)) {
          for (tabs::TabInterface* tab : tabs->GetAllTabs()) {
            content::WebContents* contents = tab ? tab->GetContents() : nullptr;
            if (!contents) {
              continue;
            }
            const GURL& url = contents->GetLastCommittedURL();
            open |= url.SchemeIs(onboarding.scheme()) &&
                    url.host() == onboarding.host();
          }
        }
        return !open;
      });
  return open;
}

}  // namespace

DEFINE_CLASS_ELEMENT_IDENTIFIER_VALUE(AnalyticsPromptController,
                                      kShareButtonId);
DEFINE_CLASS_ELEMENT_IDENTIFIER_VALUE(AnalyticsPromptController,
                                      kNoThanksButtonId);
DEFINE_CLASS_ELEMENT_IDENTIFIER_VALUE(AnalyticsPromptController,
                                      kPrivacyLinkId);

// static
void AnalyticsPromptController::MaybeStart(BrowserWindowInterface* browser) {
  if (!base::FeatureList::IsEnabled(kCloudChromeAnalyticsPrompt)) {
    return;
  }
  cloud_chrome::analytics::AnalyticsService* service =
      cloud_chrome::analytics::GetAnalyticsService();
  if (!service || !service->started() || !service->ShouldAsk()) {
    return;
  }
  if (browser->GetType() != BrowserWindowInterface::TYPE_NORMAL) {
    return;
  }
  AnalyticsPromptController* controller = Get();
  if (!controller) {
    auto owned = std::make_unique<AnalyticsPromptController>();
    controller = owned.get();
    service->SetPromptHost(std::move(owned));
  }
  if (!controller->HasOpenDialog() && !controller->timer_.IsRunning()) {
    controller->Schedule(controller->first_delay_);
  }
}

// static
AnalyticsPromptController* AnalyticsPromptController::Get() {
  cloud_chrome::analytics::AnalyticsService* service =
      cloud_chrome::analytics::GetAnalyticsService();
  if (!service || !service->prompt_host()) {
    return nullptr;
  }
  return static_cast<AnalyticsPromptController*>(service->prompt_host());
}

AnalyticsPromptController::AnalyticsPromptController()
    : service_(cloud_chrome::analytics::GetAnalyticsService()) {
  service_->AddObserver(this);
}

AnalyticsPromptController::~AnalyticsPromptController() {
  service_->RemoveObserver(this);
  CloseDialog();
}

bool AnalyticsPromptController::HasOpenDialog() const {
  return dialog_widget_ && !dialog_widget_->IsClosed();
}

void AnalyticsPromptController::SetDelaysForTesting(base::TimeDelta first,
                                                    base::TimeDelta retry) {
  first_delay_ = first;
  retry_delay_ = retry;
}

void AnalyticsPromptController::ShowNowForTesting() {
  timer_.Stop();
  TryShow();
}

void AnalyticsPromptController::OpenPrivacyPageForTesting() {
  OpenPrivacyPage();
}

void AnalyticsPromptController::OnAnalyticsStateChanged() {
  // The answer arrived through Settings (or this run may no longer send): the
  // question is over.
  if (!service_->ShouldAsk()) {
    timer_.Stop();
    // An answer given in the dialog closes the dialog itself (the button's own
    // callback is still running).
    if (!answered_in_dialog_) {
      CloseDialog();
    }
  }
}

void AnalyticsPromptController::WebContentsDestroyed() {
  // The tab went away without an answer; the question is asked again later.
  CloseDialog();
  Schedule(retry_delay_);
}

void AnalyticsPromptController::Schedule(base::TimeDelta delay) {
  if (!service_->ShouldAsk()) {
    return;
  }
  timer_.Start(FROM_HERE, delay,
               base::BindOnce(&AnalyticsPromptController::TryShow,
                              base::Unretained(this)));
}

void AnalyticsPromptController::TryShow() {
  if (!service_->ShouldAsk() || HasOpenDialog()) {
    return;
  }
  if (IsOnboardingOpen()) {
    Schedule(retry_delay_);
    return;
  }
  BrowserWindowInterface* browser =
      GlobalBrowserCollection::GetInstance()->GetActiveBrowser();
  if (!browser || browser->GetType() != BrowserWindowInterface::TYPE_NORMAL ||
      browser->GetProfile()->IsOffTheRecord()) {
    Schedule(retry_delay_);
    return;
  }
  tabs::TabInterface* tab = browser->GetActiveTabInterface();
  if (!tab || !tab->GetContents() || !tab->IsVisible()) {
    Schedule(retry_delay_);
    return;
  }
  Show(tab);
}

void AnalyticsPromptController::Show(tabs::TabInterface* tab) {
  answered_in_dialog_ = false;
  const GURL privacy_url = cloud_chrome::analytics::PrivacyPageUrl();

  ui::DialogModel::Builder builder;
  builder.SetInternalName("CloudChromiumAnalyticsPrompt")
      .SetIsAlertDialog()
      .SetTitle(kTitle)
      // "Share statistics" is a deliberate act: no default button, and the
      // focus starts on "No thanks".
      .OverrideDefaultButton(ui::mojom::DialogButton::kNone)
      .SetInitiallyFocusedField(kNoThanksButtonId)
      .AddOkButton(
          base::BindOnce(&AnalyticsPromptController::OnShare,
                         weak_factory_.GetWeakPtr()),
          ui::DialogModel::Button::Params()
              .SetLabel(kShareLabel)
              .SetStyle(ui::ButtonStyle::kDefault)
              .SetId(kShareButtonId))
      .AddCancelButton(
          base::BindOnce(&AnalyticsPromptController::OnNoThanks,
                         weak_factory_.GetWeakPtr()),
          ui::DialogModel::Button::Params()
              .SetLabel(kNoThanksLabel)
              .SetStyle(ui::ButtonStyle::kDefault)
              .SetId(kNoThanksButtonId))
      .AddParagraph(ui::DialogModelLabel(std::u16string(kWhatIsCounted)))
      .AddParagraph(ui::DialogModelLabel(std::u16string(kWhatIsNever)))
      .AddParagraph(ui::DialogModelLabel(std::u16string(kYouChoose)));
  if (privacy_url.is_valid()) {
    auto link = std::make_unique<::views::Link>(std::u16string(kLinkLabel));
    link->SetCallback(base::BindRepeating(
        &AnalyticsPromptController::OpenPrivacyPage,
        weak_factory_.GetWeakPtr()));
    link->SetProperty(::views::kElementIdentifierKey, kPrivacyLinkId);
    builder.AddCustomField(
        std::make_unique<::views::BubbleDialogModelHost::CustomView>(
            std::move(link), ::views::BubbleDialogModelHost::FieldType::kText));
  }

  ::views::BubbleDialogModelHost* model_host =
      ::views::BubbleDialogModelHost::CreateModal(
          builder.Build(), ui::mojom::ModalType::kChild)
          .release();
  model_host->SetOwnershipOfNewWidget(
      ::views::Widget::InitParams::CLIENT_OWNS_WIDGET);
  model_host->set_fixed_width(
      ::views::LayoutProvider::Get()->GetDistanceMetric(
          ::views::DISTANCE_LARGE_MODAL_DIALOG_PREFERRED_WIDTH));

  auto params = std::make_unique<tabs::TabDialogManager::Params>();
  params->close_on_navigate = false;
  params->close_on_detach = false;
  params->block_new_modal = true;

  Observe(tab->GetContents());
  dialog_widget_ = tabs::TabDialogManager::From(tab)->CreateAndShowDialog(
      model_host, std::move(params));
  dialog_widget_->MakeCloseSynchronous(
      base::BindOnce(&AnalyticsPromptController::OnWidgetClosing,
                     weak_factory_.GetWeakPtr()));
}

void AnalyticsPromptController::CloseDialog() {
  Observe(nullptr);
  dialog_widget_.reset();
}

void AnalyticsPromptController::OnWidgetClosing(
    ::views::Widget::ClosedReason reason) {
  // The buttons answer through their own callbacks. Esc and the close button
  // arrive here as the reason the widget closed (the widget closes
  // synchronously, so the dialog model's own close callback never runs), and
  // both mean "No thanks". Any other reason (the tab went away, the window was
  // replaced) is not an answer.
  if (!answered_in_dialog_ &&
      (reason == ::views::Widget::ClosedReason::kEscKeyPressed ||
       reason == ::views::Widget::ClosedReason::kCloseButtonClicked)) {
    OnNoThanks();
  }
  const bool answered = answered_in_dialog_;
  CloseDialog();
  if (!answered && service_->ShouldAsk()) {
    // Closed without an answer (the tab went away, the window was replaced).
    Schedule(retry_delay_);
  }
}

void AnalyticsPromptController::OnShare() {
  if (answered_in_dialog_) {
    return;
  }
  answered_in_dialog_ = true;
  service_->SetEnabled(true);
}

void AnalyticsPromptController::OnNoThanks() {
  if (answered_in_dialog_) {
    return;
  }
  answered_in_dialog_ = true;
  service_->SetEnabled(false);
}

void AnalyticsPromptController::OpenPrivacyPage() {
  const GURL url = cloud_chrome::analytics::PrivacyPageUrl();
  if (!url.is_valid()) {
    return;
  }
  BrowserWindowInterface* browser =
      GlobalBrowserCollection::GetInstance()->GetActiveBrowser();
  if (!browser) {
    return;
  }
  tabs::TabInterface* tab = browser->GetActiveTabInterface();
  if (!tab || !tab->GetContents()) {
    return;
  }
  content::OpenURLParams params(url, content::Referrer(),
                                WindowOpenDisposition::kNewForegroundTab,
                                ui::PAGE_TRANSITION_LINK,
                                /*is_renderer_initiated=*/false);
  tab->GetContents()->OpenURL(params, /*navigation_handle_callback=*/{});
}

}  // namespace cloud_chrome::views
