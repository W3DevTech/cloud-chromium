// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_ACCOUNT_CLOUD_ACCOUNT_SERVICE_H_
#define CHROME_BROWSER_CLOUD_CHROME_ACCOUNT_CLOUD_ACCOUNT_SERVICE_H_

#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/files/scoped_file.h"
#include "base/functional/callback.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/observer_list.h"
#include "base/observer_list_types.h"
#include "base/time/time.h"
#include "chrome/browser/cloud_chrome/identity/login_callback.h"
#include "chrome/browser/cloud_chrome/launcher/cloud_launcher_client.h"
#include "url/gurl.h"

class PrefRegistrySimple;

namespace network {
class SimpleURLLoader;
}  // namespace network

namespace os_crypt_async {
class Encryptor;
}  // namespace os_crypt_async

namespace cloud_chrome::account {

// The browser-wide CloudChromium account (design 04-account-sync, section B).
//
// It owns the PKCE loopback sign-in against the product origin
// (https://cloudchromium.w3dev.app unless --cloud-chrome-product-origin
// overrides it) and keeps the resulting session in Local State, encrypted with
// OSCrypt, together with the account's email and subject. After a sign-in it
// links this install to the account (POST /api/installs/link); signing out
// unlinks the install and revokes the session.
//
// Signing in is optional: an install that never signs in keeps working with
// its system ID (decision D6).
class CloudAccountService {
 public:
  // Opens the authorization page in the user's browser.
  using OpenUrlCallback = base::OnceCallback<void(const GURL&)>;
  // `message` explains a failure in words the user can read.
  using SignInCallback =
      base::OnceCallback<void(bool success, const std::string& message)>;
  using SignOutCallback = base::OnceCallback<void(bool success)>;

  class Observer : public base::CheckedObserver {
   public:
    // Signed in, signed out, linked or unlinked.
    virtual void OnCloudAccountChanged() = 0;
  };

  CloudAccountService();
  CloudAccountService(const CloudAccountService&) = delete;
  CloudAccountService& operator=(const CloudAccountService&) = delete;
  ~CloudAccountService();

  // The service owned by GlobalFeatures, or null.
  static CloudAccountService* Get();

  static void RegisterLocalStatePrefs(PrefRegistrySimple* registry);

  // Decrypts the saved session. If it is signed in but not yet linked, it
  // retries the link.
  void Start();

  // Runs `callback` once the saved session has been read (now, if it has).
  void WhenLoaded(base::OnceClosure callback);
  bool loaded() const { return loaded_; }

  // This browser has a CloudChromium account: it is linked to one (which
  // outlives the product session), or a session is still valid.
  bool signed_in() const;
  // The product session is present and unexpired. It lasts minutes to hours,
  // while the link and the install token (what sync uses) do not expire, so
  // an expired session does not sign the browser out.
  bool session_valid() const;
  const std::string& email() const { return email_; }
  const std::string& subject_id() const { return subject_id_; }
  // The product session token; the bearer for the product origin. Keep it out
  // of logs and pages.
  const std::string& session_token() const { return session_token_; }
  base::Time expires_at() const { return expires_at_; }
  // The email, or the subject when the server did not tell us the email.
  std::string display_name() const;
  // True while a sign-out (unlink, then revoke) is running. Sync pauses then.
  bool sign_out_in_progress() const { return !sign_out_callbacks_.empty() || forgetting_; }

  // Whether this install is linked to the account (POST /api/installs/link
  // succeeded and no unlink has happened since).
  bool linked() const { return linked_; }
  // Why the last link attempt failed; empty otherwise.
  const std::string& link_error() const { return link_error_; }
  bool link_in_flight() const { return link_in_flight_; }

  // The product origin. True for `uses_launcher()` when it is the launcher
  // itself (the default), false when --cloud-chrome-product-origin names a
  // control plane that speaks /product/* directly.
  GURL product_origin() const;
  bool uses_launcher() const;

  // Starts the PKCE loopback sign-in. `open_url` is told where to send the
  // user; `callback` runs once with the outcome. Does nothing but report if
  // already signed in or a sign-in is already running.
  void SignIn(OpenUrlCallback open_url, SignInCallback callback);
  // Abandons a running sign-in; its callback reports failure.
  void CancelSignIn();
  bool sign_in_in_progress() const { return !!sign_in_callback_; }

