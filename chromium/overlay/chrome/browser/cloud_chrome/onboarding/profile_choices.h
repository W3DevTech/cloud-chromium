// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_ONBOARDING_PROFILE_CHOICES_H_
#define CHROME_BROWSER_CLOUD_CHROME_ONBOARDING_PROFILE_CHOICES_H_

#include <map>

#include "base/memory/weak_ptr.h"
#include "base/no_destructor.h"
#include "base/scoped_multi_source_observation.h"
#include "chrome/browser/ui/webui/cloud_chrome_onboarding/cloud_chrome_onboarding.mojom.h"
#include "components/sync/service/sync_service.h"
#include "components/sync/service/sync_service_observer.h"

class Profile;

namespace cloud_chrome::onboarding {

// The sync choices made on the onboarding page, for this run of the browser.
// The preference is per profile, so each choice is applied to every profile it
// is meant for, waiting for that profile's sync service when it is not ready.
class ProfileChoices : public syncer::SyncServiceObserver {
 public:
  static ProfileChoices* Get();

  ProfileChoices(const ProfileChoices&) = delete;
  ProfileChoices& operator=(const ProfileChoices&) = delete;

  // Whether a choice can be applied to `profile`'s sync service now.
  static bool IsSyncReady(Profile* profile);

  // The caller checks that the browser is signed in.
  void ApplySyncChoice(Profile* profile,
                       cloud_chrome_onboarding::mojom::SyncChoice choice,
                       bool enabled);
  // Gives a profile made by the page the choices already made on it.
  void CopyTo(Profile* from, Profile* to);
  bool HasPending(Profile* profile) const;

  // syncer::SyncServiceObserver:
  void OnStateChanged(syncer::SyncService* sync) override;
  void OnSyncShutdown(syncer::SyncService* sync) override;

 private:
  friend class base::NoDestructor<ProfileChoices>;
  using Choices = std::map<cloud_chrome_onboarding::mojom::SyncChoice, bool>;

  ProfileChoices();
  ~ProfileChoices() override;

  static void SetTypes(syncer::SyncService* sync, const Choices& choices);
  void ApplyPending(syncer::SyncService* sync);

  Choices made_;
  std::map<syncer::SyncService*, Choices> pending_;
  base::ScopedMultiSourceObservation<syncer::SyncService,
                                     syncer::SyncServiceObserver>
      observations_{this};
  base::WeakPtrFactory<ProfileChoices> weak_factory_{this};
};

}  // namespace cloud_chrome::onboarding

#endif  // CHROME_BROWSER_CLOUD_CHROME_ONBOARDING_PROFILE_CHOICES_H_
