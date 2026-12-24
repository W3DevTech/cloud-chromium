// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_ONBOARDING_CLOUD_CHROME_ONBOARDING_PAGE_HANDLER_H_
#define CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_ONBOARDING_CLOUD_CHROME_ONBOARDING_PAGE_HANDLER_H_

#include <memory>
#include <set>
#include <vector>

#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "chrome/browser/cloud_chrome/onboarding/onboarding_actions.h"
#include "chrome/browser/ui/webui/cloud_chrome_onboarding/cloud_chrome_onboarding.mojom.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "mojo/public/cpp/bindings/remote.h"

namespace cloud_chrome::onboarding {

// Forwards chrome://cloud-chrome-onboarding to OnboardingActions, after
// checking the page's input.
class CloudChromeOnboardingPageHandler
    : public cloud_chrome_onboarding::mojom::PageHandler,
      public OnboardingActions::Observer {
 public:
  CloudChromeOnboardingPageHandler(
      mojo::PendingReceiver<cloud_chrome_onboarding::mojom::PageHandler>
          receiver,
      mojo::PendingRemote<cloud_chrome_onboarding::mojom::Page> page,
      std::unique_ptr<OnboardingActions> actions);
  CloudChromeOnboardingPageHandler(const CloudChromeOnboardingPageHandler&) =
      delete;
  CloudChromeOnboardingPageHandler& operator=(
      const CloudChromeOnboardingPageHandler&) = delete;
  ~CloudChromeOnboardingPageHandler() override;

  // cloud_chrome_onboarding::mojom::PageHandler:
  void GetState(GetStateCallback callback) override;
  void StartImport(int32_t source_id) override;
  void SetDefaultBrowser(SetDefaultBrowserCallback callback) override;
  void CreateSpaces(
      std::vector<cloud_chrome_onboarding::mojom::SpaceRequestPtr> requests,
      CreateSpacesCallback callback) override;
  void SetCloudBrowsingEnabled(
      bool enabled,
      SetCloudBrowsingEnabledCallback callback) override;
  void SignIn() override;
  void CancelSignIn() override;
  void SetSyncChoice(cloud_chrome_onboarding::mojom::SyncChoice choice,
                     bool enabled,
                     SetSyncChoiceCallback callback) override;
  void SetAnalyticsEnabled(bool enabled,
                           SetAnalyticsEnabledCallback callback) override;
  void Finish() override;

  // OnboardingActions::Observer:
  void OnImportFinished(
      int32_t source_id,
      cloud_chrome_onboarding::mojom::ImportResult result) override;
  void OnAccountChanged(
      const cloud_chrome_onboarding::mojom::AccountState& account) override;

 private:
  void OnState(GetStateCallback callback,
               cloud_chrome_onboarding::mojom::OnboardingStatePtr state);

  // `receiver_` is destroyed before `actions_`, so reply callbacks the actions
  // still hold may be dropped.
  std::unique_ptr<OnboardingActions> actions_;
  // The import sources last reported to the page.
  std::set<int32_t> source_ids_;
  mojo::Remote<cloud_chrome_onboarding::mojom::Page> page_;
  mojo::Receiver<cloud_chrome_onboarding::mojom::PageHandler> receiver_;
  base::ScopedObservation<OnboardingActions, OnboardingActions::Observer>
      observation_{this};
  base::WeakPtrFactory<CloudChromeOnboardingPageHandler> weak_factory_{this};
};

}  // namespace cloud_chrome::onboarding

#endif  // CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_ONBOARDING_CLOUD_CHROME_ONBOARDING_PAGE_HANDLER_H_
