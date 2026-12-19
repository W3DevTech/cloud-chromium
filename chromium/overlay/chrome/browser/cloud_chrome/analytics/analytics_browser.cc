// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/analytics/analytics_browser.h"

#include <memory>
#include <utility>

#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_batch.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_consent.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_crash_observer.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_eligibility.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_service.h"
#include "chrome/browser/cloud_chrome/launcher/cloud_launcher_client.h"
#include "chrome/browser/global_features.h"
#include "components/version_info/version_info.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"

namespace cloud_chrome::analytics {

void RegisterLocalStatePrefs(PrefRegistrySimple* registry) {
  AnalyticsConsent::RegisterPrefs(registry);
}

AnalyticsService* GetAnalyticsService() {
  if (!g_browser_process || !g_browser_process->GetFeatures()) {
    return nullptr;
  }
  return g_browser_process->GetFeatures()->cloud_analytics_service();
}

GURL PrivacyPageUrl() {
  if (auto* launcher = launcher::CloudLauncherClient::Get()) {
    const GURL& origin = launcher->launcher_origin();
    if (origin.is_valid()) {
      return origin.Resolve("/privacy/");
    }
  }
  return GURL();
}

void StartAnalyticsService(AnalyticsService* service) {
  if (!service || !g_browser_process || !g_browser_process->local_state()) {
    return;
  }
  AnalyticsService::Options options;
  options.local_state = g_browser_process->local_state();
  options.url_loader_factory = g_browser_process->shared_url_loader_factory();
  if (auto* launcher = launcher::CloudLauncherClient::Get()) {
    options.launcher_origin = launcher->launcher_origin();
  }
  options.app_version = std::string(version_info::GetVersionNumber());
  options.os = std::string(CurrentOs());
  options.eligibility = EvaluateEligibilityForThisProcess();
  service->Start(std::move(options));
  service->AddHelper(std::make_unique<AnalyticsCrashObserver>());
}

}  // namespace cloud_chrome::analytics
