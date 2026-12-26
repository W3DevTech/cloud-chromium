// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_TAB_TARGETS_H_
#define CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_TAB_TARGETS_H_

#include <string>
#include <vector>

class Profile;

namespace cloud_chrome::cloud_tabs {

// Which computers a profile's tabs may run on: the hosted cloud while Cloud
// browsing is on, and each own computer while it is paired.

// Own computers are for regular profiles: not Incognito, not Guest.
bool MayUseOwnMachines(Profile* profile);

// Whether a tab of `profile` may run on `machine_id` now.
bool IsMachineAllowed(Profile* profile, const std::string& machine_id);

// Cloud browsing is on, or a computer is paired: the status page, the sidebar
// button and the tab menu show then.
bool AreCloudTabsAvailable(Profile* profile);

// Also true after the last computer was removed: a restored tab that ran there
// still shows the page that says so.
bool MayShowCloudTabPage(Profile* profile);

// The name of an own computer; empty for the hosted cloud and for a computer
// that was removed.
std::string MachineName(const std::string& machine_id);

// The computers a tab can be moved to: the own ones by name, then the hosted
// cloud.
std::vector<std::string> CloudTabTargets(Profile* profile);

}  // namespace cloud_chrome::cloud_tabs

#endif  // CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_TAB_TARGETS_H_
