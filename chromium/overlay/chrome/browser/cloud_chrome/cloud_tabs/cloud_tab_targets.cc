// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_targets.h"

#include <algorithm>
#include <utility>

#include "base/strings/string_util.h"
#include "chrome/browser/cloud_chrome/cloud_browsing.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_sessions.h"
#include "chrome/browser/cloud_chrome/machines/machine_registry.h"
#include "chrome/browser/profiles/profile.h"

namespace cloud_chrome::cloud_tabs {

bool MayUseOwnMachines(Profile* profile) {
  return profile && !profile->IsOffTheRecord() && !profile->IsGuestSession() &&
         machines::MachineRegistry::Get();
}

bool IsMachineAllowed(Profile* profile, const std::string& machine_id) {
  if (machine_id == kHostedMachineId) {
    return IsCloudBrowsingEnabled(profile);
  }
  return MayUseOwnMachines(profile) &&
         machines::MachineRegistry::Get()->Find(machine_id);
}

bool AreCloudTabsAvailable(Profile* profile) {
  return IsCloudBrowsingEnabled(profile) ||
         (MayUseOwnMachines(profile) &&
          !machines::MachineRegistry::Get()->List().empty());
}

bool MayShowCloudTabPage(Profile* profile) {
  return IsCloudBrowsingEnabled(profile) ||
         (MayUseOwnMachines(profile) &&
          machines::MachineRegistry::Get()->HasPaired());
}

std::string MachineName(const std::string& machine_id) {
  machines::MachineRegistry* registry = machines::MachineRegistry::Get();
  if (machine_id == kHostedMachineId || !registry) {
    return std::string();
  }
  const auto machine = registry->Find(machine_id);
  return machine ? machine->name : std::string();
}

std::vector<std::string> CloudTabTargets(Profile* profile) {
  std::vector<std::string> targets;
  if (MayUseOwnMachines(profile)) {
    std::vector<machines::Machine> list =
        machines::MachineRegistry::Get()->List();
    std::ranges::stable_sort(list, [](const auto& a, const auto& b) {
      return base::CompareCaseInsensitiveASCII(a.name, b.name) < 0;
    });
    for (const machines::Machine& machine : list) {
      targets.push_back(machine.id);
    }
  }
  if (IsCloudBrowsingEnabled(profile)) {
    targets.push_back(kHostedMachineId);
  }
  return targets;
}

}  // namespace cloud_chrome::cloud_tabs
