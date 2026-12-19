// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/command_bar_entry.h"

#include "base/feature_list.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_entry_policy.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_features.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_service.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/embedder_browser_window_features.h"
#include "chrome/browser/ui/window_feature_controller/window_feature_controller.h"

namespace cloud_chrome::command_bar {

bool MaybeShowCommandBar(BrowserWindowInterface* browser) {
  // Cheapest check first so a disabled build touches nothing else.
  if (!browser ||
      !base::FeatureList::IsEnabled(kCloudChromeCommandBar)) {
    return false;
  }

  EmbedderBrowserWindowFeatures* features =
      EmbedderBrowserWindowFeatures::From(browser);
  CommandBarService* service =
      features ? features->command_bar_service() : nullptr;
  const WindowFeatureController* window_features =
      WindowFeatureController::From(browser);
  const Profile* profile = browser->GetProfile();

  CommandBarEntryFacts facts;
  facts.feature_enabled = true;
  facts.normal_window =
      browser->GetType() == BrowserWindowInterface::TYPE_NORMAL;
  facts.off_the_record = !profile || profile->IsOffTheRecord();
  facts.supports_tab_strip =
      window_features &&
      window_features->SupportsWindowFeature(
          WindowFeatureController::WindowFeature::kFeatureTabStrip);
  facts.has_service = !!service;
  if (!ShouldOfferCommandBar(facts)) {
    return false;
  }

  // Show() is idempotent (an open bar is focused, so key repeat opens only
  // one) and returns false for an unregistered window or a missing host, in
  // which case the stock tab is created.
  return service->Show();
}

}  // namespace cloud_chrome::command_bar
