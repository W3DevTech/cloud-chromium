// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_navigation_throttle.h"

#include <memory>

#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_helper.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/navigation_throttle_registry.h"

namespace cloud_chrome::cloud_tabs {

// static
void CloudTabNavigationThrottle::CreateAndAdd(
    content::NavigationThrottleRegistry& registry) {
  content::NavigationHandle& handle = registry.GetNavigationHandle();
  CloudTabHelper* helper =
      CloudTabHelper::FromWebContents(handle.GetWebContents());
  if (helper && helper->showing_cloud()) {
    registry.AddThrottle(
        std::make_unique<CloudTabNavigationThrottle>(registry));
  }
}

CloudTabNavigationThrottle::CloudTabNavigationThrottle(
    content::NavigationThrottleRegistry& registry)
    : content::NavigationThrottle(registry) {}

CloudTabNavigationThrottle::~CloudTabNavigationThrottle() = default;

content::NavigationThrottle::ThrottleCheckResult
CloudTabNavigationThrottle::WillStartRequest() {
  CloudTabHelper* helper = CloudTabHelper::FromWebContents(
      navigation_handle()->GetWebContents());
  return helper && helper->TakeNavigation(navigation_handle())
             ? CANCEL_AND_IGNORE
             : PROCEED;
}

const char* CloudTabNavigationThrottle::GetNameForLogging() {
  return "CloudTabNavigationThrottle";
}

}  // namespace cloud_chrome::cloud_tabs
