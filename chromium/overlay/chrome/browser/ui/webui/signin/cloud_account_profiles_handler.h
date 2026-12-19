// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_WEBUI_SIGNIN_CLOUD_ACCOUNT_PROFILES_HANDLER_H_
#define CHROME_BROWSER_UI_WEBUI_SIGNIN_CLOUD_ACCOUNT_PROFILES_HANDLER_H_

#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/values.h"
#include "chrome/browser/cloud_chrome/sync/cloud_tab_sync_service.h"
#include "content/public/browser/web_ui_message_handler.h"

// Backs "Profiles on your account" in the profile picker (design
// 04-account-sync, section E): it lists the account's profiles this install
// does not have yet and creates a local profile for one of them.
class CloudAccountProfilesHandler
    : public content::WebUIMessageHandler,
      public cloud_chrome::tab_sync::CloudTabSyncService::Observer {
 public:
  CloudAccountProfilesHandler();
  CloudAccountProfilesHandler(const CloudAccountProfilesHandler&) = delete;
  CloudAccountProfilesHandler& operator=(const CloudAccountProfilesHandler&) =
      delete;
  ~CloudAccountProfilesHandler() override;

  // content::WebUIMessageHandler:
  void RegisterMessages() override;
  void OnJavascriptAllowed() override;
  void OnJavascriptDisallowed() override;

  // CloudTabSyncService::Observer:
  void OnCloudSyncChanged() override;

 private:
  void HandleGetProfiles(const base::ListValue& args);
  void HandleCreateProfile(const base::ListValue& args);
  void OnProfileCreated(bool success);
  base::ListValue BuildProfiles() const;

  base::ScopedObservation<
      cloud_chrome::tab_sync::CloudTabSyncService,
      cloud_chrome::tab_sync::CloudTabSyncService::Observer>
      observation_{this};
  base::WeakPtrFactory<CloudAccountProfilesHandler> weak_factory_{this};
};

#endif  // CHROME_BROWSER_UI_WEBUI_SIGNIN_CLOUD_ACCOUNT_PROFILES_HANDLER_H_
