// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_LAUNCHER_CLOUD_LAUNCHER_CLIENT_H_
#define CHROME_BROWSER_CLOUD_CHROME_LAUNCHER_CLOUD_LAUNCHER_CLIENT_H_

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/timer/timer.h"
#include "url/gurl.h"

class PrefRegistrySimple;

namespace network {
class SimpleURLLoader;
}  // namespace network

namespace os_crypt_async {
class Encryptor;
}  // namespace os_crypt_async

namespace cloud_chrome::launcher {

// What the launcher says about this install's cloud sandbox.
struct SandboxStatus {
  enum class Kind {
    kRunning,
    kWaitlist,  // Registered, waiting for the operator to approve install_id.
    kError,
  };
  Kind kind = Kind::kError;
  std::string install_id;
  std::string message;  // For kWaitlist and kError.
  // kRunning only:
  GURL worker_origin;
  std::string session_token;  // The install token; the worker's bearer.
  std::string bridge_token;
  std::string subject_id;
};

// This install's identity at the launcher.
struct InstallCredentials {
  std::string install_id;
  std::string install_token;  // The bearer for this install; keep it private.
};

// Gives this installation its own boat.dev sandbox through the launcher on
// Vercel (decision D6): no sign-in, one system ID per install.
//
// The first use registers the install (POST /api/installs) and keeps the
// system ID in Local State and the install token encrypted with OSCrypt. Each
// EnsureSandbox() asks for the sandbox (POST /api/sandbox) and polls until it
// runs, waits for approval, or fails.
class CloudLauncherClient {
 public:
  using Callback = base::OnceCallback<void(const SandboxStatus&)>;
  // Null when the install could not be registered.
  using RegisteredCallback =
      base::OnceCallback<void(std::optional<InstallCredentials>)>;

  CloudLauncherClient();
  CloudLauncherClient(const CloudLauncherClient&) = delete;
  CloudLauncherClient& operator=(const CloudLauncherClient&) = delete;
  ~CloudLauncherClient();

  // The client owned by GlobalFeatures, or null.
  static CloudLauncherClient* Get();

  static void RegisterLocalStatePrefs(PrefRegistrySimple* registry);

  // The launcher origin (https://cloudchromium.w3dev.app unless a test
  // overrides it).
  const GURL& launcher_origin() const { return launcher_origin_; }

  // The system ID, or empty before the first registration.
  std::string install_id() const;

  // True for a worker origin this client may hand to the cloud page.
  bool IsAllowedWorkerOrigin(const GURL& origin) const;

  void EnsureSandbox(Callback callback);

  // Registers this install if needed, without asking for a sandbox, and hands
  // back its credentials. Used to link the install to a CloudChromium account.
  void EnsureRegistered(RegisteredCallback callback);

  // The outcome of the last EnsureSandbox, if any (for chrome://cloud-chrome-
  // status). Tokens are cleared; only the kind, message and origin remain.
  const std::optional<SandboxStatus>& last_status() const {
    return last_status_;
  }

 private:
  enum class Step { kIdle, kLoading, kRegistering, kRequesting };

  void OnEncryptor(scoped_refptr<os_crypt_async::Encryptor> encryptor);
  void Continue();
  void ContinueWithToken();
  void Register();
  void OnRegistered(std::optional<std::string> body, int status);
  void RequestSandbox();
  void OnSandbox(std::optional<std::string> body, int status);
  void Post(const std::string& path,
            const std::string& bearer,
            base::OnceCallback<void(std::optional<std::string>, int)> done);
  void OnPostComplete(base::OnceCallback<void(std::optional<std::string>, int)>
                          done,
                      std::optional<std::string> body);
  void Finish(SandboxStatus status);
  void Fail(std::string message);
  // Answers EnsureRegistered() callers once the install token is known.
  void FlushRegistered(bool ok);
  void ClearCredentials();

  GURL launcher_origin_;
  bool test_origins_ = false;
  Step step_ = Step::kIdle;
  scoped_refptr<os_crypt_async::Encryptor> encryptor_;
  std::string install_token_;
  int polls_ = 0;
  bool reregistered_ = false;
  std::vector<Callback> callbacks_;
  std::vector<RegisteredCallback> registered_callbacks_;
  // True while a run started by EnsureRegistered() has no sandbox callers; it
  // ends once the install token is known.
  bool register_only_ = false;
  std::unique_ptr<network::SimpleURLLoader> loader_;
  base::OneShotTimer retry_timer_;
  std::optional<SandboxStatus> last_status_;
  base::WeakPtrFactory<CloudLauncherClient> weak_factory_{this};
};

}  // namespace cloud_chrome::launcher

#endif  // CHROME_BROWSER_CLOUD_CHROME_LAUNCHER_CLOUD_LAUNCHER_CLIENT_H_
