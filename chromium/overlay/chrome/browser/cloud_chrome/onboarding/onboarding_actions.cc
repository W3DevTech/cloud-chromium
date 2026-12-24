// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/onboarding/onboarding_actions.h"

#include <utility>

#include "base/memory/raw_ptr.h"
#include "base/no_destructor.h"
#include "build/build_config.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/web_contents.h"
#include "ui/base/page_transition_types.h"
#include "url/gurl.h"

namespace cloud_chrome::onboarding {

namespace mojom = cloud_chrome_onboarding::mojom;

namespace {

// Stands in until the browser actions exist. Reports everything as unavailable
// and never reports success.
class UnavailableOnboardingActions : public OnboardingActions {
 public:
  explicit UnavailableOnboardingActions(content::WebContents* web_contents)
      : web_contents_(web_contents) {}

  void GetState(GetStateCallback callback) override {
    auto state = mojom::OnboardingState::New();
#if BUILDFLAG(IS_MAC)
    state->platform = mojom::Platform::kMac;
#else
    state->platform = mojom::Platform::kLinux;
#endif
    state->default_browser = mojom::DefaultBrowserState::kUnavailable;
    state->account = mojom::AccountState::New();
    state->analytics = mojom::AnalyticsState::kUnavailable;
    std::move(callback).Run(std::move(state));
  }

  void StartImport(int32_t source_id) override {
    observers_.Notify(&Observer::OnImportFinished, source_id,
                      mojom::ImportResult::kFailed);
  }

  void SetDefaultBrowser(DefaultBrowserCallback callback) override {
    std::move(callback).Run(mojom::DefaultBrowserState::kUnavailable);
  }

  void CreateSpaces(std::vector<mojom::SpaceRequestPtr> requests,
                    CreateSpacesCallback callback) override {
    std::vector<mojom::SpaceResultPtr> results;
    for (const mojom::SpaceRequestPtr& request : requests) {
      results.push_back(mojom::SpaceResult::New(
          request->template_id, mojom::SpaceResultCode::kFailed));
    }
    std::move(callback).Run(std::move(results));
  }

  void SetCloudBrowsingEnabled(bool enabled, BoolCallback callback) override {
    std::move(callback).Run(false);
  }

  void SignIn() override {}
  void CancelSignIn() override {}

  void SetSyncChoice(mojom::SyncChoice choice,
                     bool enabled,
                     AccountCallback callback) override {
    std::move(callback).Run(mojom::AccountState::New());
  }

  void SetAnalyticsEnabled(bool enabled, AnalyticsCallback callback) override {
    std::move(callback).Run(mojom::AnalyticsState::kUnavailable);
  }

  void Finish() override {
    web_contents_->GetController().LoadURL(GURL("chrome://newtab/"), {},
                                           ui::PAGE_TRANSITION_AUTO_TOPLEVEL,
                                           std::string());
  }

 private:
  // Outlives the page's handler, which owns this.
  const raw_ptr<content::WebContents> web_contents_;
};

OnboardingActionsFactory& FactoryForTesting() {
  static base::NoDestructor<OnboardingActionsFactory> factory;
  return *factory;
}

}  // namespace

OnboardingActions::OnboardingActions() = default;
OnboardingActions::~OnboardingActions() = default;

void OnboardingActions::AddObserver(Observer* observer) {
  observers_.AddObserver(observer);
}

void OnboardingActions::RemoveObserver(Observer* observer) {
  observers_.RemoveObserver(observer);
}

std::unique_ptr<OnboardingActions> CreateOnboardingActions(
    content::WebContents* web_contents) {
  if (FactoryForTesting()) {
    return FactoryForTesting().Run(web_contents);
  }
  return std::make_unique<UnavailableOnboardingActions>(web_contents);
}

void SetOnboardingActionsFactoryForTesting(OnboardingActionsFactory factory) {
  FactoryForTesting() = std::move(factory);
}

}  // namespace cloud_chrome::onboarding
