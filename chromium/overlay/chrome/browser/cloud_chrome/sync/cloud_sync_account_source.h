// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_SYNC_CLOUD_SYNC_ACCOUNT_SOURCE_H_
#define CHROME_BROWSER_CLOUD_CHROME_SYNC_CLOUD_SYNC_ACCOUNT_SOURCE_H_

#include <memory>
#include <optional>

#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "chrome/browser/cloud_chrome/account/cloud_account_service.h"
#include "components/prefs/pref_change_registrar.h"
#include "components/prefs/pref_registry_simple.h"
#include "components/prefs/pref_service.h"
#include "components/signin/public/identity_manager/account_info.h"
#include "components/sync/service/sync_custom_account_source.h"

namespace cloud_chrome::tab_sync {

// The profile sync ID (the name of a profile's sync data on the account's
// server store) that `profile_prefs` uses for the account `subject`.
//
// An ID belongs to one account: the server hands it to the first account that
// uses it, and refuses it to any other. So the profile keeps one ID per
// account (kCloudChromeProfileSyncIdsByAccount), and
// kCloudChromeProfileSyncId / ...Owner always hold the current account's.
// Signing out of A and into B on one profile switches to B's ID (made when
// `create`), and switching back to A finds A's again. An ID from before the
// owner was recorded goes to the account that first uses it.
//
// A profile created from "Profiles on your account" has no ID yet but a
// pending one for its directory in Local State (BindPendingProfileSyncId);
// it is taken here, before a new one could be made.
//
// Returns "" with no subject and no ID, or no ID for this account when not
// `create`. `local_state` may be null.
std::string ResolveProfileSyncId(PrefService* profile_prefs,
                                 PrefService* local_state,
                                 const base::FilePath& profile_path,
                                 const std::string& subject,
                                 bool create);

// Makes `profile_sync_id` the ID that `profile_prefs` uses for `subject`.
void BindProfileSyncId(PrefService* profile_prefs,
                       const std::string& subject,
                       const std::string& profile_sync_id);

// Replaces the ID that `profile_prefs` uses for `subject` by a new one, as when
// the server says another account owns the old one. Returns the new ID.
std::string RotateProfileSyncId(PrefService* profile_prefs,
                                const std::string& subject);

// Forgets the ID that `profile_prefs` uses for `subject`, so the profile has
// none for that account until sync is turned on again, which makes a new one:
// the data under the old ID was deleted from the account. Another account's ID
// on the profile is not touched.
void ForgetProfileSyncId(PrefService* profile_prefs,
                         const std::string& subject);

// "Sync ended": the profile's synced data was deleted from the account, so the
// profile does not sync until the person turns sync on again. While it is set
// for `subject`, CloudSyncAccountSource reports no account, which stops the
// profile's sync engine and keeps it stopped (nothing is sent, not even to
// make a new profile).
bool IsProfileSyncEnded(PrefService* profile_prefs, const std::string& subject);
void SetProfileSyncEnded(PrefService* profile_prefs, const std::string& subject);
void ClearProfileSyncEnded(PrefService* profile_prefs);

// Records, before the profile exists, that the profile that will be created
// in `profile_path` stands for `profile_sync_id` on the account `subject`.
void BindPendingProfileSyncId(PrefService* local_state,
                              const base::FilePath& profile_path,
                              const std::string& subject,
                              const std::string& profile_sync_id);
void ForgetPendingProfileSyncId(PrefService* local_state,
                                const base::FilePath& profile_path);

void RegisterSyncAccountLocalStatePrefs(PrefRegistrySimple* registry);

// Gives Chromium's sync engine the CloudChromium account (design
// 04-account-sync, section F, "Browser auth"): the account is the one the
// browser signed in to through CloudAccountService, and the bearer for the sync
// server is this install's token, which the server ties to that account. It
// never touches Google's identity stack or OAuth.
class CloudSyncAccountSource : public syncer::SyncCustomAccountSource,
                               public account::CloudAccountService::Observer {
 public:
  // `service` and `prefs` must outlive this object. `prefs` are the profile's.
  CloudSyncAccountSource(account::CloudAccountService* service,
                         PrefService* prefs,
                         const base::FilePath& profile_path);
  CloudSyncAccountSource(const CloudSyncAccountSource&) = delete;
  CloudSyncAccountSource& operator=(const CloudSyncAccountSource&) = delete;
  ~CloudSyncAccountSource() override;

  // The source for a new profile's sync service, or null when this browser has
  // no CloudChromium account service (sync then keeps using Google).
  static std::unique_ptr<syncer::SyncCustomAccountSource> CreateForProfile(
      PrefService* prefs,
      const base::FilePath& profile_path);

  // The sync account for a CloudChromium account. Pure; also for tests.
  static CoreAccountInfo MakeAccountInfo(const std::string& subject_id,
                                         const std::string& email);

  // syncer::SyncCustomAccountSource:
  std::optional<CoreAccountInfo> GetAccount() const override;
  bool IsLoaded() const override;
  void FetchAccessToken(TokenCallback callback) override;
  void SetAccountChangedCallback(base::RepeatingClosure callback) override;
  std::string GetProfileSyncId(bool create) override;

  // account::CloudAccountService::Observer:
  void OnCloudAccountChanged() override;

 private:
  void OnCredentials(TokenCallback callback,
                     std::optional<launcher::InstallCredentials> credentials);

  const raw_ptr<account::CloudAccountService> service_;
  const raw_ptr<PrefService> prefs_;
  const base::FilePath profile_path_;
  base::RepeatingClosure changed_callback_;
  // Reports a change of the "sync ended" pref as an account change.
  PrefChangeRegistrar pref_registrar_;
  base::ScopedObservation<account::CloudAccountService,
                          account::CloudAccountService::Observer>
      observation_{this};
  base::WeakPtrFactory<CloudSyncAccountSource> weak_factory_{this};
};

}  // namespace cloud_chrome::tab_sync

#endif  // CHROME_BROWSER_CLOUD_CHROME_SYNC_CLOUD_SYNC_ACCOUNT_SOURCE_H_
