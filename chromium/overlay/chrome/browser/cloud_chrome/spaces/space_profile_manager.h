// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_PROFILE_MANAGER_H_
#define CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_PROFILE_MANAGER_H_

#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_multi_source_observation.h"
#include "base/scoped_observation.h"
#include "chrome/browser/profiles/profile_manager_observer.h"
#include "chrome/browser/profiles/profile_observer.h"

class Profile;
class ProfileManager;

namespace cloud_chrome::spaces {

// Resolves the stable on-disk Profile path for each product Space and delegates
// profile construction to Chromium's UI-thread ProfileManager.
class SpaceProfileManager : public ProfileManagerObserver,
                            public ProfileObserver {
 public:
  using ProfileCallback = base::OnceCallback<void(Profile*)>;

  explicit SpaceProfileManager(ProfileManager* profile_manager);
  SpaceProfileManager(const SpaceProfileManager&) = delete;
  SpaceProfileManager& operator=(const SpaceProfileManager&) = delete;
  ~SpaceProfileManager() override;

  static bool IsValidSpaceId(std::string_view space_id);

  // Returns a deterministic profile path below the browser user-data
  // directory. It is intentionally opaque so a product Space ID is not used
  // directly as a host filesystem name.
  base::FilePath ProfilePathForSpace(std::string_view space_id) const;

  // Loads or creates the profile for |space_id|. Concurrent requests for the
  // same Space share one ProfileManager operation and all receive the same
  // result. A null result reports invalid input, shutdown, or profile
  // initialization failure.
  void EnsureProfile(std::string space_id, ProfileCallback callback);

  Profile* GetLoadedProfile(std::string_view space_id) const;

  // ProfileManagerObserver:
  void OnProfileManagerDestroying() override;

  // ProfileObserver:
  void OnProfileWillBeDestroyed(Profile* profile) override;

 private:
  void OnProfileInitialized(std::string space_id, Profile* profile);
  void DrainPendingCallbacks();
  void ObserveProfile(Profile* profile);

  raw_ptr<ProfileManager> profile_manager_;
  base::ScopedObservation<ProfileManager, ProfileManagerObserver>
      profile_manager_observation_{this};
  base::ScopedMultiSourceObservation<Profile, ProfileObserver>
      observed_profiles_{this};
  std::map<std::string, raw_ptr<Profile>, std::less<>> loaded_profiles_;
  std::map<std::string, std::vector<ProfileCallback>, std::less<>>
      pending_callbacks_;
  base::WeakPtrFactory<SpaceProfileManager> weak_ptr_factory_{this};
};

}  // namespace cloud_chrome::spaces

#endif  // CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_PROFILE_MANAGER_H_
