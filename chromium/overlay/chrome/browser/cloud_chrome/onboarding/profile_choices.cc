// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/onboarding/profile_choices.h"

#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/task/sequenced_task_runner.h"
#include "chrome/browser/cloud_chrome/account/cloud_account_service.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/sync/sync_service_factory.h"
#include "chrome/common/pref_names.h"
#include "components/prefs/pref_service.h"
#include "components/signin/public/identity_manager/account_info.h"
#include "components/sync/base/user_selectable_type.h"
#include "components/sync/service/sync_user_settings.h"

namespace cloud_chrome::onboarding {

namespace mojom = cloud_chrome_onboarding::mojom;

namespace {

std::vector<syncer::UserSelectableType> TypesFor(mojom::SyncChoice choice) {
  switch (choice) {
    case mojom::SyncChoice::kOpenTabs:
      return {syncer::UserSelectableType::kTabs};
    case mojom::SyncChoice::kBookmarksAndHistory:
      return {syncer::UserSelectableType::kBookmarks,
              syncer::UserSelectableType::kHistory};
    case mojom::SyncChoice::kPasswords:
      return {syncer::UserSelectableType::kPasswords};
  }
}

bool HasAccount(syncer::SyncService* sync) {
  return sync && !sync->GetAccountInfo().IsEmpty();
}

}  // namespace

// static
ProfileChoices* ProfileChoices::Get() {
  static base::NoDestructor<ProfileChoices> choices;
  return choices.get();
}

ProfileChoices::ProfileChoices() = default;
ProfileChoices::~ProfileChoices() = default;

// static
bool ProfileChoices::IsSyncReady(Profile* profile) {
  return HasAccount(SyncServiceFactory::GetForProfile(profile));
}

// static
void ProfileChoices::SetTypes(syncer::SyncService* sync,
                              const Choices& choices) {
  syncer::SyncUserSettings* settings = sync->GetUserSettings();
  for (const auto& [choice, enabled] : choices) {
    for (syncer::UserSelectableType type : TypesFor(choice)) {
      if (settings->GetRegisteredSelectableTypes().Has(type)) {
        settings->SetSelectedType(type, enabled);
      }
    }
  }
}

void ProfileChoices::ApplySyncChoice(Profile* profile,
                                     mojom::SyncChoice choice,
                                     bool enabled) {
  made_[choice] = enabled;
  if (choice == mojom::SyncChoice::kOpenTabs) {
    profile->GetPrefs()->SetBoolean(prefs::kCloudChromeTabSyncEnabled, enabled);
  }
  syncer::SyncService* sync = SyncServiceFactory::GetForProfile(profile);
  if (!sync) {
    return;
  }
  if (HasAccount(sync)) {
    if (auto it = pending_.find(sync); it != pending_.end()) {
      it->second.erase(choice);
    }
    SetTypes(sync, {{choice, enabled}});
    return;
  }
  pending_[sync][choice] = enabled;
  if (!observations_.IsObservingSource(sync)) {
    observations_.AddObservation(sync);
  }
}

void ProfileChoices::CopyTo(Profile* from, Profile* to) {
  if (from->GetPrefs()->GetBoolean(prefs::kCloudChromeBrowsingEnabled)) {
    to->GetPrefs()->SetBoolean(prefs::kCloudChromeBrowsingEnabled, true);
  }
  account::CloudAccountService* account = account::CloudAccountService::Get();
  if (!account || !account->signed_in()) {
    return;
  }
  const Choices made = made_;
  for (const auto& [choice, enabled] : made) {
    ApplySyncChoice(to, choice, enabled);
  }
}

bool ProfileChoices::HasPending(Profile* profile) const {
  auto it = pending_.find(SyncServiceFactory::GetForProfile(profile));
  return it != pending_.end() && !it->second.empty();
}

void ProfileChoices::OnStateChanged(syncer::SyncService* sync) {
  if (pending_.contains(sync) && HasAccount(sync)) {
    // Not from inside the service's own notification.
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&ProfileChoices::ApplyPending,
                                  weak_factory_.GetWeakPtr(), sync));
  }
}

void ProfileChoices::ApplyPending(syncer::SyncService* sync) {
  // A service that shut down meanwhile was removed from `pending_`.
  auto it = pending_.find(sync);
  if (it == pending_.end() || !HasAccount(sync)) {
    return;
  }
  const Choices choices = std::move(it->second);
  pending_.erase(it);
  SetTypes(sync, choices);
}

void ProfileChoices::OnSyncShutdown(syncer::SyncService* sync) {
  pending_.erase(sync);
  observations_.RemoveObservation(sync);
}

}  // namespace cloud_chrome::onboarding
