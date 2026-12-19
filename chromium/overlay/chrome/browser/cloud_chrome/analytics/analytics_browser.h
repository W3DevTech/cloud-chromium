// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_ANALYTICS_ANALYTICS_BROWSER_H_
#define CHROME_BROWSER_CLOUD_CHROME_ANALYTICS_ANALYTICS_BROWSER_H_

#include "url/gurl.h"

class PrefRegistrySimple;

namespace cloud_chrome::analytics {

class AnalyticsService;

// Registers the Local State prefs (answered, enabled, id, last version).
void RegisterLocalStatePrefs(PrefRegistrySimple* registry);

// The service owned by GlobalFeatures, or null (no browser process, guest
// sessions that have no global features, Android).
AnalyticsService* GetAnalyticsService();

// Starts `service` with what the browser process provides: Local State, the
// system network context, the launcher's origin (the same one the sandbox
// requests go to), this build's version and operating system, and the
// eligibility of this process (command line and environment).
void StartAnalyticsService(AnalyticsService* service);

// The privacy page on the site that lists exactly what is counted (the same
// origin the launcher is on). Empty when there is no launcher.
GURL PrivacyPageUrl();

}  // namespace cloud_chrome::analytics

#endif  // CHROME_BROWSER_CLOUD_CHROME_ANALYTICS_ANALYTICS_BROWSER_H_
