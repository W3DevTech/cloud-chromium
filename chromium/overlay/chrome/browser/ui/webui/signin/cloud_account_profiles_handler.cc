// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/webui/signin/cloud_account_profiles_handler.h"

#include <utility>

#include "base/functional/bind.h"

using cloud_chrome::tab_sync::CloudTabSyncService;

CloudAccountProfilesHandler::CloudAccountProfilesHandler() = default;
CloudAccountProfilesHandler::~CloudAccountProfilesHandler() = default;

void CloudAccountProfilesHandler::RegisterMessages() {
  web_ui()->RegisterMessageCallback(
      "getCloudAccountProfiles",
      base::BindRepeating(&CloudAccountProfilesHandler::HandleGetProfiles,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "createCloudAccountProfile",
      base::BindRepeating(&CloudAccountProfilesHandler::HandleCreateProfile,
                          base::Unretained(this)));
}

void CloudAccountProfilesHandler::OnJavascriptAllowed() {
  if (CloudTabSyncService* sync = CloudTabSyncService::Get()) {
    observation_.Observe(sync);
  }
}

void CloudAccountProfilesHandler::OnJavascriptDisallowed() {
  observation_.Reset();
  weak_factory_.InvalidateWeakPtrs();
}

void CloudAccountProfilesHandler::OnCloudSyncChanged() {
  if (IsJavascriptAllowed()) {
    FireWebUIListener("cloud-account-profiles-changed", BuildProfiles());
  }
}

base::ListValue CloudAccountProfilesHandler::BuildProfiles() const {
  base::ListValue profiles;
  if (CloudTabSyncService* sync = CloudTabSyncService::Get()) {
    for (const cloud_chrome::tab_sync::SyncedProfile& profile :
         sync->AvailableAccountProfiles()) {
      base::DictValue entry;
      entry.Set("profileSyncId", profile.profile_sync_id);
      entry.Set("name", profile.name);
      entry.Set("avatarIndex", profile.avatar_index);
      profiles.Append(std::move(entry));
    }
  }
  return profiles;
}

void CloudAccountProfilesHandler::HandleGetProfiles(
    const base::ListValue& args) {
  AllowJavascript();
  CHECK_EQ(1U, args.size());
  ResolveJavascriptCallback(args[0], BuildProfiles());
}

void CloudAccountProfilesHandler::HandleCreateProfile(
    const base::ListValue& args) {
  AllowJavascript();
  CloudTabSyncService* sync = CloudTabSyncService::Get();
  if (!sync || args.size() != 1 || !args[0].is_string()) {
    return;
  }
  sync->CreateProfileForSyncId(
      args[0].GetString(),
      base::BindOnce(&CloudAccountProfilesHandler::OnProfileCreated,
                     weak_factory_.GetWeakPtr()));
}

void CloudAccountProfilesHandler::OnProfileCreated(bool success) {
  // The list shrinks as the profile now exists here.
  OnCloudSyncChanged();
}
