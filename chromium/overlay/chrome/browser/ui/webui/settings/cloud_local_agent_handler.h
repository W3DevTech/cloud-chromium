// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_WEBUI_SETTINGS_CLOUD_LOCAL_AGENT_HANDLER_H_
#define CHROME_BROWSER_UI_WEBUI_SETTINGS_CLOUD_LOCAL_AGENT_HANDLER_H_

#include "base/callback_list.h"
#include "base/values.h"
#include "chrome/browser/ui/webui/settings/settings_page_ui_handler.h"

namespace settings {

// Backs "Local agents" on the Labs page: the connection's status and the
// choice of the profile agents use. The on/off switch is an ordinary pref
// (cloud_chrome.local_agent_enabled). The shared profile is written only here,
// after the page's confirmation. Linux and macOS.
class CloudLocalAgentHandler : public SettingsPageUIHandler {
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
  void HandleSetSharedProfile(const base::ListValue& args);
  void FireState();
  base::DictValue BuildState();

  base::CallbackListSubscription subscription_;
};

}  // namespace settings

#endif  // CHROME_BROWSER_UI_WEBUI_SETTINGS_CLOUD_LOCAL_AGENT_HANDLER_H_
