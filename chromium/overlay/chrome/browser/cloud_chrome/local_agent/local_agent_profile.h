// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_PROFILE_H_
#define CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_PROFILE_H_

#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/callback.h"

class Profile;

// The profile an agent's Space uses: a throwaway one of its own, or one of the
// user's that they switched on for agents.
namespace cloud_chrome::local_agent {

using ProfileCallback = base::OnceCallback<void(Profile*)>;

// A new, empty, hidden profile with downloads blocked. It is deleted when its
// last window closes. Null on failure.
void CreateAgentProfile(ProfileCallback callback);

// Deletes a profile made by CreateAgentProfile() that never got a window.
void DeleteUnusedAgentProfile(Profile* profile);

// Whether agents may use the profile in `path` now: an ordinary profile of the
// user's whose switch is on, that is not locked, supervised or being deleted,
// and that no policy keeps from automation. Asked anew each time.
bool IsAvailable(const base::FilePath& path);

// Whether a loaded `profile` may not be driven by developer tools, which also
// rules out agents. Known only once the profile is loaded.
bool IsForbiddenByProfilePolicy(Profile* profile);

struct AvailableProfile {
  base::FilePath path;
  // What a program names it by; survives a rename.
  std::string id;
  // The name the person sees, cleaned.
  std::u16string name;
};
// The profiles agents may use, in display order.
std::vector<AvailableProfile> ListAvailableProfiles();

// Loads the profile in `path`. Null when it cannot load.
void LoadSharedProfile(const base::FilePath& path, ProfileCallback callback);

// Why a profile's switch cannot be on.
enum class SwitchBlock { kNone, kLocked, kSupervised, kPolicy };

// A row of the Settings list: an ordinary profile, switched on or not.
struct SwitchProfile {
  base::FilePath path;
  std::u16string name;
  bool allowed = false;
  SwitchBlock blocked = SwitchBlock::kNone;
};
// Every ordinary profile of the user's, in display order.
std::vector<SwitchProfile> ListSwitchProfiles();

}  // namespace cloud_chrome::local_agent

#endif  // CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_PROFILE_H_
