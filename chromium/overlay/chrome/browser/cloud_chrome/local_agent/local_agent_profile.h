// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_PROFILE_H_
#define CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_PROFILE_H_

#include <string>
#include <utility>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/callback.h"

class Profile;

// The profile an agent's Space uses: a throwaway one of its own, or the one the
// user chose in Settings.
namespace cloud_chrome::local_agent {

using ProfileCallback = base::OnceCallback<void(Profile*)>;

// A new, empty, hidden profile with downloads blocked. It is deleted when its
// last window closes. Null on failure.
void CreateAgentProfile(ProfileCallback callback);

// Deletes a profile made by CreateAgentProfile() that never got a window.
void DeleteUnusedAgentProfile(Profile* profile);

// Loads the profile in directory `base_name`. Null when there is no such
// profile of the user's or it cannot load.
void LoadSharedProfile(const std::string& base_name, ProfileCallback callback);

// The user's profiles that can be shared: {directory name, display name}.
std::vector<std::pair<std::string, std::u16string>> ListShareableProfiles();
bool IsShareableProfile(const std::string& base_name);

}  // namespace cloud_chrome::local_agent

#endif  // CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_PROFILE_H_
