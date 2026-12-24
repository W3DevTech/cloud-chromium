// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/sync/cloud_sync_account_source.h"

#include <string>
#include <utility>

#include "base/functional/bind.h"
#include "base/values.h"
#include "chrome/browser/browser_process.h"
#include "components/prefs/scoped_user_pref_update.h"
#include "base/time/time.h"
#include "chrome/browser/cloud_chrome/launcher/cloud_launcher_client.h"
#include "chrome/browser/cloud_chrome/sync/cloud_tab_sync_model.h"
#include "chrome/common/pref_names.h"
#include "google_apis/gaia/gaia_id.h"
#include "net/base/net_errors.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"

namespace cloud_chrome::tab_sync {
namespace {

// The install token does not expire. SyncAuthManager asks again whenever the
// server rejects the token, so this only bounds how long one is cached.
constexpr base::TimeDelta kTokenLifetime = base::Hours(1);

// Local State: directory name of a profile about to be created -> {id,
// subject} of the account profile it stands for.
constexpr char kPendingProfileIdsPref[] =
    "cloud_chrome.tab_sync.pending_profile_ids";

std::string PendingKey(const base::FilePath& profile_path) {
  return profile_path.BaseName().AsUTF8Unsafe();
}

}  // namespace

void RegisterSyncAccountLocalStatePrefs(PrefRegistrySimple* registry) {
  registry->RegisterDictionaryPref(kPendingProfileIdsPref);
}

void BindPendingProfileSyncId(PrefService* local_state,
                              const base::FilePath& profile_path,
                              const std::string& subject,
                              const std::string& profile_sync_id) {
  if (!local_state) {
    return;
  }
  base::DictValue entry;
  entry.Set("id", profile_sync_id);
  entry.Set("subject", subject);
  ScopedDictPrefUpdate update(local_state, kPendingProfileIdsPref);
  update->Set(PendingKey(profile_path), std::move(entry));
}

void ForgetPendingProfileSyncId(PrefService* local_state,
                                const base::FilePath& profile_path) {
  if (!local_state) {
    return;
  }
  ScopedDictPrefUpdate update(local_state, kPendingProfileIdsPref);
  update->Remove(PendingKey(profile_path));
}

void BindProfileSyncId(PrefService* profile_prefs,
                       const std::string& subject,
                       const std::string& profile_sync_id) {
  profile_prefs->SetString(prefs::kCloudChromeProfileSyncId, profile_sync_id);
  profile_prefs->SetString(prefs::kCloudChromeProfileSyncIdOwner, subject);
  ScopedDictPrefUpdate update(profile_prefs,
                              prefs::kCloudChromeProfileSyncIdsByAccount);
  update->Set(subject, profile_sync_id);
}

std::string RotateProfileSyncId(PrefService* profile_prefs,
                                const std::string& subject) {
  const std::string id = NewProfileSyncId();
  BindProfileSyncId(profile_prefs, subject, id);
  return id;
}

bool IsProfileSyncEnded(PrefService* profile_prefs,
                        const std::string& subject) {
  return !subject.empty() &&
         profile_prefs->GetString(prefs::kCloudChromeProfileSyncEnded) ==
             subject;
}

void SetProfileSyncEnded(PrefService* profile_prefs,
                         const std::string& subject) {
  profile_prefs->SetString(prefs::kCloudChromeProfileSyncEnded, subject);
}

void ClearProfileSyncEnded(PrefService* profile_prefs) {
  profile_prefs->ClearPref(prefs::kCloudChromeProfileSyncEnded);
}

void ForgetProfileSyncId(PrefService* profile_prefs,
                         const std::string& subject) {
  if (profile_prefs->GetString(prefs::kCloudChromeProfileSyncIdOwner) ==
      subject) {
    profile_prefs->ClearPref(prefs::kCloudChromeProfileSyncId);
    profile_prefs->ClearPref(prefs::kCloudChromeProfileSyncIdOwner);
  }
  ScopedDictPrefUpdate update(profile_prefs,
                              prefs::kCloudChromeProfileSyncIdsByAccount);
  update->Remove(subject);
}

std::string ResolveProfileSyncId(PrefService* profile_prefs,
                                 PrefService* local_state,
                                 const base::FilePath& profile_path,
                                 const std::string& subject,
                                 bool create) {
  std::string id = profile_prefs->GetString(prefs::kCloudChromeProfileSyncId);
  if (!IsValidProfileSyncId(id)) {
    id.clear();
  }
  if (subject.empty()) {
    return id;  // No account to bind an ID to yet.
  }
  const std::string owner =
      profile_prefs->GetString(prefs::kCloudChromeProfileSyncIdOwner);
  if (!id.empty() && owner.empty()) {
    // From before owners were recorded: the first account to use it keeps it.
    BindProfileSyncId(profile_prefs, subject, id);
  } else if (owner != subject) {
    // Another account was signed in last: park its ID, switch to ours.
    if (!id.empty() && !owner.empty()) {
      ScopedDictPrefUpdate update(profile_prefs,
                                  prefs::kCloudChromeProfileSyncIdsByAccount);
      update->Set(owner, id);
    }
    const std::string* known =
        profile_prefs->GetDict(prefs::kCloudChromeProfileSyncIdsByAccount)
            .FindString(subject);
    id = known && IsValidProfileSyncId(*known) ? *known : std::string();
    profile_prefs->SetString(prefs::kCloudChromeProfileSyncId, id);
    profile_prefs->SetString(prefs::kCloudChromeProfileSyncIdOwner, subject);
  }
  if (local_state) {
    const base::DictValue* pending =
        local_state->GetDict(kPendingProfileIdsPref)
            .FindDict(PendingKey(profile_path));
    if (pending) {
      const std::string* pending_id = pending->FindString("id");
      const std::string* pending_subject = pending->FindString("subject");
      if (id.empty() && pending_id && pending_subject &&
          *pending_subject == subject && IsValidProfileSyncId(*pending_id)) {
        id = *pending_id;
        BindProfileSyncId(profile_prefs, subject, id);
      }
      ForgetPendingProfileSyncId(local_state, profile_path);
    }
  }
  if (id.empty() && create) {
    id = RotateProfileSyncId(profile_prefs, subject);
  }
  return id;
}

CloudSyncAccountSource::CloudSyncAccountSource(
    account::CloudAccountService* service,
    PrefService* prefs,
    const base::FilePath& profile_path)
    : service_(service), prefs_(prefs), profile_path_(profile_path) {
  observation_.Observe(service_);
  pref_registrar_.Init(prefs_);
  pref_registrar_.Add(
      prefs::kCloudChromeProfileSyncEnded,
      base::BindRepeating(&CloudSyncAccountSource::OnCloudAccountChanged,
                          base::Unretained(this)));
}

CloudSyncAccountSource::~CloudSyncAccountSource() = default;

// static
std::unique_ptr<syncer::SyncCustomAccountSource>
CloudSyncAccountSource::CreateForProfile(PrefService* prefs,
                                         const base::FilePath& profile_path) {
  account::CloudAccountService* service = account::CloudAccountService::Get();
  if (!service || !prefs) {
    return nullptr;
  }
  // A hidden profile (a local agent's own) never gets the account's data.
  ProfileManager* manager =
      g_browser_process ? g_browser_process->profile_manager() : nullptr;
  ProfileAttributesEntry* attributes =
      manager ? manager->GetProfileAttributesStorage()
                    .GetProfileAttributesWithPath(profile_path)
              : nullptr;
  if (attributes && attributes->IsOmitted()) {
    return nullptr;
  }
  return std::make_unique<CloudSyncAccountSource>(service, prefs, profile_path);
}

// static
CoreAccountInfo CloudSyncAccountSource::MakeAccountInfo(
    const std::string& subject_id,
    const std::string& email) {
  CoreAccountInfo info;
  // The subject is the stable id of the account on the product origin. It
  // stands where a Gaia id would.
  info.gaia = GaiaId(subject_id);
  info.account_id = CoreAccountId::FromGaiaId(info.gaia);
  info.email = email.empty() ? subject_id : email;
  return info;
}

std::optional<CoreAccountInfo> CloudSyncAccountSource::GetAccount() const {
  // Only a linked install may talk to the sync server: the server maps the
  // install token to the account through the link. Signing out pauses sync
  // before the unlink goes out.
  if (!service_->loaded() || !service_->signed_in() || !service_->linked() ||
      service_->sign_out_in_progress() || service_->subject_id().empty()) {
    return std::nullopt;
  }
  // The profile's synced data was deleted: no account until sync is turned on
  // again.
  if (IsProfileSyncEnded(prefs_, service_->subject_id())) {
    return std::nullopt;
  }
  return MakeAccountInfo(service_->subject_id(), service_->email());
}

bool CloudSyncAccountSource::IsLoaded() const {
  return service_->loaded();
}

void CloudSyncAccountSource::FetchAccessToken(TokenCallback callback) {
  launcher::CloudLauncherClient* client = launcher::CloudLauncherClient::Get();
  if (!client || !GetAccount()) {
    std::move(callback).Run(
        GoogleServiceAuthError::FromConnectionError(net::ERR_FAILED),
        signin::AccessTokenInfo());
    return;
  }
  client->EnsureRegistered(base::BindOnce(&CloudSyncAccountSource::OnCredentials,
                                          weak_factory_.GetWeakPtr(),
                                          std::move(callback)));
}

void CloudSyncAccountSource::OnCredentials(
    TokenCallback callback,
    std::optional<launcher::InstallCredentials> credentials) {
  if (!credentials || credentials->install_token.empty() || !GetAccount()) {
    // Transient: the launcher may be unreachable, or sign-out is under way.
    std::move(callback).Run(
        GoogleServiceAuthError::FromConnectionError(net::ERR_FAILED),
        signin::AccessTokenInfo());
    return;
  }
  signin::AccessTokenInfo info;
  info.token = credentials->install_token;
  info.expiration_time = base::Time::Now() + kTokenLifetime;
  std::move(callback).Run(GoogleServiceAuthError::AuthErrorNone(), info);
}

void CloudSyncAccountSource::SetAccountChangedCallback(
    base::RepeatingClosure callback) {
  changed_callback_ = std::move(callback);
}

std::string CloudSyncAccountSource::GetProfileSyncId(bool create) {
  // The same ID tab and profile sync publish the profile under: one per
  // account, made once.
  const std::optional<CoreAccountInfo> account = GetAccount();
  return ResolveProfileSyncId(
      prefs_, g_browser_process ? g_browser_process->local_state() : nullptr,
      profile_path_, account ? account->gaia.ToString() : std::string(),
      create);
}

void CloudSyncAccountSource::OnCloudAccountChanged() {
  if (changed_callback_) {
    changed_callback_.Run();
  }
}

}  // namespace cloud_chrome::tab_sync
