// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/webui/settings/cloud_local_agent_handler.h"

#include <string>
#include <utility>

#include "base/functional/bind.h"
#include "base/i18n/number_formatting.h"
#include "base/i18n/time_formatting.h"
#include "base/strings/strcat.h"
#include "base/strings/utf_string_conversions.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/cloud_browsing.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_profile.h"  // nogncheck
#include "chrome/browser/cloud_chrome/local_agent/local_agent_service.h"  // nogncheck
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"  // nogncheck
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/common/pref_names.h"
#include "chrome/grit/generated_resources.h"
#include "components/prefs/pref_service.h"
#include "content/public/browser/web_ui.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/base/l10n/l10n_util.h"
#include "ui/base/webui/web_ui_util.h"
#include "ui/gfx/image/image.h"

namespace settings {

namespace {
using cloud_chrome::local_agent::LocalAgentService;
using cloud_chrome::local_agent::SwitchBlock;
using cloud_chrome::local_agent::SwitchProfile;

// What a row says under the profile's name.
std::u16string Note(const SwitchProfile& profile) {
  switch (profile.blocked) {
    case SwitchBlock::kLocked:
      return l10n_util::GetStringUTF16(
          IDS_SETTINGS_LOCAL_AGENTS_PROFILE_LOCKED);
    case SwitchBlock::kSupervised:
      return l10n_util::GetStringUTF16(
          IDS_SETTINGS_LOCAL_AGENTS_PROFILE_SUPERVISED);
    case SwitchBlock::kPolicy:
      return l10n_util::GetStringUTF16(
          IDS_SETTINGS_LOCAL_AGENTS_PROFILE_POLICY);
    case SwitchBlock::kNone:
      break;
  }
  if (!profile.allowed) {
    return std::u16string();
  }
  std::u16string note =
      l10n_util::GetStringUTF16(IDS_SETTINGS_LOCAL_AGENTS_PROFILE_ON);
  LocalAgentService* service = LocalAgentService::Get();
  const size_t agents = service ? service->AgentsInProfile(profile.path) : 0;
  if (agents == 1) {
    note += u" " + l10n_util::GetStringUTF16(
                       IDS_SETTINGS_LOCAL_AGENTS_PROFILE_ONE_AGENT);
  } else if (agents > 1) {
    note += u" " + l10n_util::GetStringFUTF16Int(
                       IDS_SETTINGS_LOCAL_AGENTS_PROFILE_MANY_AGENTS,
                       static_cast<int>(agents));
  }
  return note;
}

}  // namespace

CloudLocalAgentHandler::CloudLocalAgentHandler() = default;

CloudLocalAgentHandler::~CloudLocalAgentHandler() = default;

void CloudLocalAgentHandler::RegisterMessages() {
  web_ui()->RegisterMessageCallback(
      "cloudLocalAgentGetState",
      base::BindRepeating(&CloudLocalAgentHandler::HandleGetState,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "cloudLocalAgentSetProfileAllowed",
      base::BindRepeating(&CloudLocalAgentHandler::HandleSetProfileAllowed,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "cloudLocalAgentClearActivity",
      base::BindRepeating(&CloudLocalAgentHandler::HandleClearActivity,
                          base::Unretained(this)));
}

void CloudLocalAgentHandler::OnJavascriptAllowed() {
  if (LocalAgentService* service = LocalAgentService::Get()) {
    subscription_ = service->RegisterOnChanged(base::BindRepeating(
        &CloudLocalAgentHandler::FireState, base::Unretained(this)));
    activity_subscription_ = service->RegisterOnActivity(base::BindRepeating(
        &CloudLocalAgentHandler::FireState, base::Unretained(this)));
  }
  if (ProfileManager* manager = g_browser_process->profile_manager()) {
    profiles_observation_.Observe(&manager->GetProfileAttributesStorage());
  }
}

void CloudLocalAgentHandler::OnJavascriptDisallowed() {
  subscription_ = {};
  activity_subscription_ = {};
  profiles_observation_.Reset();
}

void CloudLocalAgentHandler::HandleGetState(const base::ListValue& args) {
  AllowJavascript();
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  ResolveJavascriptCallback(args[0], BuildState());
}

void CloudLocalAgentHandler::HandleSetProfileAllowed(
    const base::ListValue& args) {
  AllowJavascript();
  if (args.size() != 2 || !args[0].is_string() || !args[1].is_bool()) {
    return;
  }
  // Only the person turns a switch: not a page an agent has control of.
  if (cloud_chrome::spaces::SpaceBrowserService::IsAgentHeldContents(
          web_ui()->GetWebContents())) {
    return;
  }
  const bool allowed = args[1].GetBool();
  for (const SwitchProfile& profile :
       cloud_chrome::local_agent::ListSwitchProfiles()) {
    if (profile.path.BaseName().AsUTF8Unsafe() != args[0].GetString() ||
        (allowed && profile.blocked != SwitchBlock::kNone)) {
      continue;
    }
    if (ProfileAttributesEntry* entry =
            g_browser_process->profile_manager()
                ->GetProfileAttributesStorage()
                .GetProfileAttributesWithPath(profile.path)) {
      entry->SetLocalAgentsAllowed(allowed);
    }
  }
  FireState();
}

void CloudLocalAgentHandler::HandleClearActivity(const base::ListValue&) {
  AllowJavascript();
  if (cloud_chrome::spaces::SpaceBrowserService::IsAgentHeldContents(
          web_ui()->GetWebContents())) {
    return;
  }
  if (LocalAgentService* service = LocalAgentService::Get()) {
    service->ClearActivity();
  }
  FireState();
}

void CloudLocalAgentHandler::OnProfileAdded(const base::FilePath&) {
  FireState();
}

void CloudLocalAgentHandler::OnProfileWasRemoved(const base::FilePath&,
                                                 const std::u16string&) {
  FireState();
}

void CloudLocalAgentHandler::OnProfileNameChanged(const base::FilePath&,
                                                  const std::u16string&) {
  FireState();
}

void CloudLocalAgentHandler::OnProfileAvatarChanged(const base::FilePath&) {
  FireState();
}

void CloudLocalAgentHandler::OnProfileSigninRequiredChanged(
    const base::FilePath&) {
  FireState();
}

void CloudLocalAgentHandler::OnProfileLocalAgentsAllowedChanged(
    const base::FilePath&) {
  FireState();
}

void CloudLocalAgentHandler::FireState() {
  if (IsJavascriptAllowed()) {
    FireWebUIListener("cloud-local-agent-changed", BuildState());
  }
}

base::DictValue CloudLocalAgentHandler::BuildState() {
  base::DictValue state;
  state.Set("enabled", g_browser_process->local_state()->GetBoolean(
                           prefs::kCloudChromeLocalAgentEnabled));
  base::ListValue profiles;
  for (const SwitchProfile& profile :
       cloud_chrome::local_agent::ListSwitchProfiles()) {
    std::string avatar;
    if (ProfileAttributesEntry* entry =
            g_browser_process->profile_manager()
                ->GetProfileAttributesStorage()
                .GetProfileAttributesWithPath(profile.path)) {
      avatar = webui::GetBitmapDataUrl(
          entry->GetAvatarIcon(/*size_for_placeholder_avatar=*/40).AsBitmap());
    }
    profiles.Append(
        base::DictValue()
            .Set("id", profile.path.BaseName().AsUTF8Unsafe())
            .Set("name", profile.name)
            .Set("avatar", avatar)
            .Set("allowed",
                 profile.allowed && profile.blocked == SwitchBlock::kNone)
            .Set("blocked", profile.blocked != SwitchBlock::kNone)
            .Set("note", Note(profile))
            .Set("switchLabel",
                 l10n_util::GetStringFUTF16(
                     IDS_SETTINGS_LOCAL_AGENTS_PROFILE_SWITCH, profile.name))
            .Set("confirmTitle",
                 l10n_util::GetStringFUTF16(
                     IDS_SETTINGS_LOCAL_AGENTS_CONFIRM_TITLE, profile.name)));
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
  base::ListValue activity;
  // Not for a guest, who may see nothing of the owner's profiles.
  if (service && !Profile::FromWebUI(web_ui())->IsGuestSession()) {
    const base::Time today = base::Time::Now().LocalMidnight();
    for (auto it = service->activity().rbegin();
         it != service->activity().rend(); ++it) {
      // Each part isolated: a right-to-left name must not reorder the others.
      std::u16string where;
      for (const std::u16string* part : {&it->task, &it->profile, &it->site}) {
        if (!part->empty()) {
          base::StrAppend(&where, {where.empty() ? u"" : u" \u00b7 ", u"\u2068",
                                   *part, u"\u2069"});
        }
      }
      std::u16string what = it->what;
      if (it->count > 1) {
        base::StrAppend(&what,
                        {u" (", base::FormatNumber(it->count), u" times)"});
      }
      activity.Append(
          base::DictValue()
              .Set("time", it->time.LocalMidnight() == today
                               ? base::TimeFormatTimeOfDay(it->time)
                               : base::TimeFormatShortDateAndTime(it->time))
              .Set("what", what)
              .Set("where", where));
    }
  }
  state.Set("activity", std::move(activity));
  return state;
}

}  // namespace settings
