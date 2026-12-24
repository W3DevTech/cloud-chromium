// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/webui/cloud_chrome_onboarding/cloud_chrome_onboarding_page_handler.h"

#include <map>
#include <utility>

#include "base/functional/bind.h"

namespace cloud_chrome::onboarding {

namespace mojom = cloud_chrome_onboarding::mojom;

CloudChromeOnboardingPageHandler::CloudChromeOnboardingPageHandler(
    mojo::PendingReceiver<mojom::PageHandler> receiver,
    mojo::PendingRemote<mojom::Page> page,
    std::unique_ptr<OnboardingActions> actions)
    : actions_(std::move(actions)),
      page_(std::move(page)),
      receiver_(this, std::move(receiver)) {
  observation_.Observe(actions_.get());
}

CloudChromeOnboardingPageHandler::~CloudChromeOnboardingPageHandler() = default;

void CloudChromeOnboardingPageHandler::GetState(GetStateCallback callback) {
  actions_->GetState(base::BindOnce(&CloudChromeOnboardingPageHandler::OnState,
                                    weak_factory_.GetWeakPtr(),
                                    std::move(callback)));
}

void CloudChromeOnboardingPageHandler::OnState(GetStateCallback callback,
                                               mojom::OnboardingStatePtr state) {
  source_ids_.clear();
  for (const mojom::ImportSourcePtr& source : state->sources) {
    source_ids_.insert(source->id);
  }
  std::move(callback).Run(std::move(state));
}

void CloudChromeOnboardingPageHandler::StartImport(int32_t source_id) {
  if (!source_ids_.contains(source_id)) {
    page_->OnImportFinished(source_id, mojom::ImportResult::kFailed);
    return;
  }
  actions_->StartImport(source_id);
}

void CloudChromeOnboardingPageHandler::SetDefaultBrowser(
    SetDefaultBrowserCallback callback) {
  actions_->SetDefaultBrowser(std::move(callback));
}

void CloudChromeOnboardingPageHandler::CreateSpaces(
    std::vector<mojom::SpaceRequestPtr> requests,
    CreateSpacesCallback callback) {
  // One request per template, in the fixed template order.
  std::map<mojom::SpaceTemplate, mojom::SpaceRequestPtr> unique;
  for (mojom::SpaceRequestPtr& request : requests) {
    const mojom::SpaceTemplate id = request->template_id;
    unique.try_emplace(id, std::move(request));
  }
  if (unique.empty()) {
    std::move(callback).Run({});
    return;
  }
  std::vector<mojom::SpaceRequestPtr> ordered;
  for (auto& [id, request] : unique) {
    ordered.push_back(std::move(request));
  }
  actions_->CreateSpaces(std::move(ordered), std::move(callback));
}

void CloudChromeOnboardingPageHandler::SetCloudBrowsingEnabled(
    bool enabled,
    SetCloudBrowsingEnabledCallback callback) {
  actions_->SetCloudBrowsingEnabled(enabled, std::move(callback));
}

void CloudChromeOnboardingPageHandler::SignIn() {
  actions_->SignIn();
}

void CloudChromeOnboardingPageHandler::CancelSignIn() {
  actions_->CancelSignIn();
}

void CloudChromeOnboardingPageHandler::SetSyncChoice(
    mojom::SyncChoice choice,
    bool enabled,
    SetSyncChoiceCallback callback) {
  actions_->SetSyncChoice(choice, enabled, std::move(callback));
}

void CloudChromeOnboardingPageHandler::SetAnalyticsEnabled(
    bool enabled,
    SetAnalyticsEnabledCallback callback) {
  actions_->SetAnalyticsEnabled(enabled, std::move(callback));
}

void CloudChromeOnboardingPageHandler::Finish() {
  actions_->Finish();
}

void CloudChromeOnboardingPageHandler::OnImportFinished(
    int32_t source_id,
    mojom::ImportResult result) {
  page_->OnImportFinished(source_id, result);
}

void CloudChromeOnboardingPageHandler::OnAccountChanged(
    const mojom::AccountState& account) {
  page_->OnAccountChanged(account.Clone());
}

}  // namespace cloud_chrome::onboarding
