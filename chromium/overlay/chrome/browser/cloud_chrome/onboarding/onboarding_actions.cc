// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/onboarding/onboarding_actions.h"

#include <utility>

#include "base/no_destructor.h"
#include "chrome/browser/cloud_chrome/onboarding/onboarding_actions_impl.h"

namespace cloud_chrome::onboarding {

namespace {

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
  return std::make_unique<OnboardingActionsImpl>(web_contents);
}

void SetOnboardingActionsFactoryForTesting(OnboardingActionsFactory factory) {
  FactoryForTesting() = std::move(factory);
}

}  // namespace cloud_chrome::onboarding
