// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_ANALYTICS_ANALYTICS_CONSENT_H_
#define CHROME_BROWSER_CLOUD_CHROME_ANALYTICS_ANALYTICS_CONSENT_H_

#include <string>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"

class PrefRegistrySimple;
class PrefService;

namespace cloud_chrome::analytics {

// The person's answer about usage statistics and the random id that goes with
// a yes. All of it lives in Local State (the browser, not a profile):
//
//   cloud_chrome.analytics.answered      Settings, the first-run page or the
//                                        prompt (off by default) was answered
//   cloud_chrome.analytics.enabled       the answer was yes
//   cloud_chrome.analytics.id            the random analytics id; empty unless
//                                        enabled
//   cloud_chrome.analytics.last_version  the version that last reported, to
//                                        notice an update; empty unless enabled
//
// Everything is off until the person says yes (defaults: false, false, empty,
// empty), also for a profile that existed before this feature. A yes makes a
// new random UUID v4 that is not derived from, stored next to or sent with the
// System ID, the account or anything else. A no (or turning the switch off)
// deletes the id and the last version, and a later yes makes a new id, so one
// id never outlives one period of consent.
class AnalyticsConsent {
 public:
  using IdGenerator = base::RepeatingCallback<std::string()>;

  static void RegisterPrefs(PrefRegistrySimple* registry);

  // `local_state` outlives this object. `generator` makes ids (a random UUID
  // v4 by default); tests pass a fixed one.
  explicit AnalyticsConsent(PrefService* local_state,
                            IdGenerator generator = IdGenerator());
  AnalyticsConsent(const AnalyticsConsent&) = delete;
  AnalyticsConsent& operator=(const AnalyticsConsent&) = delete;
  ~AnalyticsConsent();

  // Whether the person was asked and answered, yes or no.
  bool answered() const;
  // Whether the answer is yes. True only with a valid id.
  bool enabled() const;
  // The id while enabled; empty otherwise.
  std::string id() const;
  std::string last_version() const;

  // The person said yes: makes a new id (unless one is in use) and writes it.
  void Enable();
  // The person said no, or turned the switch off: forgets the id and the last
  // version, and writes the file now so that the deletion does not wait for
  // the next scheduled write.
  void Disable();

  // Remembers the version that reported (only while enabled).
  void SetLastVersion(const std::string& version);

 private:
  // Makes the stored state consistent: no id without a yes, a yes always with
  // a valid id (a stored yes with a damaged id turns into a no, it never sends
  // under an invented id).
  void Heal();
  void Commit();

  const raw_ptr<PrefService> local_state_;
  IdGenerator generator_;
};

}  // namespace cloud_chrome::analytics

#endif  // CHROME_BROWSER_CLOUD_CHROME_ANALYTICS_ANALYTICS_CONSENT_H_
