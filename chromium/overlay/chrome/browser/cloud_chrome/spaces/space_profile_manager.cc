// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/spaces/space_profile_manager.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/strings/string_number_conversions.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "crypto/sha2.h"

namespace cloud_chrome::spaces {

SpaceProfileManager::SpaceProfileManager(ProfileManager* profile_manager)
    : profile_manager_(profile_manager) {
  if (profile_manager_) {
    profile_manager_observation_.Observe(profile_manager_);
    for (Profile* profile : profile_manager_->GetLoadedProfiles()) {
      ObserveProfile(profile);
    }
  }
}

SpaceProfileManager::~SpaceProfileManager() {
  weak_ptr_factory_.InvalidateWeakPtrs();
  DrainPendingCallbacks();
}

// static
bool SpaceProfileManager::IsValidSpaceId(std::string_view space_id) {
  return !space_id.empty() && space_id.size() <= 128 &&
         space_id.find('\0') == std::string_view::npos;
}

base::FilePath SpaceProfileManager::ProfilePathForSpace(
    std::string_view space_id) const {
  if (!profile_manager_ || !IsValidSpaceId(space_id)) {
    return base::FilePath();
  }
  return profile_manager_->user_data_dir().AppendASCII(
      "CloudSpace-" + base::HexEncode(crypto::SHA256HashString(space_id)));
}

void SpaceProfileManager::EnsureProfile(std::string space_id,
                                         ProfileCallback callback) {
  if (!profile_manager_ || !IsValidSpaceId(space_id)) {
    if (callback) {
      std::move(callback).Run(nullptr);
    }
    return;
  }

  auto loaded = loaded_profiles_.find(space_id);
  if (loaded != loaded_profiles_.end()) {
    if (loaded->second->lifecycle_state() !=
        Profile::LifecycleState::kPendingDestruction) {
      if (callback) {
        std::move(callback).Run(loaded->second);
      }
      return;
    }
    // The browser window can close before ProfileManager has finished
    // destroying its Profile. Do not hand a shutting-down Profile back to a
    // reopened Space; CreateProfileAsync queues behind that destruction.
    loaded_profiles_.erase(loaded);
  }

  auto [pending, inserted] = pending_callbacks_.try_emplace(space_id);
  pending->second.push_back(std::move(callback));
  if (!inserted) {
    return;
  }

  const base::FilePath profile_path = ProfilePathForSpace(space_id);
  if (Profile* profile = profile_manager_->GetProfileByPath(profile_path)) {
    if (profile->lifecycle_state() !=
        Profile::LifecycleState::kPendingDestruction) {
      ObserveProfile(profile);
      OnProfileInitialized(std::move(space_id), profile);
      return;
    }
  }

  profile_manager_->CreateProfileAsync(
      profile_path,
      base::BindOnce(&SpaceProfileManager::OnProfileInitialized,
                     weak_ptr_factory_.GetWeakPtr(), std::move(space_id)));
}

Profile* SpaceProfileManager::GetLoadedProfile(
    std::string_view space_id) const {
  auto it = loaded_profiles_.find(space_id);
  return it == loaded_profiles_.end() ? nullptr : it->second.get();
}

void SpaceProfileManager::OnProfileInitialized(std::string space_id,
                                               Profile* profile) {
  if (profile) {
    ObserveProfile(profile);
    loaded_profiles_[space_id] = profile;
  }

  auto pending = pending_callbacks_.find(space_id);
  if (pending == pending_callbacks_.end()) {
    return;
  }
  std::vector<ProfileCallback> callbacks = std::move(pending->second);
  pending_callbacks_.erase(pending);
  for (auto& callback : callbacks) {
    if (callback) {
      std::move(callback).Run(profile);
    }
  }
}

void SpaceProfileManager::OnProfileManagerDestroying() {
  profile_manager_observation_.Reset();
  profile_manager_ = nullptr;
  DrainPendingCallbacks();
}

void SpaceProfileManager::OnProfileWillBeDestroyed(Profile* profile) {
  if (observed_profiles_.IsObservingSource(profile)) {
    observed_profiles_.RemoveObservation(profile);
  }

  for (auto it = loaded_profiles_.begin(); it != loaded_profiles_.end();) {
    if (it->second == profile) {
      auto pending = pending_callbacks_.find(it->first);
      if (pending != pending_callbacks_.end()) {
        std::vector<ProfileCallback> callbacks =
            std::move(pending->second);
        pending_callbacks_.erase(pending);
        for (auto& callback : callbacks) {
          if (callback) {
            std::move(callback).Run(nullptr);
          }
        }
      }
      it = loaded_profiles_.erase(it);
    } else {
      ++it;
    }
  }
}

void SpaceProfileManager::DrainPendingCallbacks() {
  auto pending = std::move(pending_callbacks_);
  pending_callbacks_.clear();
  for (auto& entry : pending) {
    for (auto& callback : entry.second) {
      if (callback) {
        std::move(callback).Run(nullptr);
      }
    }
  }
}

void SpaceProfileManager::ObserveProfile(Profile* profile) {
  if (profile && !observed_profiles_.IsObservingSource(profile)) {
    observed_profiles_.AddObservation(profile);
  }
}

}  // namespace cloud_chrome::spaces
