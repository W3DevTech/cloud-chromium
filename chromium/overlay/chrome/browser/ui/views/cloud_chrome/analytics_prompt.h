// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_ANALYTICS_PROMPT_H_
#define CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_ANALYTICS_PROMPT_H_

#include <memory>

#include "base/feature_list.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_service.h"
#include "content/public/browser/web_contents_observer.h"
#include "ui/base/interaction/element_identifier.h"
#include "ui/views/widget/widget.h"

class BrowserWindowInterface;

namespace tabs {
class TabInterface;
}

namespace cloud_chrome::views {

// Whether the browser asks about usage statistics on its own. Disabled by
// default: no dialog appears, and statistics stay off unless the person turns
// them on in Settings or on the first-run page. Tests of the dialog enable it.
BASE_DECLARE_FEATURE(kCloudChromeAnalyticsPrompt);

// The one question about usage statistics, when the feature above is enabled.
// Shown once, as a tab dialog over
// the page of the active window, never pre-ticked and with no default button:
//
//   "Share statistics" turns it on (a new random id is made).
//   "No thanks", Esc and the close button turn it off.
//
// Either answer is stored and the question is never asked again; a dialog that
// goes away without an answer (the tab was closed) leaves the question open
// and it is asked again a little later. Nothing is asked of a launch that may
// never send (automation, tests, CI): AnalyticsService::ShouldAsk() is false
// there.
//
// The controller is owned by the AnalyticsService (as its PromptHost), so it
// lives and dies with the browser process. Windows only tell it that they
// exist (MaybeStart); it picks the active normal window itself.
class AnalyticsPromptController
    : public cloud_chrome::analytics::AnalyticsService::PromptHost,
      public cloud_chrome::analytics::AnalyticsService::Observer,
      public content::WebContentsObserver {
 public:
  DECLARE_CLASS_ELEMENT_IDENTIFIER_VALUE(kShareButtonId);
  DECLARE_CLASS_ELEMENT_IDENTIFIER_VALUE(kNoThanksButtonId);
  DECLARE_CLASS_ELEMENT_IDENTIFIER_VALUE(kPrivacyLinkId);

  // A window exists. Creates the controller on first use and (when the person
  // still has to be asked) schedules the dialog. Does nothing while
  // kCloudChromeAnalyticsPrompt is disabled.
  static void MaybeStart(BrowserWindowInterface* browser);

  // The running controller, or null (nothing to ask, not started).
  static AnalyticsPromptController* Get();

  AnalyticsPromptController();
  AnalyticsPromptController(const AnalyticsPromptController&) = delete;
  AnalyticsPromptController& operator=(const AnalyticsPromptController&) =
      delete;
  ~AnalyticsPromptController() override;

  bool HasOpenDialog() const;
  ::views::Widget* dialog_widget_for_testing() { return dialog_widget_.get(); }

  // How long after a window appears (and after an unanswered dialog went away)
  // before the dialog is shown.
  void SetDelaysForTesting(base::TimeDelta first, base::TimeDelta retry);
  // Shows the dialog now when the conditions hold (tests).
  void ShowNowForTesting();
  // The link of the dialog opens the privacy page in a new tab.
  void OpenPrivacyPageForTesting();

  // AnalyticsService::Observer:
  void OnAnalyticsStateChanged() override;

  // content::WebContentsObserver:
  void WebContentsDestroyed() override;

 private:
  void Schedule(base::TimeDelta delay);
  void TryShow();
  void Show(tabs::TabInterface* tab);
  void CloseDialog();
  void OnWidgetClosing(::views::Widget::ClosedReason reason);
  void OnShare();
  void OnNoThanks();
  void OpenPrivacyPage();

  raw_ptr<cloud_chrome::analytics::AnalyticsService> service_;
  std::unique_ptr<::views::Widget> dialog_widget_;
  base::OneShotTimer timer_;
  base::TimeDelta first_delay_ = base::Seconds(3);
  base::TimeDelta retry_delay_ = base::Seconds(45);
  // Set once an answer arrived through the dialog (so closing is not a second
  // answer).
  bool answered_in_dialog_ = false;
  base::WeakPtrFactory<AnalyticsPromptController> weak_factory_{this};
};

}  // namespace cloud_chrome::views

#endif  // CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_ANALYTICS_PROMPT_H_
