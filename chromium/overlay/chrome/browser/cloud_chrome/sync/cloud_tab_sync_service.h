// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_SYNC_CLOUD_TAB_SYNC_SERVICE_H_
#define CHROME_BROWSER_CLOUD_CHROME_SYNC_CLOUD_TAB_SYNC_SERVICE_H_

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "base/observer_list.h"
#include "base/observer_list_types.h"
#include "base/scoped_observation.h"
#include "base/timer/timer.h"
#include "chrome/browser/cloud_chrome/account/cloud_account_service.h"
#include "chrome/browser/cloud_chrome/launcher/cloud_launcher_client.h"
#include "chrome/browser/cloud_chrome/sync/cloud_tab_sync_model.h"

class PrefRegistrySimple;
class Profile;

namespace network {
class SimpleURLLoader;
}  // namespace network

namespace cloud_chrome::tab_sync {

// Syncs this install's local Spaces, their open tabs and its profile list with
// the CloudChromium account, and keeps the other devices' snapshot (design
// 04-account-sync, sections D and E).
//
// It runs only while the browser is signed in to the account and this install
// is linked. Then:
//  - every kUploadInterval at most, and only when it changed, it uploads the
//    title, address and active flag of the open tabs of every local Space whose
//    profile has "Sync open tabs" on (PUT /api/sync/spaces). Incognito
//    windows and chrome://, file:// and devtools:// pages never leave the
//    browser; fragments are stripped;
//  - every kPollInterval, while a browser window is focused, it reads the other
//    installs' snapshots (GET /api/sync/spaces) and the account's profile list
//    (GET /api/sync/profiles);
//  - it publishes the name and avatar of every profile with "Sync this
//    profile" on (PUT /api/sync/profiles), under a stable profileSyncId kept in
//    the profile's prefs.
//
// Nothing is sent for a Space or profile that has its toggle off, and nothing
// at all while signed out.
class CloudTabSyncService
    : public account::CloudAccountService::Observer {
 public:
  class Observer : public base::CheckedObserver {
   public:
    // The other devices' snapshot or the account's profile list changed, or
    // sync became active or inactive.
    virtual void OnCloudSyncChanged() = 0;
  };

  CloudTabSyncService();
  CloudTabSyncService(const CloudTabSyncService&) = delete;
  CloudTabSyncService& operator=(const CloudTabSyncService&) = delete;
  ~CloudTabSyncService() override;

  // The service owned by GlobalFeatures, or null.
  static CloudTabSyncService* Get();

  static void RegisterLocalStatePrefs(PrefRegistrySimple* registry);

  // Starts watching the account. Call after CloudAccountService::Start().
  void Start();

  // Linked to the account (and not signing out): the only state in which
  // anything is sent or read. It does not depend on the product session, which
  // expires within hours; sync uses this install's own token instead.
  bool active() const;

  // The other installs' open tabs, as of the last poll. Empty while inactive.
  const std::vector<DeviceSnapshot>& devices() const { return devices_; }

  // The account's profiles that are not deleted, as of the last poll.
  const std::vector<SyncedProfile>& account_profiles() const {
    return account_profiles_;
  }
  // The account's profiles this install does not have yet ("Profiles on your
  // account").
  std::vector<SyncedProfile> AvailableAccountProfiles() const;

  // Creates a local profile that stands for the account profile
  // `profile_sync_id` (one of AvailableAccountProfiles()), then opens a window
  // for it. `callback` gets false when the profile is not available or could
  // not be created.
  void CreateProfileForSyncId(const std::string& profile_sync_id,
                              base::OnceCallback<void(bool)> callback);

  // Deletes everything `profile` stored on the account: its Chromium sync data
  // (history, bookmarks, passwords, ...) and its entry under "Profiles on your
  // account" (DELETE /api/sync/profiles/<id>). The server ends the data at
  // once, whatever the other devices do; no upload brings it back.
  //
  // When the account has answered, this device stops syncing the profile: its
  // sync engine stops (and stays off until TurnProfileSyncBackOn()), "Sync open
  // tabs" and "Show on my other devices" are off, the data type choices are
  // back to the defaults and the profile's sync ID is forgotten, so turning sync
  // on again starts a new, empty profile on the account. Every other device that has the profile
  // does the same at its next poll (the account lists the profile as deleted).
  // Nothing already on a device is removed.
  //
  // `callback` gets true when the data is gone, false when it is not (not
  // signed in, no answer, refused). Only one deletion runs at a time.
  void DeleteProfileData(Profile* profile,
                         base::OnceCallback<void(bool)> callback);

  // Turns sync on again for a profile whose sync data was deleted: it syncs
  // from nothing, under a new ID, as soon as its sync engine starts.
  void TurnProfileSyncBackOn(Profile* profile);

  // Whether the user turned "Sync open tabs" on for `profile` (the pref),
  // regardless of sign-in.
  static bool IsTabSyncEnabled(Profile* profile);

  // Uploads and polls now if they are due, without waiting for the timers.
  // Mostly for tests.
  void SyncNow();

  void AddObserver(Observer* observer);
  void RemoveObserver(Observer* observer);

  // account::CloudAccountService::Observer:
  void OnCloudAccountChanged() override;

 private:
  using ResponseCallback =
      base::OnceCallback<void(std::optional<std::string> body, int status)>;

  void OnTick();
  void MaybeUploadSpaces();
  void MaybeUploadProfiles();
  void MaybePoll();
  bool IsAnyWindowFocused() const;
  std::vector<LocalSpace> CollectLocalSpaces(bool* any_enabled) const;
  std::vector<SyncedProfile> CollectProfiles(bool* any_enabled);
  // The account's stable id (subject), or empty while signed out.
  std::string subject_id() const;
  // Gives local profiles an ID of their own when the server says the one they
  // use belongs to another account (409 PROFILE_ID_TAKEN).
  void ReplaceTakenProfileIds(const std::vector<SyncedProfile>& account_list);
  std::string DeviceName() const;

  // True when the install token is known. Otherwise starts fetching it and
  // runs OnTick() once it arrives.
  bool EnsureCredentials();
  void FetchCredentials(uint64_t generation);
  void OnCredentials(uint64_t generation,
                     std::optional<launcher::InstallCredentials> credentials);
  // Whether the account may still hold a non-empty snapshot of this install
  // (kept across restarts, so an empty one can take it off).
  static bool SpacesMayBeOnServer();
  static void SetSpacesMayBeOnServer(bool value);

  void Send(const std::string& method,
            const std::string& path,
            std::string body,
            std::unique_ptr<network::SimpleURLLoader>* slot,
            ResponseCallback callback);
  void OnResponse(uint64_t generation,
                  std::unique_ptr<network::SimpleURLLoader>* slot,
                  ResponseCallback callback,
                  std::optional<std::string> body);

  void OnSpacesUploaded(std::string fingerprint,
                        bool uploaded_something,
                        std::optional<std::string> body,
                        int status);
  void OnProfilesUploaded(std::string fingerprint,
                          std::optional<std::string> body,
                          int status);
  void OnDevicesPolled(std::optional<std::string> body, int status);
  void OnProfilesPolled(std::optional<std::string> body, int status);

  void OnProfileDataDeleted(base::WeakPtr<Profile> profile,
                            std::optional<std::string> body,
                            int status);
  // Stops syncing `profile` on this device (see DeleteProfileData()).
  void EndProfileSync(Profile* profile);
  // Ends the sync of every local profile that the account lists as deleted.
  void EndSyncOfDeletedProfiles(const std::vector<SyncedProfile>& account_list);

  void BecomeInactive();
  void ScheduleTick();
  void RememberBoundProfile(const std::string& profile_sync_id);
  bool IsBoundLocally(const std::string& profile_sync_id) const;
  void Notify();

  base::TimeDelta upload_interval_;
  base::TimeDelta poll_interval_;
  // Set by --cloud-chrome-tab-sync-for-testing: polls without a focused window.
  bool poll_without_focus_ = false;

  bool was_active_ = false;
  UploadChangeTracker spaces_tracker_;
  UploadChangeTracker profiles_tracker_;
  bool spaces_in_flight_ = false;
  bool profiles_in_flight_ = false;
  // The server refused the last profile upload because an ID is owned by
  // another account; the next poll of the account's list finds which.
  bool profile_id_conflict_ = false;
  base::TimeTicks last_poll_;

  std::vector<DeviceSnapshot> devices_;
  std::vector<SyncedProfile> account_profiles_;

  // This install's token, the bearer for /api/sync/*; kept in memory only.
  std::string install_token_;
  bool credentials_in_flight_ = false;

  // Bumped on sign-out and unlink, so answers to old requests are dropped.
  uint64_t generation_ = 0;
  std::unique_ptr<network::SimpleURLLoader> spaces_up_loader_;
  std::unique_ptr<network::SimpleURLLoader> profiles_up_loader_;
  std::unique_ptr<network::SimpleURLLoader> devices_loader_;
  std::unique_ptr<network::SimpleURLLoader> profiles_down_loader_;
  std::unique_ptr<network::SimpleURLLoader> profile_delete_loader_;
  // The caller of the running DeleteProfileData(); run with false when sync
  // becomes inactive first.
  base::OnceCallback<void(bool)> profile_delete_callback_;

  base::OneShotTimer tick_timer_;
  base::ObserverList<Observer> observers_;
  base::ScopedObservation<account::CloudAccountService,
                          account::CloudAccountService::Observer>
      account_observation_{this};
  base::WeakPtrFactory<CloudTabSyncService> weak_factory_{this};
};

}  // namespace cloud_chrome::tab_sync

#endif  // CHROME_BROWSER_CLOUD_CHROME_SYNC_CLOUD_TAB_SYNC_SERVICE_H_
