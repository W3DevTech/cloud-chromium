// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_ONBOARDING_FAKE_ONBOARDING_ACTIONS_H_
#define CHROME_BROWSER_CLOUD_CHROME_ONBOARDING_FAKE_ONBOARDING_ACTIONS_H_

#include <set>
#include <string>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "chrome/browser/cloud_chrome/onboarding/onboarding_actions.h"

namespace cloud_chrome::onboarding {

// What the fake reports and what it was asked to do. Owned by the test, so it
// survives page reloads.
struct FakeOnboardingModel {
  FakeOnboardingModel();
  ~FakeOnboardingModel();

  cloud_chrome_onboarding::mojom::OnboardingStatePtr state;
  // What asking to become the default browser leads to.
  cloud_chrome_onboarding::mojom::DefaultBrowserState default_browser_result =
      cloud_chrome_onboarding::mojom::DefaultBrowserState::kDefault;
  cloud_chrome_onboarding::mojom::ImportResult import_result =
      cloud_chrome_onboarding::mojom::ImportResult::kSucceeded;
  // Templates that CreateSpaces reports as failed.
  std::set<cloud_chrome_onboarding::mojom::SpaceTemplate> failing;

  // Every call except GetState, by name.
  std::vector<std::string> calls;
  // The templates of each CreateSpaces call.
  std::vector<std::vector<cloud_chrome_onboarding::mojom::SpaceTemplate>>
      create_requests;
};

class FakeOnboardingActions : public OnboardingActions {
 public:
  explicit FakeOnboardingActions(FakeOnboardingModel* model);
  ~FakeOnboardingActions() override;

  // OnboardingActions:
  void GetState(GetStateCallback callback) override;
  void StartImport(int32_t source_id) override;
  void SetDefaultBrowser(DefaultBrowserCallback callback) override;
  void CreateSpaces(
      std::vector<cloud_chrome_onboarding::mojom::SpaceRequestPtr> requests,
      CreateSpacesCallback callback) override;
  void SetCloudBrowsingEnabled(bool enabled, BoolCallback callback) override;
  void SignIn() override;
  void CancelSignIn() override;
  void SetSyncChoice(cloud_chrome_onboarding::mojom::SyncChoice choice,
                     bool enabled,
                     AccountCallback callback) override;
  void SetAnalyticsEnabled(bool enabled, AnalyticsCallback callback) override;
  void Finish() override;

 private:
  void FinishImport(int32_t source_id);

  const raw_ptr<FakeOnboardingModel> model_;
  base::WeakPtrFactory<FakeOnboardingActions> weak_factory_{this};
};

}  // namespace cloud_chrome::onboarding

#endif  // CHROME_BROWSER_CLOUD_CHROME_ONBOARDING_FAKE_ONBOARDING_ACTIONS_H_
