// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_TAB_SERVICE_H_
#define CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_TAB_SERVICE_H_

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "chrome/browser/cloud_chrome/account/cloud_account_service.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_sessions.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_helper.h"
#include "chrome/browser/cloud_chrome/machines/machine_registry.h"
#include "components/keyed_service/core/keyed_service.h"
#include "components/prefs/pref_change_registrar.h"
#include "url/gurl.h"

class PrefRegistrySimple;
class Profile;

namespace cloud_chrome::cloud_tabs {

// Which cloud page a cloud tab ID stands for. No tokens.
struct CloudTabBinding {
  std::string space_id;
  std::string page_id;
  GURL last_url;
  // The computer it is on. A saved entry without one is on the hosted cloud.
  std::string machine_id = kHostedMachineId;
};

// A profile's cloud tabs: moves, saved bindings, tabs the cloud opens, and
// closing the cloud pages of tabs that are gone. Incognito and Guest have none.
// Tabs on own computers are cloud tabs too, but neither the account nor the
// Cloud browsing setting is theirs.
class CloudTabService : public KeyedService,
                        public account::CloudAccountService::Observer,
                        public machines::MachineRegistry::Observer {
 public:
  // {cloud tab ID: {spaceId, pageId, lastUrl, lastSeen, machineId}}
  static constexpr char kBindingsPref[] = "cloud_chrome.cloud_tabs";
  static void RegisterProfilePrefs(PrefRegistrySimple* registry);

  // How long a closed or left cloud page stays. Shortened by tests.
  static base::TimeDelta& release_delay();

  explicit CloudTabService(Profile* profile);
  ~CloudTabService() override;

  // To the computer the tab's helper is set to.
  void MoveTab(content::WebContents* contents,
               CloudTabHelper::MoveCallback callback);
  void CancelMove(content::WebContents* contents);

  // The tab showing cloud tab `id`.
  void Claim(const std::string& id, CloudTabHelper* helper);
  bool IsOwnedByAnother(const std::string& id,
                        const CloudTabHelper* helper) const;
  // Saves the page a tab shows.
  void Remember(const std::string& id,
                CloudTabHelper* helper,
                const CloudTabBinding& binding);
  std::optional<CloudTabBinding> GetBinding(const std::string& id) const;
  // The tab no longer shows it: the page closes after `release_delay()`.
  void Release(const std::string& id, CloudTabHelper* helper);
  // The tab shows it again. False when its page has been closed.
  bool Retain(const std::string& id, CloudTabHelper* helper);
  // True if the page was about to be closed; it is kept now.
  bool TakeReleased(const std::string& id);
  // Drops the binding; the caller closes the page.
  void Forget(const std::string& id);
  // Closes the pages of bindings no tab has had for a day.
  void Sweep();

  // A tab for a page the cloud page of `opener` opened, on that computer.
  void OpenChild(base::WeakPtr<content::WebContents> opener,
                 const std::string& machine_id,
                 const std::string& page_id,
                 const GURL& url,
                 bool foreground);

  base::WeakPtr<CloudTabService> AsWeakPtr();

  // KeyedService:
  void Shutdown() override;

  // account::CloudAccountService::Observer:
  void OnCloudAccountChanged() override;
  // As if this account had been another, so that the next change of account
  // notification is a change.
  void set_account_for_testing(const std::string& subject) {
    subject_ = subject;
  }

  // machines::MachineRegistry::Observer:
  void OnMachineRemoved(const std::string& id) override;
  void OnMachineRegistryDestroyed() override;

 private:
  void CloseReleased(const std::string& id);
  void OnCloudBrowsingChanged();
  // The tabs on the hosted cloud.
  void DisconnectHosted(const std::string& reason);
  // Drops every binding of `machine_id`; its pages are not closed.
  void ForgetBindingsOf(const std::string& machine_id);

  const raw_ptr<Profile> profile_;
  std::map<std::string, base::WeakPtr<CloudTabHelper>> owners_;
  std::map<std::string, std::unique_ptr<base::OneShotTimer>> released_;
  // By computer: when tabs its pages opened were added, the last minute.
  std::map<std::string, std::vector<base::TimeTicks>> opened_;
  std::string subject_;
  PrefChangeRegistrar prefs_;
  base::ScopedObservation<account::CloudAccountService,
                          account::CloudAccountService::Observer>
      account_{this};
  base::ScopedObservation<machines::MachineRegistry,
                          machines::MachineRegistry::Observer>
      registry_{this};
  base::WeakPtrFactory<CloudTabService> weak_factory_{this};
};

}  // namespace cloud_chrome::cloud_tabs

#endif  // CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_TAB_SERVICE_H_
