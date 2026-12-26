// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_CLOUD_TAB_CHIP_H_
#define CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_CLOUD_TAB_CHIP_H_

#include <string>

#include "base/callback_list.h"
#include "base/memory/raw_ref.h"
#include "base/memory/weak_ptr.h"
#include "base/timer/timer.h"
#include "chrome/browser/ui/tabs/contents_observing_tab_feature.h"
#include "ui/views/widget/widget.h"

class BrowserWindowInterface;

namespace page_actions {
class PageActionController;
}  // namespace page_actions

namespace cloud_chrome {

namespace cloud_tabs {
class CloudTabHelper;
}  // namespace cloud_tabs

// What one tab shows about the cloud: the location bar chip, its bubble, and
// the question before typed text is left behind.
class CloudTabChip : public tabs::ContentsObservingTabFeature {
 public:
  CloudTabChip(tabs::TabInterface& tab,
               page_actions::PageActionController& page_actions);
  ~CloudTabChip() override;

  // The chip was clicked in `browser`'s active tab.
  static void Activate(BrowserWindowInterface* browser);
  static CloudTabChip* From(tabs::TabInterface& tab);

  void OnClicked();

  const std::u16string& text_for_testing() const { return text_; }
  const std::u16string& tooltip_for_testing() const { return tooltip_; }
  views::Widget* dialog_for_testing() { return dialog_.get(); }
  views::Widget* bubble_for_testing() { return bubble_.get(); }

 private:
  // tabs::ContentsObservingTabFeature:
  void OnDiscardContents(tabs::TabInterface* tab,
                         content::WebContents* old_contents,
                         content::WebContents* new_contents) override;

  cloud_tabs::CloudTabHelper* helper();
  void Watch(content::WebContents* contents);
  void Update();
  void ShowStarting();
  void SetChip(const std::u16string& text, const std::u16string& tooltip);
  void AskAboutTypedText();
  void ShowBubble();
  static void Close(base::WeakPtr<views::Widget>& widget);

  const raw_ref<page_actions::PageActionController> page_actions_;
  base::CallbackListSubscription state_subscription_;
  std::u16string text_;
  std::u16string tooltip_;
  bool failed_ = false;
  // The move has taken a while, and the chip says so.
  bool starting_ = false;
  base::OneShotTimer slow_start_;
  base::WeakPtr<views::Widget> dialog_;
  base::WeakPtr<views::Widget> bubble_;
  base::WeakPtrFactory<CloudTabChip> weak_factory_{this};
};

}  // namespace cloud_chrome

#endif  // CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_CLOUD_TAB_CHIP_H_
