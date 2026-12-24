// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/webui/settings/cloud_local_agent_handler.h"

#include <string>
#include <utility>

#include "base/functional/bind.h"
#include "base/strings/utf_string_conversions.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/cloud_browsing.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_profile.h"  // nogncheck
#include "chrome/browser/cloud_chrome/local_agent/local_agent_service.h"  // nogncheck
#include "chrome/browser/profiles/profile.h"
#include "chrome/common/pref_names.h"
#include "chrome/grit/generated_resources.h"
#include "components/prefs/pref_service.h"
#include "content/public/browser/web_ui.h"
#include "ui/base/l10n/l10n_util.h"

namespace settings {

namespace {
using cloud_chrome::local_agent::LocalAgentService;
}  // namespace

CloudLocalAgentHandler::CloudLocalAgentHandler() = default;

CloudLocalAgentHandler::~CloudLocalAgentHandler() = default;

void CloudLocalAgentHandler::RegisterMessages() {
  web_ui()->RegisterMessageCallback(
      "cloudLocalAgentGetState",
      base::BindRepeating(&CloudLocalAgentHandler::HandleGetState,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "cloudLocalAgentSetSharedProfile",
      base::BindRepeating(&CloudLocalAgentHandler::HandleSetSharedProfile,
                          base::Unretained(this)));
}

void CloudLocalAgentHandler::OnJavascriptAllowed() {
  if (LocalAgentService* service = LocalAgentService::Get()) {
    subscription_ = service->RegisterOnChanged(base::BindRepeating(
        &CloudLocalAgentHandler::FireState, base::Unretained(this)));
  }
}

void CloudLocalAgentHandler::OnJavascriptDisallowed() {
  subscription_ = {};
}

void CloudLocalAgentHandler::HandleGetState(const base::ListValue& args) {
  AllowJavascript();
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  ResolveJavascriptCallback(args[0], BuildState());
}

void CloudLocalAgentHandler::HandleSetSharedProfile(
    const base::ListValue& args) {
  AllowJavascript();
  if (args.size() != 1 || !args[0].is_string()) {
    return;
  }
  const std::string& chosen = args[0].GetString();
  // Empty: each agent gets a new, empty profile.
  if (!chosen.empty() &&
      !cloud_chrome::local_agent::IsShareableProfile(chosen)) {
    return;
  }
  g_browser_process->local_state()->SetString(
      prefs::kCloudChromeLocalAgentSharedProfile, chosen);
  FireState();
}

void CloudLocalAgentHandler::FireState() {
  if (IsJavascriptAllowed()) {
    FireWebUIListener("cloud-local-agent-changed", BuildState());
  }
}

base::DictValue CloudLocalAgentHandler::BuildState() {
  base::DictValue state;
  state.Set("sharedProfile", g_browser_process->local_state()->GetString(
                                 prefs::kCloudChromeLocalAgentSharedProfile));
  base::ListValue profiles;
  for (const auto& [id, name] :
       cloud_chrome::local_agent::ListShareableProfiles()) {
    profiles.Append(base::DictValue().Set("id", id).Set("name", name));
  }
  state.Set("profiles", std::move(profiles));

  std::u16string status;
  LocalAgentService* service = LocalAgentService::Get();
  if (service && service->status() == LocalAgentService::Status::kError) {
    status = l10n_util::GetStringFUTF16(IDS_SETTINGS_LOCAL_AGENTS_FAILED,
                                        base::UTF8ToUTF16(service->error()));
  } else if (service && service->status() == LocalAgentService::Status::kOn) {
    Profile* profile = Profile::FromWebUI(web_ui());
    const size_t agents = service->connected_agents();
    if (!cloud_chrome::IsSpaceLayoutEnabled(profile)) {
      status = l10n_util::GetStringUTF16(IDS_SETTINGS_LOCAL_AGENTS_SPACES_OFF);
    } else if (agents == 0) {
      status = l10n_util::GetStringUTF16(IDS_SETTINGS_LOCAL_AGENTS_NONE);
    } else if (agents == 1) {
      status = l10n_util::GetStringUTF16(IDS_SETTINGS_LOCAL_AGENTS_ONE);
    } else {
      status = l10n_util::GetStringFUTF16Int(IDS_SETTINGS_LOCAL_AGENTS_MANY,
                                             static_cast<int>(agents));
    }
  }
  state.Set("status", status);
  return state;
}

}  // namespace settings
