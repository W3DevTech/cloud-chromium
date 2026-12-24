// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/local_agent/local_agent_profile.h"

#include <memory>

#include "base/functional/callback_helpers.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/profiles/delete_profile_helper.h"
#include "chrome/browser/profiles/keep_alive/profile_keep_alive_types.h"
#include "chrome/browser/profiles/keep_alive/scoped_profile_keep_alive.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_avatar_icon_util.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "components/policy/core/common/policy_pref_names.h"
#include "components/prefs/pref_service.h"

namespace cloud_chrome::local_agent {

namespace {

ProfileManager* Manager() {
  return g_browser_process ? g_browser_process->profile_manager() : nullptr;
}

ProfileAttributesEntry* FindShareable(const std::string& base_name) {
  ProfileManager* manager = Manager();
  if (!manager || base_name.empty()) {
    return nullptr;
  }
  for (ProfileAttributesEntry* entry :
       manager->GetProfileAttributesStorage().GetAllProfilesAttributes()) {
    if (!entry->IsOmitted() &&
        entry->GetPath().BaseName().AsUTF8Unsafe() == base_name) {
      return entry;
    }
  }
  return nullptr;
}

}  // namespace

void CreateAgentProfile(ProfileCallback callback) {
  ProfileManager::CreateMultiProfileAsync(
      u"Agent", profiles::GetPlaceholderAvatarIndex(), /*is_hidden=*/true,
      base::BindOnce(
          [](ProfileCallback callback, Profile* profile) {
            if (profile) {
              profile->GetPrefs()->SetInteger(
                  policy::policy_prefs::kDownloadRestrictions,
                  static_cast<int>(policy::DownloadRestriction::ALL_FILES));
            }
            std::move(callback).Run(profile);
          },
          std::move(callback)));
}

void DeleteUnusedAgentProfile(Profile* profile) {
  ProfileManager* manager = Manager();
  if (!manager || !profile) {
    return;
  }
  // Only a profile made for an agent. Anything else is the user's, and the
  // deletion below does not check that for itself.
  const ProfileAttributesEntry* entry =
      manager->GetProfileAttributesStorage().GetProfileAttributesWithPath(
          profile->GetPath());
  if (!entry || !entry->IsOmitted() || !entry->IsEphemeral()) {
    return;
  }
  auto keep_alive = ScopedProfileKeepAlive::TryAcquire(
      profile, ProfileKeepAliveOrigin::kProfileDeletionProcess);
  if (keep_alive) {
    manager->GetDeleteProfileHelper().ScheduleEphemeralProfileForDeletion(
        profile->GetPath(), std::move(keep_alive));
  }
}

void LoadSharedProfile(const std::string& base_name, ProfileCallback callback) {
  ProfileAttributesEntry* entry = FindShareable(base_name);
  if (!entry) {
    std::move(callback).Run(nullptr);
    return;
  }
  auto split = base::SplitOnceCallback(std::move(callback));
  if (!Manager()->LoadProfileByPath(entry->GetPath(), /*incognito=*/false,
                                    std::move(split.first))) {
    std::move(split.second).Run(nullptr);
  }
}

std::vector<std::pair<std::string, std::u16string>> ListShareableProfiles() {
  std::vector<std::pair<std::string, std::u16string>> profiles;
  ProfileManager* manager = Manager();
  if (!manager) {
    return profiles;
  }
  for (ProfileAttributesEntry* entry :
       manager->GetProfileAttributesStorage()
           .GetAllProfilesAttributesSortedForDisplay()) {
    if (!entry->IsOmitted()) {
      profiles.emplace_back(entry->GetPath().BaseName().AsUTF8Unsafe(),
                            entry->GetName());
    }
  }
  return profiles;
}

bool IsShareableProfile(const std::string& base_name) {
  return FindShareable(base_name) != nullptr;
}

}  // namespace cloud_chrome::local_agent
