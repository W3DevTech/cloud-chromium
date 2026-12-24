// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_ONBOARDING_ONBOARDING_ACTIONS_H_
#define CHROME_BROWSER_CLOUD_CHROME_ONBOARDING_ONBOARDING_ACTIONS_H_

#include <cstdint>
#include <memory>
#include <vector>

#include "base/functional/callback.h"
#include "base/observer_list.h"
#include "base/observer_list_types.h"
#include "chrome/browser/ui/webui/cloud_chrome_onboarding/cloud_chrome_onboarding.mojom.h"

namespace content {
class WebContents;
}  // namespace content

namespace cloud_chrome::onboarding {

// What chrome://cloud-chrome-onboarding can ask the browser to do, one method
// per PageHandler call. One instance per open page. Nothing here runs unless
// the person pressed something, except GetState().
class OnboardingActions {
 public:
  class Observer : public base::CheckedObserver {
   public:
    virtual void OnImportFinished(
        int32_t source_id,
        cloud_chrome_onboarding::mojom::ImportResult result) = 0;
    virtual void OnAccountChanged(
        const cloud_chrome_onboarding::mojom::AccountState& account) = 0;
  };

  using GetStateCallback = base::OnceCallback<void(
      cloud_chrome_onboarding::mojom::OnboardingStatePtr)>;
  using DefaultBrowserCallback = base::OnceCallback<void(
      cloud_chrome_onboarding::mojom::DefaultBrowserState)>;
  using CreateSpacesCallback = base::OnceCallback<void(
      std::vector<cloud_chrome_onboarding::mojom::SpaceResultPtr>)>;
  using BoolCallback = base::OnceCallback<void(bool)>;
  using AccountCallback = base::OnceCallback<void(
      cloud_chrome_onboarding::mojom::AccountStatePtr)>;
  using AnalyticsCallback = base::OnceCallback<void(
      cloud_chrome_onboarding::mojom::AnalyticsState)>;

  OnboardingActions();
  OnboardingActions(const OnboardingActions&) = delete;
  OnboardingActions& operator=(const OnboardingActions&) = delete;
  virtual ~OnboardingActions();

  void AddObserver(Observer* observer);
  void RemoveObserver(Observer* observer);

  virtual void GetState(GetStateCallback callback) = 0;
  // Ends with Observer::OnImportFinished().
  virtual void StartImport(int32_t source_id) = 0;
  virtual void SetDefaultBrowser(DefaultBrowserCallback callback) = 0;
  // `requests` holds each template at most once, in template order.
  virtual void CreateSpaces(
      std::vector<cloud_chrome_onboarding::mojom::SpaceRequestPtr> requests,
      CreateSpacesCallback callback) = 0;
  // Replies with the value read back.
  virtual void SetCloudBrowsingEnabled(bool enabled, BoolCallback callback) = 0;
  virtual void SignIn() = 0;
  virtual void CancelSignIn() = 0;
  virtual void SetSyncChoice(cloud_chrome_onboarding::mojom::SyncChoice choice,
                             bool enabled,
                             AccountCallback callback) = 0;
  virtual void SetAnalyticsEnabled(bool enabled,
                                   AnalyticsCallback callback) = 0;
  // Leaves the page for the New Tab page.
  virtual void Finish() = 0;

 protected:
  base::ObserverList<Observer> observers_;
};

using OnboardingActionsFactory =
    base::RepeatingCallback<std::unique_ptr<OnboardingActions>(
        content::WebContents*)>;

// The actions for the page shown in `web_contents`.
std::unique_ptr<OnboardingActions> CreateOnboardingActions(
    content::WebContents* web_contents);

// Pass a null callback to restore the default.
void SetOnboardingActionsFactoryForTesting(OnboardingActionsFactory factory);

}  // namespace cloud_chrome::onboarding

#endif  // CHROME_BROWSER_CLOUD_CHROME_ONBOARDING_ONBOARDING_ACTIONS_H_