  // Unlinks this install and revokes the session, then forgets it. The unlink
  // needs only the install token, so it runs even when the session has expired.
  // When the server cannot be reached the account stays (still linked), so the
  // user can try again; it is retried at the next start when it was a leftover.
  void SignOut(SignOutCallback callback);

  // Links this install to the account now (also run after sign-in and at
  // startup while unlinked). No-op unless signed in and not linked.
  void Link();

  void AddObserver(Observer* observer);
  void RemoveObserver(Observer* observer);

 private:
  using PostCallback =
      base::OnceCallback<void(std::optional<std::string> body, int status)>;

  void OnEncryptor(scoped_refptr<os_crypt_async::Encryptor> encryptor);
  void OnLoadedDeferred();
  void FinishLoading();
  // Retries what a restart interrupted: undoing a leftover link, or linking.
  void ResumePendingWork();
  void Post(const std::string& path,
            const std::string& bearer,
            std::string body,
            PostCallback callback);
  void OnPostComplete(uint64_t generation, PostCallback callback,
                      std::optional<std::string> body);
  std::string LoginPath(const std::string& step) const;

  // Opens the loopback listener for the current sign-in and asks the service to
  // start it.
  void ListenForCallback();
  void OnLoginStart(std::optional<std::string> body, int status);
  void OnCallback(uint64_t sign_in_id,
                  std::optional<identity::LoginCallback> callback);
  void OnLoginComplete(std::optional<std::string> body, int status);
  void FailSignIn(const std::string& message);
  bool IsAuthorizationUrl(const GURL& url) const;

  void OnInstallCredentials(
      uint64_t generation,
      std::optional<launcher::InstallCredentials> credentials);
  void OnLinkResponse(std::optional<std::string> body, int status);
  // The install is linked to another account on the server: release it with
  // the install token, then link again (once).
  void ReleaseConflictingLink();
  void OnConflictCredentials(
      uint64_t generation,
      std::optional<launcher::InstallCredentials> credentials);
  void OnConflictReleased(std::optional<std::string> body, int status);

  void BeginUnlink();
  void OnUnlinkCredentials(
      uint64_t generation,
      std::optional<launcher::InstallCredentials> credentials);
  void OnUnlinked(std::optional<std::string> body, int status);
  void Revoke();
  void OnRevoked(std::optional<std::string> body, int status);
  void FinishSignOut(bool success);

  void BumpGeneration();
  bool SaveSession();
  void SaveLinked();
  void ClearSession();
  void Notify();

  bool loaded_ = false;
  bool loading_ = false;
  std::vector<base::OnceClosure> load_waiters_;
  scoped_refptr<os_crypt_async::Encryptor> encryptor_;

  // The saved session (decrypted).
  std::string session_token_;
  std::string email_;
  std::string subject_id_;
  std::string session_origin_;
  base::Time expires_at_;
  bool linked_ = false;
  std::string link_error_;
  bool link_in_flight_ = false;
  // The link was already retried after releasing another account's link.
  bool conflict_retried_ = false;
  // A leftover link (its session could not be read) is being undone.
  bool forgetting_ = false;

  // Sign-in in flight.
  SignInCallback sign_in_callback_;
  OpenUrlCallback open_url_;
  std::shared_ptr<std::atomic_bool> callback_cancelled_;
  std::unique_ptr<base::ScopedFD> callback_listener_;
  // A WaitForCallback task owns the listener and its port until it replies,
  // which after a cancel is up to half a second later.
  bool callback_waiter_running_ = false;
  std::string flow_id_;
  std::string state_;
  uint64_t sign_in_id_ = 0;

  // Sign-out in flight.
  std::vector<SignOutCallback> sign_out_callbacks_;

  // Bumped to drop the answers of requests that no longer matter.
  uint64_t generation_ = 0;
  std::unique_ptr<network::SimpleURLLoader> loader_;
  base::ObserverList<Observer> observers_;
  base::WeakPtrFactory<CloudAccountService> weak_factory_{this};
};

}  // namespace cloud_chrome::account

#endif  // CHROME_BROWSER_CLOUD_CHROME_ACCOUNT_CLOUD_ACCOUNT_SERVICE_H_
