// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_SESSIONS_H_
#define CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_SESSIONS_H_

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "base/memory/raw_ptr.h"
#include "base/scoped_observation.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_session.h"
#include "chrome/browser/cloud_chrome/machines/machine_registry.h"

class PrefRegistrySimple;
class Profile;

namespace cloud_chrome::cloud_tabs {

// The machine of tabs in this install's hosted cloud browser. An own computer
// is named by its machine id.
inline constexpr char kHostedMachineId[] = "hosted";

// Every session of this browser: one with the hosted cloud, which belongs to
// the install and serves all profiles, and one per own computer and profile,
// because each profile has its own Space there. Owned by GlobalFeatures.
class CloudSessions : public machines::MachineRegistry::Observer {
 public:
  explicit CloudSessions(machines::MachineRegistry* registry);
  CloudSessions(const CloudSessions&) = delete;
  CloudSessions& operator=(const CloudSessions&) = delete;
  ~CloudSessions() override;

  // The session of `profile` with `machine_id`. Null for a machine that is not
  // in the list, and for any own computer in an Incognito or Guest window.
  static CloudSession* Get(const std::string& machine_id, Profile* profile);

  static void RegisterProfilePrefs(PrefRegistrySimple* registry);

  CloudSession* GetFor(const std::string& machine_id, Profile* profile);

  // machines::MachineRegistry::Observer:
  void OnMachinePaired(const std::string& id) override;
  void OnMachineRemoved(const std::string& id) override;

 private:
  const raw_ptr<machines::MachineRegistry> registry_;
  std::unique_ptr<CloudSession> hosted_;
  // By machine and the profile's id.
  std::map<std::pair<std::string, std::string>, std::unique_ptr<CloudSession>>
      own_;
  base::ScopedObservation<machines::MachineRegistry,
                          machines::MachineRegistry::Observer>
      observation_{this};
};

}  // namespace cloud_chrome::cloud_tabs

#endif  // CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_SESSIONS_H_
