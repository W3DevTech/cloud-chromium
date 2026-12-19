// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/cloud_browsing.h"

#include "base/command_line.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/common/chrome_switches.h"
#include "chrome/common/pref_names.h"
#include "components/prefs/pref_service.h"

namespace cloud_chrome {

bool IsCloudBrowsingEnabled(const Profile* profile) {
  if (base::CommandLine::ForCurrentProcess()->HasSwitch(
          switches::kEnableCloudBrowsing)) {
    return true;
  }
  return profile && profile->GetPrefs() &&
         profile->GetPrefs()->GetBoolean(
             prefs::kCloudChromeBrowsingEnabled);
}

bool IsSpacesEnabled(const Profile* profile) {
  const base::CommandLine& command_line =
      *base::CommandLine::ForCurrentProcess();
  if (command_line.HasSwitch(switches::kEnableCloudBrowsing)) {
    return true;
  }
  if (command_line.HasSwitch(switches::kDisableSpaces)) {
    return false;
  }
  return profile && profile->GetPrefs() &&
         profile->GetPrefs()->GetBoolean(prefs::kCloudChromeSpacesEnabled);
}

bool IsSpaceLayoutEnabled(const Profile* profile) {
  return profile && !profile->IsOffTheRecord() && IsSpacesEnabled(profile);
}

}  // namespace cloud_chrome
