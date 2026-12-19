// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef COMPONENTS_SYNC_SERVICE_SYNC_CUSTOM_ACCOUNT_SOURCE_H_
#define COMPONENTS_SYNC_SERVICE_SYNC_CUSTOM_ACCOUNT_SOURCE_H_

#include <optional>
#include <string>

#include "base/functional/callback.h"
#include "components/signin/public/identity_manager/access_token_info.h"
#include "components/signin/public/identity_manager/account_info.h"
#include "google_apis/gaia/google_service_auth_error.h"

namespace syncer {

// CloudChromium (design 04-account-sync, section F, "Browser auth"): a source
// of the sync account and of its bearer token that does not go through
// IdentityManager and Google's OAuth. SyncAuthManager uses it, when one is
// given to SyncServiceImpl, instead of the profile's Google primary account.
//
// The account is always treated as a consumer account that has not consented
// to Sync-the-feature (ConsentLevel::kSignin), so history, tabs and the other
// types are not stopped by the managed-status check.
class SyncCustomAccountSource {
 public:
  using TokenCallback = base::OnceCallback<void(GoogleServiceAuthError,
                                                signin::AccessTokenInfo)>;

  virtual ~SyncCustomAccountSource() = default;

  // The account to sync with, or nullopt while signed out.
  virtual std::optional<CoreAccountInfo> GetAccount() const = 0;

  // Whether GetAccount() is final (the saved account has been read).
  virtual bool IsLoaded() const = 0;

  // Fetches the bearer for the sync server. Runs `callback` once, possibly
  // synchronously. A transient error (CONNECTION_FAILED) is retried with
  // backoff; a persistent one pauses sync.
  virtual void FetchAccessToken(TokenCallback callback) = 0;

  // The ID of the profile's sync data on the server (the path of the sync
  // URL). With `create`, makes and remembers one when the profile has none
  // yet; without it, returns the empty string in that case.
  virtual std::string GetProfileSyncId(bool create) = 0;

  // `callback` runs whenever GetAccount() or IsLoaded() may have changed. Set
  // once, by SyncAuthManager.
  virtual void SetAccountChangedCallback(base::RepeatingClosure callback) = 0;
};

}  // namespace syncer

#endif  // COMPONENTS_SYNC_SERVICE_SYNC_CUSTOM_ACCOUNT_SOURCE_H_
