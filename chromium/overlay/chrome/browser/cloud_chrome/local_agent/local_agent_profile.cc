// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/local_agent/local_agent_profile.h"

#include <memory>

#include "base/functional/callback_helpers.h"
#include "base/path_service.h"
#include "base/strings/utf_string_conversions.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/agent_control/control_view.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_protocol.h"
#include "chrome/browser/profiles/delete_profile_helper.h"
#include "chrome/browser/profiles/keep_alive/profile_keep_alive_types.h"
#include "chrome/browser/profiles/keep_alive/scoped_profile_keep_alive.h"
#include "chrome/browser/profiles/nuke_profile_directory_utils.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_avatar_icon_util.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/common/chrome_paths.h"
#include "chrome/common/pref_names.h"
#include "components/policy/core/common/policy_pref_names.h"
#include "components/prefs/pref_service.h"

namespace cloud_chrome::local_agent {

namespace {

ProfileManager* Manager() {
  return g_browser_process ? g_browser_process->profile_manager() : nullptr;
}

// The entry of an ordinary profile of the user's: not guest, system, hidden or
// ephemeral.
ProfileAttributesEntry* FindOrdinary(const base::FilePath& path) {
  ProfileManager* manager = Manager();
  if (!manager || path.empty() ||
      path == ProfileManager::GetGuestProfilePath() ||
      path == ProfileManager::GetSystemProfilePath()) {
    return nullptr;
  }
  ProfileAttributesEntry* entry =
      manager->GetProfileAttributesStorage().GetProfileAttributesWithPath(path);
  return entry && !entry->IsOmitted() && !entry->IsEphemeral() ? entry
                                                               : nullptr;
}

}  // namespace

bool IsForbiddenByProfilePolicy(Profile* profile) {
  // DeveloperToolsAvailability = 2, "disallowed".
  return profile &&
         profile->GetPrefs()->GetInteger(prefs::kDevToolsAvailability) == 2;
}

bool IsAvailable(const base::FilePath& path) {
  const ProfileAttributesEntry* entry = FindOrdinary(path);
  if (!entry || !entry->AreLocalAgentsAllowed() || entry->IsSigninRequired() ||
      entry->IsSupervised() || IsProfileDirectoryMarkedForDeletion(path)) {
    return false;
  }
  // RemoteDebuggingAllowed = false says the same for every profile.
  const PrefService* local_state = g_browser_process->local_state();
  if (!local_state ||
      !local_state->GetBoolean(prefs::kDevToolsRemoteDebuggingAllowed)) {
    return false;
  }
  return !IsForbiddenByProfilePolicy(Manager()->GetProfileByPath(path));
}

std::vector<AvailableProfile> ListAvailableProfiles() {
  std::vector<AvailableProfile> profiles;
  ProfileManager* manager = Manager();
  if (!manager) {
    return profiles;
  }
  base::FilePath user_data_dir;
  base::PathService::Get(chrome::DIR_USER_DATA, &user_data_dir);
  for (ProfileAttributesEntry* entry :
       manager->GetProfileAttributesStorage()
           .GetAllProfilesAttributesSortedForDisplay()) {
    const base::FilePath path = entry->GetPath();
    if (!IsAvailable(path)) {
      continue;
    }
    profiles.push_back(
        {.path = path,
         .id = ProfileId(user_data_dir.value(), path.BaseName().AsUTF8Unsafe()),
         .name = agent_control::SanitizeDisplayText(
             base::UTF16ToUTF8(entry->GetName()), kMaxNameCharacters)});
  }
  return profiles;
}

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

void LoadSharedProfile(const base::FilePath& path, ProfileCallback callback) {
  if (!IsAvailable(path)) {
    std::move(callback).Run(nullptr);
    return;
  }
  auto split = base::SplitOnceCallback(std::move(callback));
  if (!Manager()->LoadProfileByPath(path, /*incognito=*/false,
                                    std::move(split.first))) {
    std::move(split.second).Run(nullptr);
  }
}

std::vector<SwitchProfile> ListSwitchProfiles() {
  std::vector<SwitchProfile> profiles;
  ProfileManager* manager = Manager();
  if (!manager) {
    return profiles;
  }
  const PrefService* local_state = g_browser_process->local_state();
  const bool forbidden =
      !local_state ||
      !local_state->GetBoolean(prefs::kDevToolsRemoteDebuggingAllowed);
  for (ProfileAttributesEntry* entry :
       manager->GetProfileAttributesStorage()
           .GetAllProfilesAttributesSortedForDisplay()) {
    const base::FilePath path = entry->GetPath();
    if (!FindOrdinary(path) || IsProfileDirectoryMarkedForDeletion(path)) {
      continue;
    }
    SwitchBlock blocked = SwitchBlock::kNone;
    if (entry->IsSigninRequired()) {
      blocked = SwitchBlock::kLocked;
    } else if (entry->IsSupervised()) {
      blocked = SwitchBlock::kSupervised;
    } else if (forbidden ||
               IsForbiddenByProfilePolicy(manager->GetProfileByPath(path))) {
      blocked = SwitchBlock::kPolicy;
    }
    profiles.push_back({.path = path,
                        .name = entry->GetName(),
                        .allowed = entry->AreLocalAgentsAllowed(),
                        .blocked = blocked});
  }
  return profiles;
}

}  // namespace cloud_chrome::local_agent
