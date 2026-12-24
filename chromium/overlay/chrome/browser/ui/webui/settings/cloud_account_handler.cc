// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/webui/settings/cloud_account_handler.h"

#include <optional>
#include <utility>

#include "base/functional/bind.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_browser.h"
#include "chrome/browser/cloud_chrome/launcher/cloud_launcher_client.h"
#include "chrome/browser/cloud_chrome/sync/cloud_sync_account_source.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/views/cloud_chrome/onboarding_window.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_ui.h"
#include "content/public/common/referrer.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/window_open_disposition.h"
#include "content/public/browser/page_navigator.h"

namespace settings {

namespace {

using cloud_chrome::account::CloudAccountService;
using cloud_chrome::launcher::CloudLauncherClient;
using cloud_chrome::launcher::SandboxStatus;

// The sandbox state for the page: "none" before the launcher was asked for
// one, then "running", "waitlist" or "error".
base::DictValue SandboxState() {
  base::DictValue sandbox;
  CloudLauncherClient* client = CloudLauncherClient::Get();
  const std::optional<SandboxStatus>* status =
      client ? &client->last_status() : nullptr;
  if (!status || !status->has_value()) {
    sandbox.Set("kind", "none");
    sandbox.Set("message", std::string());
    return sandbox;
  }
  switch ((*status)->kind) {
    case SandboxStatus::Kind::kRunning:
      sandbox.Set("kind", "running");
      break;
    case SandboxStatus::Kind::kWaitlist:
      sandbox.Set("kind", "waitlist");
      break;
    case SandboxStatus::Kind::kError:
      sandbox.Set("kind", "error");
      break;
  }
  sandbox.Set("message", (*status)->message);
  return sandbox;
}

}  // namespace

CloudAccountHandler::CloudAccountHandler() = default;

CloudAccountHandler::~CloudAccountHandler() = default;

void CloudAccountHandler::RegisterMessages() {
  web_ui()->RegisterMessageCallback(
      "cloudAccountGetState",
      base::BindRepeating(&CloudAccountHandler::HandleGetState,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "cloudAccountSignIn",
      base::BindRepeating(&CloudAccountHandler::HandleSignIn,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "cloudAccountCreateProfile",
      base::BindRepeating(&CloudAccountHandler::HandleCreateProfile,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "cloudAnalyticsSetEnabled",
      base::BindRepeating(&CloudAccountHandler::HandleSetAnalyticsEnabled,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "cloudAccountDeleteProfileData",
      base::BindRepeating(&CloudAccountHandler::HandleDeleteProfileData,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "cloudAccountTurnOnProfileSync",
      base::BindRepeating(&CloudAccountHandler::HandleTurnOnProfileSync,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "cloudAccountShowWelcomeGuide",
      base::BindRepeating(&CloudAccountHandler::HandleShowWelcomeGuide,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "cloudAccountSignOut",
      base::BindRepeating(&CloudAccountHandler::HandleSignOut,
                          base::Unretained(this)));
}

void CloudAccountHandler::OnJavascriptAllowed() {
  if (CloudAccountService* service = CloudAccountService::Get()) {
    observation_.Observe(service);
  }
  if (cloud_chrome::tab_sync::CloudTabSyncService* sync =
          cloud_chrome::tab_sync::CloudTabSyncService::Get()) {
    sync_observation_.Observe(sync);
  }
  if (cloud_chrome::analytics::AnalyticsService* analytics =
          cloud_chrome::analytics::GetAnalyticsService()) {
    analytics_observation_.Observe(analytics);
  }
}

void CloudAccountHandler::OnJavascriptDisallowed() {
  observation_.Reset();
  sync_observation_.Reset();
  analytics_observation_.Reset();
  weak_factory_.InvalidateWeakPtrs();
}

void CloudAccountHandler::OnCloudAccountChanged() {
  FireState();
}

void CloudAccountHandler::OnCloudSyncChanged() {
  FireState();
}

void CloudAccountHandler::OnAnalyticsStateChanged() {
  FireState();
}

void CloudAccountHandler::HandleShowWelcomeGuide(const base::ListValue& args) {
  cloud_chrome::onboarding_window::Show(Profile::FromWebUI(web_ui()));
}

void CloudAccountHandler::HandleSetAnalyticsEnabled(
    const base::ListValue& args) {
  AllowJavascript();
  cloud_chrome::analytics::AnalyticsService* analytics =
      cloud_chrome::analytics::GetAnalyticsService();
  if (!analytics || args.size() != 1 || !args[0].is_bool()) {
    return;
  }
  // The switch is the only way to a yes besides the prompt, and turning it off
  // deletes the id at once. A launch that is not eligible refuses a yes.
  analytics->SetEnabled(args[0].GetBool());
  FireState();
}

base::DictValue CloudAccountHandler::BuildState() {
  base::DictValue state;
  CloudAccountService* service = CloudAccountService::Get();
  CloudLauncherClient* client = CloudLauncherClient::Get();
  const bool signed_in = service && service->signed_in();
  state.Set("available", !!service);
  state.Set("signedIn", signed_in);
  state.Set("email", signed_in ? service->email() : std::string());
  state.Set("displayName", signed_in ? service->display_name() : std::string());
  state.Set("linked", signed_in && service->linked());
  state.Set("linkError", signed_in ? service->link_error() : std::string());
  state.Set("signInInProgress", service && service->sign_in_in_progress());
  state.Set("message", last_message_);
  state.Set("systemId", client ? client->install_id() : std::string());
  state.Set("sandbox", SandboxState());
  // "Profiles on your account": the account's profiles this install does not
  // have yet.
  base::ListValue account_profiles;
  if (cloud_chrome::tab_sync::CloudTabSyncService* sync =
          cloud_chrome::tab_sync::CloudTabSyncService::Get()) {
    for (const cloud_chrome::tab_sync::SyncedProfile& profile :
         sync->AvailableAccountProfiles()) {
      base::DictValue entry;
      entry.Set("profileSyncId", profile.profile_sync_id);
      entry.Set("name", profile.name);
      entry.Set("avatarIndex", profile.avatar_index);
      account_profiles.Append(std::move(entry));
    }
  }
  state.Set("accountProfiles", std::move(account_profiles));
  // This profile's synced data was deleted: it does not sync until the person
  // turns sync on again.
  Profile* profile = Profile::FromWebUI(web_ui());
  state.Set("syncEnded",
            signed_in && profile &&
                cloud_chrome::tab_sync::IsProfileSyncEnded(
                    profile->GetPrefs(), service->subject_id()));
  // Usage statistics. Never the id, only whether the switch is on.
  base::DictValue analytics_state;
  cloud_chrome::analytics::AnalyticsService* analytics =
      cloud_chrome::analytics::GetAnalyticsService();
  analytics_state.Set("available", analytics && analytics->started());
  analytics_state.Set("enabled", analytics && analytics->enabled());
  analytics_state.Set("blocked", analytics && !analytics->eligible());
  analytics_state.Set("privacyUrl", cloud_chrome::analytics::PrivacyPageUrl().spec());
  state.Set("analytics", std::move(analytics_state));
  return state;
}

void CloudAccountHandler::FireState() {
  if (IsJavascriptAllowed()) {
    FireWebUIListener("cloud-account-changed", BuildState());
  }
}

void CloudAccountHandler::HandleGetState(const base::ListValue& args) {
  AllowJavascript();
  CHECK_EQ(args.size(), 1U);
  const std::string callback_id = args[0].GetString();
  CloudAccountService* service = CloudAccountService::Get();
  if (!service) {
    ResolveState(callback_id);
    return;
  }
  // The saved session is decrypted asynchronously at startup.
  service->WhenLoaded(base::BindOnce(&CloudAccountHandler::ResolveState,
                                     weak_factory_.GetWeakPtr(), callback_id));
}

void CloudAccountHandler::ResolveState(const std::string& callback_id) {
  ResolveJavascriptCallback(base::Value(callback_id), BuildState());
}

void CloudAccountHandler::HandleSignIn(const base::ListValue& args) {
  AllowJavascript();
  CloudAccountService* service = CloudAccountService::Get();
  if (!service) {
    return;
  }
  last_message_.clear();
  content::WebContents* web_contents = web_ui()->GetWebContents();
  service->SignIn(
      base::BindOnce(
          [](base::WeakPtr<content::WebContents> web_contents,
             const GURL& authorization) {
            if (web_contents) {
              web_contents->OpenURL(
                  content::OpenURLParams(
                      authorization, content::Referrer(),
                      WindowOpenDisposition::kNewForegroundTab,
                      ui::PAGE_TRANSITION_LINK, false),
                  /*navigation_handle_callback=*/{});
            }
          },
          web_contents->GetWeakPtr()),
      base::BindOnce(&CloudAccountHandler::OnSignInFinished,
                     weak_factory_.GetWeakPtr()));
  // The sign-in is now in progress (or already failed).
  FireState();
}

void CloudAccountHandler::OnSignInFinished(bool success,
                                           const std::string& message) {
  last_message_ = success ? std::string() : message;
  FireState();
}

void CloudAccountHandler::HandleCreateProfile(const base::ListValue& args) {
  AllowJavascript();
  cloud_chrome::tab_sync::CloudTabSyncService* sync =
      cloud_chrome::tab_sync::CloudTabSyncService::Get();
  if (!sync || args.size() != 1 || !args[0].is_string()) {
    return;
  }
  last_message_.clear();
  sync->CreateProfileForSyncId(
      args[0].GetString(),
      base::BindOnce(&CloudAccountHandler::OnProfileCreated,
                     weak_factory_.GetWeakPtr()));
}

void CloudAccountHandler::HandleDeleteProfileData(
    const base::ListValue& args) {
  AllowJavascript();
  CHECK_EQ(args.size(), 1U);
  const std::string callback_id = args[0].GetString();
  cloud_chrome::tab_sync::CloudTabSyncService* sync =
      cloud_chrome::tab_sync::CloudTabSyncService::Get();
  Profile* profile = Profile::FromWebUI(web_ui());
  if (!sync || !profile) {
    ResolveJavascriptCallback(base::Value(callback_id), base::Value(false));
    return;
  }
  // The profile of this settings page, not another one the browser has open.
  sync->DeleteProfileData(
      profile, base::BindOnce(&CloudAccountHandler::OnProfileDataDeleted,
                              weak_factory_.GetWeakPtr(), callback_id));
}

void CloudAccountHandler::HandleTurnOnProfileSync(const base::ListValue& args) {
  AllowJavascript();
  cloud_chrome::tab_sync::CloudTabSyncService* sync =
      cloud_chrome::tab_sync::CloudTabSyncService::Get();
  Profile* profile = Profile::FromWebUI(web_ui());
  if (sync && profile) {
    sync->TurnProfileSyncBackOn(profile);
  }
  FireState();
}

void CloudAccountHandler::OnProfileDataDeleted(const std::string& callback_id,
                                               bool success) {
  ResolveJavascriptCallback(base::Value(callback_id), base::Value(success));
  FireState();
}

void CloudAccountHandler::OnProfileCreated(bool success) {
  if (!success) {
    last_message_ = "Could not create that profile. Try again.";
  }
  FireState();
}

void CloudAccountHandler::HandleSignOut(const base::ListValue& args) {
  AllowJavascript();
  CloudAccountService* service = CloudAccountService::Get();
  if (!service) {
    return;
  }
  last_message_.clear();
  service->SignOut(base::BindOnce(&CloudAccountHandler::OnSignOutFinished,
                                  weak_factory_.GetWeakPtr()));
}

void CloudAccountHandler::OnSignOutFinished(bool success) {
  if (!success) {
    last_message_ = "Could not sign out. Check your connection and try again.";
  }
  FireState();
}

}  // namespace settings
