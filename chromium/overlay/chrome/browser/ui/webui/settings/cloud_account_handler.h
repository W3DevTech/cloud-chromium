// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_WEBUI_SETTINGS_CLOUD_ACCOUNT_HANDLER_H_
#define CHROME_BROWSER_UI_WEBUI_SETTINGS_CLOUD_ACCOUNT_HANDLER_H_

#include <string>

#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/values.h"
#include "chrome/browser/cloud_chrome/account/cloud_account_service.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_service.h"
#include "chrome/browser/cloud_chrome/sync/cloud_tab_sync_service.h"
#include "chrome/browser/ui/webui/settings/settings_page_ui_handler.h"

namespace settings {

// Backs the "CloudChromium account" section of chrome://settings: it reports
// the browser-wide account (email, system ID, cloud sandbox status) and starts
// sign-in and sign-out. The "Sync open tabs" and "Show this profile on my other devices" toggles
// are ordinary prefs (cloud_chrome.tab_sync_enabled and
// cloud_chrome.profile_sync_enabled) and need no handler. It also lists
// "Profiles on your account" and creates a local profile for one of them. It
// also deletes this profile's synced data from the account (after the page's
// confirmation).
class CloudAccountHandler
    : public SettingsPageUIHandler,
      public cloud_chrome::account::CloudAccountService::Observer,
      public cloud_chrome::analytics::AnalyticsService::Observer,
      public cloud_chrome::tab_sync::CloudTabSyncService::Observer {
 public:
  CloudAccountHandler();
  CloudAccountHandler(const CloudAccountHandler&) = delete;
  CloudAccountHandler& operator=(const CloudAccountHandler&) = delete;
  ~CloudAccountHandler() override;

  // SettingsPageUIHandler:
  void RegisterMessages() override;
  void OnJavascriptAllowed() override;
  void OnJavascriptDisallowed() override;

  // CloudAccountService::Observer:
  void OnCloudAccountChanged() override;

  // CloudTabSyncService::Observer:
  void OnCloudSyncChanged() override;

  // AnalyticsService::Observer:
  void OnAnalyticsStateChanged() override;

 private:
  void HandleGetState(const base::ListValue& args);
  void HandleSignIn(const base::ListValue& args);
  void HandleSignOut(const base::ListValue& args);
  void HandleCreateProfile(const base::ListValue& args);
  void HandleShowWelcomeGuide(const base::ListValue& args);
  void HandleSetAnalyticsEnabled(const base::ListValue& args);
  void HandleDeleteProfileData(const base::ListValue& args);
  void HandleTurnOnProfileSync(const base::ListValue& args);
  void OnProfileDataDeleted(const std::string& callback_id, bool success);
  void OnProfileCreated(bool success);

  void ResolveState(const std::string& callback_id);
  void OnSignInFinished(bool success, const std::string& message);
  void OnSignOutFinished(bool success);
  void FireState();
  base::DictValue BuildState();

  // Shown under the account while a sign-in or sign-out failed.
  std::string last_message_;
  base::ScopedObservation<
      cloud_chrome::account::CloudAccountService,
      cloud_chrome::account::CloudAccountService::Observer>
      observation_{this};
  base::ScopedObservation<
      cloud_chrome::tab_sync::CloudTabSyncService,
      cloud_chrome::tab_sync::CloudTabSyncService::Observer>
      sync_observation_{this};
  base::ScopedObservation<
      cloud_chrome::analytics::AnalyticsService,
      cloud_chrome::analytics::AnalyticsService::Observer>
      analytics_observation_{this};
  base::WeakPtrFactory<CloudAccountHandler> weak_factory_{this};
};

}  // namespace settings

#endif  // CHROME_BROWSER_UI_WEBUI_SETTINGS_CLOUD_ACCOUNT_HANDLER_H_
