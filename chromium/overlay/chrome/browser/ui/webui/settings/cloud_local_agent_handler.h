// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_WEBUI_SETTINGS_CLOUD_LOCAL_AGENT_HANDLER_H_
#define CHROME_BROWSER_UI_WEBUI_SETTINGS_CLOUD_LOCAL_AGENT_HANDLER_H_

#include <string>

#include "base/callback_list.h"
#include "base/scoped_observation.h"
#include "base/values.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_attributes_storage_observer.h"
#include "chrome/browser/ui/webui/settings/settings_page_ui_handler.h"

namespace settings {

// Backs "Local agents" on the Labs page: the connection's status, which
// profiles agents can use and what agents did. The on/off switch is an ordinary
// pref (cloud_chrome.local_agent_enabled). A profile's switch is written only
// here, after the page's confirmation: it is not a pref, so no settings API
// reaches it. Linux and macOS.
class CloudLocalAgentHandler : public SettingsPageUIHandler,
                               public ProfileAttributesStorageObserver {
 public:
  CloudLocalAgentHandler();
  CloudLocalAgentHandler(const CloudLocalAgentHandler&) = delete;
  CloudLocalAgentHandler& operator=(const CloudLocalAgentHandler&) = delete;
  ~CloudLocalAgentHandler() override;

  // SettingsPageUIHandler:
  void RegisterMessages() override;
  void OnJavascriptAllowed() override;
  void OnJavascriptDisallowed() override;

 private:
  void HandleGetState(const base::ListValue& args);
  void HandleSetProfileAllowed(const base::ListValue& args);
  // The list of what agents did, the newest first.
  void HandleClearActivity(const base::ListValue& args);
  void FireState();
  base::DictValue BuildState();

  // ProfileAttributesStorageObserver:
  void OnProfileAdded(const base::FilePath& profile_path) override;
  void OnProfileWasRemoved(const base::FilePath& profile_path,
                           const std::u16string& profile_name) override;
  void OnProfileNameChanged(const base::FilePath& profile_path,
                            const std::u16string& old_profile_name) override;
  void OnProfileAvatarChanged(const base::FilePath& profile_path) override;
  void OnProfileSigninRequiredChanged(
      const base::FilePath& profile_path) override;
  void OnProfileLocalAgentsAllowedChanged(
      const base::FilePath& profile_path) override;

  base::CallbackListSubscription subscription_;
  base::CallbackListSubscription activity_subscription_;
  base::ScopedObservation<ProfileAttributesStorage,
                          ProfileAttributesStorageObserver>
      profiles_observation_{this};
};

}  // namespace settings

#endif  // CHROME_BROWSER_UI_WEBUI_SETTINGS_CLOUD_LOCAL_AGENT_HANDLER_H_
