// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/onboarding/fake_onboarding_actions.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/task/sequenced_task_runner.h"

namespace cloud_chrome::onboarding {

namespace mojom = cloud_chrome_onboarding::mojom;

FakeOnboardingModel::FakeOnboardingModel() {
  state = mojom::OnboardingState::New();
  state->platform = mojom::Platform::kLinux;
  state->default_browser = mojom::DefaultBrowserState::kNotDefault;
  state->spaces_available = true;
  state->account = mojom::AccountState::New();
  state->account->available = true;
  state->analytics = mojom::AnalyticsState::kUnanswered;
}

FakeOnboardingModel::~FakeOnboardingModel() = default;

FakeOnboardingActions::FakeOnboardingActions(FakeOnboardingModel* model)
    : model_(model) {}

FakeOnboardingActions::~FakeOnboardingActions() = default;

void FakeOnboardingActions::GetState(GetStateCallback callback) {
  std::move(callback).Run(model_->state.Clone());
}

void FakeOnboardingActions::StartImport(int32_t source_id) {
  model_->calls.push_back("StartImport");
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(&FakeOnboardingActions::FinishImport,
                                weak_factory_.GetWeakPtr(), source_id));
}

void FakeOnboardingActions::FinishImport(int32_t source_id) {
  observers_.Notify(&Observer::OnImportFinished, source_id,
                    model_->import_result);
}

void FakeOnboardingActions::SetDefaultBrowser(DefaultBrowserCallback callback) {
  model_->calls.push_back("SetDefaultBrowser");
  model_->state->default_browser = mojom::DefaultBrowserState::kDefault;
  std::move(callback).Run(model_->state->default_browser);
}

void FakeOnboardingActions::CreateSpaces(
    std::vector<mojom::SpaceRequestPtr> requests,
    CreateSpacesCallback callback) {
  model_->calls.push_back("CreateSpaces");
  std::vector<mojom::SpaceTemplate> templates;
  std::vector<mojom::SpaceResultPtr> results;
  for (const mojom::SpaceRequestPtr& request : requests) {
    templates.push_back(request->template_id);
    const bool failed = model_->failing.contains(request->template_id);
    if (!failed) {
      model_->state->created_spaces.push_back(mojom::CreatedSpace::New(
          request->template_id, request->own_sign_ins));
    }
    results.push_back(mojom::SpaceResult::New(
        request->template_id, failed ? mojom::SpaceResultCode::kFailed
                                     : mojom::SpaceResultCode::kCreated));
  }
  model_->create_requests.push_back(std::move(templates));
  std::move(callback).Run(std::move(results));
}

void FakeOnboardingActions::SetCloudBrowsingEnabled(bool enabled,
                                                    BoolCallback callback) {
  model_->calls.push_back("SetCloudBrowsingEnabled");
  model_->state->cloud_browsing_enabled = enabled;
  std::move(callback).Run(enabled);
}

void FakeOnboardingActions::SignIn() {
  model_->calls.push_back("SignIn");
}

void FakeOnboardingActions::CancelSignIn() {
  model_->calls.push_back("CancelSignIn");
}

void FakeOnboardingActions::SetSyncChoice(mojom::SyncChoice choice,
                                          bool enabled,
                                          AccountCallback callback) {
  model_->calls.push_back("SetSyncChoice");
  std::move(callback).Run(model_->state->account.Clone());
}

void FakeOnboardingActions::SetAnalyticsEnabled(bool enabled,
                                                AnalyticsCallback callback) {
  model_->calls.push_back("SetAnalyticsEnabled");
  model_->state->analytics = enabled ? mojom::AnalyticsState::kSharing
                                     : mojom::AnalyticsState::kNotSharing;
  std::move(callback).Run(model_->state->analytics);
}

void FakeOnboardingActions::Finish() {
  model_->calls.push_back("Finish");
}

}  // namespace cloud_chrome::onboarding
