// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_UPDATE_CLOUD_UPDATE_SERVICE_H_
#define CHROME_BROWSER_CLOUD_CHROME_UPDATE_CLOUD_UPDATE_SERVICE_H_

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "base/memory/weak_ptr.h"
#include "base/observer_list.h"
#include "base/observer_list_types.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "chrome/browser/cloud_chrome/update/update_manifest.h"
#include "url/gurl.h"

class PrefRegistrySimple;

namespace network {
class SimpleURLLoader;
}  // namespace network

namespace cloud_chrome::update {

// Checks GitHub Releases for a newer CloudChromium and tells the user.
//
// The running release is identified by cloudchromium-release.json, which the
// release workflow stamps into the package. Builds without it (local builds,
// cloud workers and test guests) never check. The manifest is fetched from
// releases/latest/download/ (GitHub's CDN, no API rate limit) and accepted
// only with a valid Ed25519 signature from the release key.
//
// This version only notifies; it does not install.
class CloudUpdateService {
 public:
  enum class State {
    kOff,        // See status().off_reason.
    kIdle,       // Waiting for the first check.
    kChecking,
    kUpToDate,
    kUpdateAvailable,  // status().available_tag; download from notes_url.
    kError,      // status().error; checks continue on schedule.
  };

  struct Status {
    State state = State::kIdle;
    std::string off_reason;
    std::string current_tag;  // Empty without a release identity.
    std::string available_tag;
    GURL notes_url;
    bool update_required = false;
    base::Time last_check;
    std::string error;
  };

  class Observer : public base::CheckedObserver {
   public:
    virtual void OnUpdateStatusChanged() = 0;
  };

  CloudUpdateService();
  CloudUpdateService(const CloudUpdateService&) = delete;
  CloudUpdateService& operator=(const CloudUpdateService&) = delete;
  ~CloudUpdateService();

  // The service owned by GlobalFeatures, or null.
  static CloudUpdateService* Get();

  static void RegisterLocalStatePrefs(PrefRegistrySimple* registry);

  // Reads the release identity and schedules the first check.
  void Start();

  // Checks now unless off or already checking.
  void CheckNow();

  const Status& status() const { return status_; }
  bool IsUpdateAvailable() const {
    return status_.state == State::kUpdateAvailable;
  }

  void AddObserver(Observer* observer);
  void RemoveObserver(Observer* observer);

 private:
  void OnIdentityRead(std::optional<std::string> contents);
  void ScheduleCheck(base::TimeDelta delay);
  void OnManifestFetched(std::optional<std::string> body);
  void OnSignatureFetched(std::string manifest,
                          std::optional<std::string> body);
  void Fetch(const GURL& url,
             base::OnceCallback<void(std::optional<std::string>)> callback);
  void OnFetchComplete(
      base::OnceCallback<void(std::optional<std::string>)> callback,
      std::optional<std::string> body);
  void Finish(State state, std::string error);
  void Notify();

  Status status_;
  std::optional<ReleaseIdentity> identity_;
  GURL base_url_;
  std::array<uint8_t, 32> public_key_;
  base::TimeDelta first_check_delay_;
  std::unique_ptr<network::SimpleURLLoader> loader_;
  base::OneShotTimer timer_;
  base::ObserverList<Observer> observers_;
  base::WeakPtrFactory<CloudUpdateService> weak_factory_{this};
};

}  // namespace cloud_chrome::update

#endif  // CHROME_BROWSER_CLOUD_CHROME_UPDATE_CLOUD_UPDATE_SERVICE_H_
