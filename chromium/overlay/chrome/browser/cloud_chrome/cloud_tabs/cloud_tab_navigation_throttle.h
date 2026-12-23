// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_TAB_NAVIGATION_THROTTLE_H_
#define CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_TAB_NAVIGATION_THROTTLE_H_

#include "content/public/browser/navigation_throttle.h"

namespace cloud_chrome::cloud_tabs {

// An address typed or picked in a live cloud tab opens in the cloud.
class CloudTabNavigationThrottle : public content::NavigationThrottle {
 public:
  static void CreateAndAdd(content::NavigationThrottleRegistry& registry);

  explicit CloudTabNavigationThrottle(
      content::NavigationThrottleRegistry& registry);
  ~CloudTabNavigationThrottle() override;

  // content::NavigationThrottle:
  ThrottleCheckResult WillStartRequest() override;
  const char* GetNameForLogging() override;
};

}  // namespace cloud_chrome::cloud_tabs

#endif  // CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_TAB_NAVIGATION_THROTTLE_H_
