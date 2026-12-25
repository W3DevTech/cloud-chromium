// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/local_agent/agent_secrets.h"
#include "chrome/browser/cloud_chrome/sync/cloud_tab_sync_service.h"

#include <algorithm>
#include <map>
#include <utility>

#include "chrome/browser/cloud_chrome/analytics/analytics_recorder.h"
#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/single_thread_task_runner.h"
#include "base/values.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/launcher/cloud_launcher_client.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "chrome/browser/cloud_chrome/spaces/space_registry.h"
#include "chrome/browser/cloud_chrome/spaces/space_sidebar_controller.h"
#include "chrome/browser/cloud_chrome/sync/cloud_sync_account_source.h"
#include "chrome/browser/global_features.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_avatar_icon_util.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/profiles/profile_window.h"
#include "chrome/browser/tab_list/tab_list_interface.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/common/pref_names.h"
#include "components/prefs/pref_registry_simple.h"
#include "components/prefs/pref_service.h"
#include "components/prefs/scoped_user_pref_update.h"
#include "components/signin/public/identity_manager/account_info.h"
#include "google_apis/gaia/gaia_id.h"
#include "components/sync/base/user_selectable_type.h"
#include "components/sync/service/sync_prefs.h"
#include "components/tabs/public/tab_interface.h"
#include "content/public/browser/web_contents.h"
#include "net/base/load_flags.h"
#include "net/base/network_interfaces.h"
#include "net/http/http_request_headers.h"
#include "net/http/http_response_headers.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "services/network/public/mojom/fetch_api.mojom.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "ui/base/base_window.h"
#include "url/origin.h"

namespace cloud_chrome::tab_sync {
namespace {

// "<upload_ms>,<poll_ms>": shortens both intervals and polls without a focused
// window, so a browser test does not wait half a minute.
constexpr char kIntervalsForTestingSwitch[] =
    "cloud-chrome-tab-sync-for-testing";

// The ids of profiles that stand for an account profile on this install
// (published or created from the account), so "Profiles on your account" does
// not offer them again, also while their profile is not loaded.
constexpr char kBoundProfilesPref[] = "cloud_chrome.tab_sync.bound_profile_ids";
// Whether the server may hold a non-empty snapshot of this install's tabs. It
// survives a restart, so turning "Sync open tabs" off and restarting before the
// empty snapshot went out still takes the old tabs off the account.
constexpr char kSpacesUploadedPref[] = "cloud_chrome.tab_sync.spaces_uploaded";

constexpr size_t kMaxBodyBytes = 1024 * 1024;

constexpr net::NetworkTrafficAnnotationTag kTabSyncTrafficAnnotation =
    net::DefineNetworkTrafficAnnotation("cloudchromium_tab_sync", R"(
        semantics {
          sender: "CloudChromium tab and profile sync"
          description:
            "While the user is signed in to their CloudChromium account and "
            "has 'Sync open tabs' on, uploads the title, address and active "
            "flag of the open tabs of their local Spaces, and downloads the "
            "tabs of their other devices. Also publishes the names of their "
            "profiles and lists the account's profiles."
          trigger:
            "A change to the open tabs or profiles (at most every 30 "
            "seconds), and a poll every minute while a browser window is "
            "focused."
          data:
            "Page titles and addresses without fragments, Space and profile "
            "names, a device name and the install ID. Nothing from "
            "incognito windows, chrome:// pages or local files."
          destination: OTHER
          destination_other: "The CloudChromium service at cloudchromium.w3dev.app"
        }
        policy {
          cookies_allowed: NO
          setting:
            "Turn off 'Sync open tabs' or sign out in "
            "chrome://settings/cloudAccount."
          policy_exception_justification:
            "CloudChromium development builds have no policy for this yet."
        })");

bool IsSuccess(int status) {
  return status >= 200 && status < 300;
}

// Profiles that can be published: ordinary, named profiles; never guest,
// system, off-the-record or hidden (a local agent's own) ones.
bool IsPublishableProfile(Profile* profile) {
  if (!profile || !profile->IsRegularProfile() || profile->IsOffTheRecord() ||
      profile->IsGuestSession() || profile->IsSystemProfile()) {
    return false;
  }
  ProfileManager* manager =
      g_browser_process ? g_browser_process->profile_manager() : nullptr;
  ProfileAttributesEntry* attributes =
      manager ? manager->GetProfileAttributesStorage()
                    .GetProfileAttributesWithPath(profile->GetPath())
              : nullptr;
  return !attributes || !attributes->IsOmitted();
}

}  // namespace

CloudTabSyncService::CloudTabSyncService()
    : upload_interval_(kUploadInterval), poll_interval_(kPollInterval) {
  const base::CommandLine* command_line = base::CommandLine::ForCurrentProcess();
  if (command_line->HasSwitch(kIntervalsForTestingSwitch)) {
    const std::vector<std::string> parts = base::SplitString(
        command_line->GetSwitchValueASCII(kIntervalsForTestingSwitch), ",",
        base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY);
    int upload_ms = 0;
    int poll_ms = 0;
    if (parts.size() == 2 && base::StringToInt(parts[0], &upload_ms) &&
        base::StringToInt(parts[1], &poll_ms) && upload_ms > 0 && poll_ms > 0) {
      upload_interval_ = base::Milliseconds(upload_ms);
      poll_interval_ = base::Milliseconds(poll_ms);
      poll_without_focus_ = true;
    }
  }
  spaces_tracker_ = UploadChangeTracker(upload_interval_);
  profiles_tracker_ = UploadChangeTracker(upload_interval_);
}

CloudTabSyncService::~CloudTabSyncService() = default;

// static
CloudTabSyncService* CloudTabSyncService::Get() {
  if (!g_browser_process || !g_browser_process->GetFeatures()) {
    return nullptr;
  }
  return g_browser_process->GetFeatures()->cloud_tab_sync_service();
}

// static
void CloudTabSyncService::RegisterLocalStatePrefs(
    PrefRegistrySimple* registry) {
  registry->RegisterListPref(kBoundProfilesPref);
  RegisterSyncAccountLocalStatePrefs(registry);
  registry->RegisterBooleanPref(kSpacesUploadedPref, false);
}

// static
bool CloudTabSyncService::SpacesMayBeOnServer() {
  PrefService* local_state =
      g_browser_process ? g_browser_process->local_state() : nullptr;
  return local_state && local_state->GetBoolean(kSpacesUploadedPref);
}

// static
void CloudTabSyncService::SetSpacesMayBeOnServer(bool value) {
  if (PrefService* local_state =
          g_browser_process ? g_browser_process->local_state() : nullptr) {
    local_state->SetBoolean(kSpacesUploadedPref, value);
  }
}

// static
bool CloudTabSyncService::IsTabSyncEnabled(Profile* profile) {
  return profile && profile->GetPrefs() &&
         profile->GetPrefs()->GetBoolean(prefs::kCloudChromeTabSyncEnabled);
}

void CloudTabSyncService::Start() {
  if (account::CloudAccountService* account =
          account::CloudAccountService::Get()) {
    account_observation_.Observe(account);
    account->WhenLoaded(base::BindOnce(&CloudTabSyncService::OnCloudAccountChanged,
                                       weak_factory_.GetWeakPtr()));
  }
}

bool CloudTabSyncService::active() const {
  account::CloudAccountService* account = account::CloudAccountService::Get();
  return account && account->loaded() && account->linked() &&
         !account->sign_out_in_progress() && account->uses_launcher();
}

void CloudTabSyncService::AddObserver(Observer* observer) {
  observers_.AddObserver(observer);
}

void CloudTabSyncService::RemoveObserver(Observer* observer) {
  observers_.RemoveObserver(observer);
}

void CloudTabSyncService::Notify() {
  for (Observer& observer : observers_) {
    observer.OnCloudSyncChanged();
  }
}

void CloudTabSyncService::OnCloudAccountChanged() {
  if (!active()) {
    if (was_active_) {
      BecomeInactive();
    }
    return;
  }
  if (!was_active_) {
    was_active_ = true;
    Notify();
  }
  SyncNow();
}

void CloudTabSyncService::BecomeInactive() {
  was_active_ = false;
  ++generation_;
  tick_timer_.Stop();
  install_token_.clear();
  credentials_in_flight_ = false;
  spaces_up_loader_.reset();
  profiles_up_loader_.reset();
  devices_loader_.reset();
  profiles_down_loader_.reset();
  profile_delete_loader_.reset();
  if (profile_delete_callback_) {
    // The answer is dropped (generation_ moved on); the caller is told.
    std::move(profile_delete_callback_).Run(false);
  }
  spaces_in_flight_ = false;
  profiles_in_flight_ = false;
  spaces_tracker_.Reset();
  profiles_tracker_.Reset();
  last_poll_ = base::TimeTicks();
  devices_.clear();
  account_profiles_.clear();
  Notify();
}

void CloudTabSyncService::SyncNow() {
  if (!active()) {
    return;
  }
  OnTick();
}

bool CloudTabSyncService::EnsureCredentials() {
  if (!install_token_.empty()) {
    return true;
  }
  launcher::CloudLauncherClient* client = launcher::CloudLauncherClient::Get();
  if (credentials_in_flight_ || !client) {
    return false;
  }
  credentials_in_flight_ = true;
  // On a fresh task: this can run inside the account service's OSCrypt
  // callback, and the launcher client asks OSCrypt for its own instance.
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&CloudTabSyncService::FetchCredentials,
                     weak_factory_.GetWeakPtr(), generation_));
  return false;
}

void CloudTabSyncService::FetchCredentials(uint64_t generation) {
  launcher::CloudLauncherClient* client = launcher::CloudLauncherClient::Get();
  if (generation != generation_ || !client) {
    if (generation == generation_) {
      credentials_in_flight_ = false;
    }
    return;
  }
  client->EnsureRegistered(base::BindOnce(&CloudTabSyncService::OnCredentials,
                                          weak_factory_.GetWeakPtr(),
                                          generation_));
}

void CloudTabSyncService::OnCredentials(
    uint64_t generation,
    std::optional<launcher::InstallCredentials> credentials) {
  if (generation != generation_) {
    return;  // Went inactive meanwhile; BecomeInactive() reset the flag.
  }
  credentials_in_flight_ = false;
  if (credentials && !credentials->install_token.empty() && active()) {
    install_token_ = credentials->install_token;
    OnTick();
  }
}

void CloudTabSyncService::OnTick() {
  if (!active()) {
    return;
  }
  if (!EnsureCredentials()) {
    ScheduleTick();  // Try again if the token could not be had.
    return;
  }
  MaybeUploadSpaces();
  MaybeUploadProfiles();
  MaybePoll();
  ScheduleTick();
}

void CloudTabSyncService::ScheduleTick() {
  tick_timer_.Start(FROM_HERE, upload_interval_,
                    base::BindOnce(&CloudTabSyncService::OnTick,
                                   weak_factory_.GetWeakPtr()));
}

std::string CloudTabSyncService::DeviceName() const {
  return CleanDeviceName(net::GetHostName());
}

// --- Local state to send ---

std::vector<LocalSpace> CloudTabSyncService::CollectLocalSpaces(
    bool* any_enabled) const {
  *any_enabled = false;
  std::vector<LocalSpace> result;
  if (!g_browser_process || !g_browser_process->GetFeatures()) {
    return result;
  }
  spaces::SpaceBrowserService* service =
      g_browser_process->GetFeatures()->space_browser_service();
  if (!service) {
    return result;
  }
  spaces::SpaceRegistry* registry = service->registry();
  std::map<std::string, std::string> names;
  for (const spaces::SpaceSidebarController::SpaceEntry& entry :
       service->CreateSidebarController()->GetSnapshot()) {
    names[entry.space_id] = entry.display_name;
  }
  for (const std::string& space_id : registry->GetSpaceIds()) {
    Profile* profile = registry->GetProfile(space_id);
    // Incognito windows belong to an off-the-record profile, never to the
    // Space's own; a Space itself is never off the record.
    if (!profile || !IsPublishableProfile(profile) ||
        !IsTabSyncEnabled(profile)) {
      continue;
    }
    // An agent's Space that the person has not seen is not theirs to publish.
    if (service->IsAgentOnly(registry->GetBrowserWindow(space_id))) {
      continue;
    }
    *any_enabled = true;
    LocalSpace space;
    space.space_id = space_id;
    const auto name = names.find(space_id);
    space.name = name == names.end() ? std::string() : name->second;
    const spaces::SpaceRegistry::Binding* binding = registry->Find(space_id);
    std::vector<BrowserWindowInterface*> windows;
    if (binding) {
      if (binding->browser_window) {
        windows.push_back(binding->browser_window);
      }
      for (const auto& child : binding->child_windows) {
        windows.push_back(child.first);
      }
    }
    for (BrowserWindowInterface* window : windows) {
      TabListInterface* tab_list = TabListInterface::From(window);
      if (!tab_list || window->GetProfile() != profile ||
          service->IsAgentOnly(window)) {
        continue;
      }
      for (tabs::TabInterface* tab : tab_list->GetAllTabs()) {
        content::WebContents* contents = tab->GetContents();
        if (!contents ||
            Profile::FromBrowserContext(contents->GetBrowserContext()) !=
                profile ||
            // An address or title of an agent's tab with a password in it.
            local_agent::SecretHideList::Get().KeptOutOfRecords(
                contents, tab->GetURL(), tab->GetTitle())) {
          continue;
        }
        space.tabs.push_back(LocalTab{.title = base::UTF16ToUTF8(tab->GetTitle()),
                                      .url = tab->GetURL(),
                                      .active = tab->IsActivated()});
      }
    }
    result.push_back(std::move(space));
  }
  return result;
}

std::string CloudTabSyncService::subject_id() const {
  account::CloudAccountService* account = account::CloudAccountService::Get();
  return account ? account->subject_id() : std::string();
}

std::vector<SyncedProfile> CloudTabSyncService::CollectProfiles(
    bool* any_enabled) {
  *any_enabled = false;
  std::vector<SyncedProfile> result;
  ProfileManager* manager =
      g_browser_process ? g_browser_process->profile_manager() : nullptr;
  if (!manager) {
    return result;
  }
  ProfileAttributesStorage& storage = manager->GetProfileAttributesStorage();
  for (Profile* profile : manager->GetLoadedProfiles()) {
    if (!IsPublishableProfile(profile) || !profile->GetPrefs()) {
      continue;
    }
    PrefService* prefs = profile->GetPrefs();
    if (IsProfileSyncEnded(prefs, subject_id())) {
      continue;  // Its data was deleted; nothing of it is published again.
    }
    const bool enabled =
        prefs->GetBoolean(prefs::kCloudChromeProfileSyncEnabled);
    // The ID is the current account's: made once per account, and the one a
    // profile created from the account was given before its sync engine started.
    const std::string id = ResolveProfileSyncId(
        prefs, g_browser_process->local_state(), profile->GetPath(),
        subject_id(), /*create=*/enabled);
    if (!IsValidProfileSyncId(id)) {
      continue;  // Not enabled, and never published: nothing to hide.
    }
    if (enabled) {
      RememberBoundProfile(id);
      *any_enabled = true;
    }
    SyncedProfile entry;
    entry.profile_sync_id = id;
    // Turning the toggle off hides the profile; it never deletes it. Deleting
    // is a tombstone on the server that ends the profile's sync data for every
    // install of the account.
    entry.hidden = !enabled;
    if (ProfileAttributesEntry* attributes =
            storage.GetProfileAttributesWithPath(profile->GetPath())) {
      entry.name = base::UTF16ToUTF8(attributes->GetLocalProfileName());
      entry.avatar_index = static_cast<int>(attributes->GetAvatarIconIndex());
    }
    result.push_back(std::move(entry));
  }
  return CleanProfiles(std::move(result));
}

// --- Upload ---

void CloudTabSyncService::MaybeUploadSpaces() {
  launcher::CloudLauncherClient* client =
      launcher::CloudLauncherClient::Get();
  if (!active() || !client || spaces_in_flight_) {
    return;
  }
  const std::string install_id = client->install_id();
  if (install_id.empty()) {
    return;
  }
  bool any_enabled = false;
  const std::vector<LocalSpace> locals = CollectLocalSpaces(&any_enabled);
  // Nothing is sent while no Space has "Sync open tabs" on, unless something was
  // sent before: then one empty snapshot takes the old tabs off the account.
  if (!any_enabled && !spaces_tracker_.has_uploaded() &&
      !SpacesMayBeOnServer()) {
    return;
  }
  const std::string device_name = DeviceName();
  const std::vector<SyncedSpace> spaces =
      BuildSyncedSpaces(locals, install_id, device_name);
  std::string fingerprint = SpacesFingerprint(spaces);
  const base::TimeTicks now = base::TimeTicks::Now();
  if (!spaces_tracker_.ShouldUpload(fingerprint, now)) {
    return;
  }
  spaces_tracker_.OnAttempt(now);
  spaces_in_flight_ = true;
  const bool uploads_something = !spaces.empty();
  Send("PUT", "/api/sync/spaces/",
       BuildSpacesUploadBody(install_id, device_name, spaces),
       &spaces_up_loader_,
       base::BindOnce(&CloudTabSyncService::OnSpacesUploaded,
                      weak_factory_.GetWeakPtr(), std::move(fingerprint),
                      uploads_something));
}

void CloudTabSyncService::OnSpacesUploaded(std::string fingerprint,
                                           bool uploaded_something,
                                           std::optional<std::string> body,
                                           int status) {
  spaces_in_flight_ = false;
  if (IsSuccess(status)) {
    spaces_tracker_.OnUploaded(fingerprint);
    SetSpacesMayBeOnServer(uploaded_something);
  }
}

void CloudTabSyncService::MaybeUploadProfiles() {
  if (!active() || profiles_in_flight_) {
    return;
  }
  bool any_enabled = false;
  const std::vector<SyncedProfile> profiles = CollectProfiles(&any_enabled);
  if (profiles.empty() && !profiles_tracker_.has_uploaded()) {
    return;
  }
  std::string fingerprint = ProfilesFingerprint(profiles);
  const base::TimeTicks now = base::TimeTicks::Now();
  if (!profiles_tracker_.ShouldUpload(fingerprint, now)) {
    return;
  }
  profiles_tracker_.OnAttempt(now);
  profiles_in_flight_ = true;
  Send("PUT", "/api/sync/profiles/", BuildProfilesUploadBody(profiles),
       &profiles_up_loader_,
       base::BindOnce(&CloudTabSyncService::OnProfilesUploaded,
                      weak_factory_.GetWeakPtr(), std::move(fingerprint)));
}

void CloudTabSyncService::OnProfilesUploaded(std::string fingerprint,
                                             std::optional<std::string> body,
                                             int status) {
  profiles_in_flight_ = false;
  if (status == 409) {
    // PROFILE_ID_TAKEN refuses the whole request, so none of this install's
    // profiles would be published. Read the account's list to find the ones
    // that are not its own, and give them new IDs.
    profile_id_conflict_ = true;
    last_poll_ = base::TimeTicks();
    return;
  }
  if (!IsSuccess(status)) {
    return;
  }
  profiles_tracker_.OnUploaded(fingerprint);
  // The reply is the account's list after the change.
  OnProfilesPolled(std::move(body), status);
}

// --- Poll ---

bool CloudTabSyncService::IsAnyWindowFocused() const {
  if (poll_without_focus_) {
    return true;
  }
  if (!g_browser_process || !g_browser_process->GetFeatures() ||
      !g_browser_process->GetFeatures()->space_browser_service()) {
    return false;
  }
  spaces::SpaceRegistry* registry =
      g_browser_process->GetFeatures()->space_browser_service()->registry();
  for (const std::string& space_id : registry->GetSpaceIds()) {
    const spaces::SpaceRegistry::Binding* binding = registry->Find(space_id);
    if (!binding) {
      continue;
    }
    auto is_active = [](BrowserWindowInterface* window) {
      return window && window->GetWindow() && window->GetWindow()->IsActive();
    };
    if (is_active(binding->browser_window)) {
      return true;
    }
    for (const auto& child : binding->child_windows) {
      if (is_active(child.first)) {
        return true;
      }
    }
  }
  return false;
}

void CloudTabSyncService::MaybePoll() {
  launcher::CloudLauncherClient* client =
      launcher::CloudLauncherClient::Get();
  if (!active() || !client || client->install_id().empty() ||
      devices_loader_ || profiles_down_loader_) {
    return;
  }
  const base::TimeTicks now = base::TimeTicks::Now();
  if (!last_poll_.is_null() && now - last_poll_ < poll_interval_) {
    return;
  }
  if (!IsAnyWindowFocused()) {
    return;
  }
  last_poll_ = now;
  Send("GET", "/api/sync/spaces/?installId=" + client->install_id(),
       std::string(), &devices_loader_,
       base::BindOnce(&CloudTabSyncService::OnDevicesPolled,
                      weak_factory_.GetWeakPtr()));
  Send("GET", "/api/sync/profiles/", std::string(), &profiles_down_loader_,
       base::BindOnce(&CloudTabSyncService::OnProfilesPolled,
                      weak_factory_.GetWeakPtr()));
}

void CloudTabSyncService::OnDevicesPolled(std::optional<std::string> body,
                                          int status) {
  if (!IsSuccess(status) || !body) {
    return;
  }
  std::optional<std::vector<DeviceSnapshot>> devices =
      ParseDevicesResponse(*body);
  if (!devices || *devices == devices_) {
    return;
  }
  devices_ = std::move(*devices);
  Notify();
}

void CloudTabSyncService::OnProfilesPolled(std::optional<std::string> body,
                                           int status) {
  if (!IsSuccess(status) || !body) {
    return;
  }
  std::optional<std::vector<SyncedProfile>> profiles =
      ParseProfilesResponse(*body);
  if (!profiles) {
    return;
  }
  if (profile_id_conflict_) {
    profile_id_conflict_ = false;
    ReplaceTakenProfileIds(*profiles);
  }
  EndSyncOfDeletedProfiles(*profiles);
  // Deleted and hidden profiles are not offered.
  std::erase_if(*profiles, [](const SyncedProfile& profile) {
    return profile.deleted || profile.hidden;
  });
  if (*profiles == account_profiles_) {
    return;
  }
  account_profiles_ = std::move(*profiles);
  Notify();
}

// --- Profiles on the account ---

void CloudTabSyncService::DeleteProfileData(
    Profile* profile,
    base::OnceCallback<void(bool)> callback) {
  if (!profile || !profile->GetPrefs() || !active() || install_token_.empty() ||
      profile_delete_callback_ || g_browser_process == nullptr) {
    std::move(callback).Run(false);
    return;
  }
  const std::string id = ResolveProfileSyncId(
      profile->GetPrefs(), g_browser_process->local_state(), profile->GetPath(),
      subject_id(), /*create=*/false);
  const std::string path = BuildProfileDeletePath(id);
  if (path.empty()) {
    // The profile never synced under this account: nothing is stored.
    EndProfileSync(profile);
    Notify();
    std::move(callback).Run(true);
    return;
  }
  profile_delete_callback_ = std::move(callback);
  Send("DELETE", path, std::string(), &profile_delete_loader_,
       base::BindOnce(&CloudTabSyncService::OnProfileDataDeleted,
                      weak_factory_.GetWeakPtr(), profile->GetWeakPtr()));
}

void CloudTabSyncService::OnProfileDataDeleted(
    base::WeakPtr<Profile> profile,
    std::optional<std::string> body,
    int status) {
  base::OnceCallback<void(bool)> callback = std::move(profile_delete_callback_);
  if (!IsProfileDeleteSuccess(status)) {
    if (callback) {
      std::move(callback).Run(false);
    }
    return;
  }
  if (profile) {
    EndProfileSync(profile.get());
  }
  // Publish the remaining profiles again and look at the account's list soon.
  profiles_tracker_ = UploadChangeTracker();
  last_poll_ = base::TimeTicks();
  Notify();
  if (callback) {
    std::move(callback).Run(true);
  }
}

void CloudTabSyncService::EndProfileSync(Profile* profile) {
  PrefService* prefs = profile->GetPrefs();
  const std::string subject = subject_id();
  prefs->SetBoolean(prefs::kCloudChromeProfileSyncEnabled, false);
  prefs->SetBoolean(prefs::kCloudChromeTabSyncEnabled, false);
  if (subject.empty()) {
    return;
  }
  // The choices of data types go back to what a new sign-in starts with, so
  // turning sync on again later starts from nothing, not from what was synced.
  syncer::SyncPrefs sync_prefs(prefs);
  const GaiaId gaia(subject);
  sync_prefs.SetKeepEverythingSyncedForAccount(false, gaia);
  for (syncer::UserSelectableType type : syncer::UserSelectableTypeSet::All()) {
    sync_prefs.ResetSelectedTypeForAccount(type, gaia);
  }
  // The old ID names data that is gone; turning sync on again makes a new one.
  ForgetProfileSyncId(prefs, subject);
  // And the profile's sync engine stops now and stays stopped: it was started
  // for the old ID and would keep sending to it until the browser restarts.
  SetProfileSyncEnded(prefs, subject);
}

void CloudTabSyncService::TurnProfileSyncBackOn(Profile* profile) {
  if (!profile || !profile->GetPrefs()) {
    return;
  }
  PrefService* prefs = profile->GetPrefs();
  ClearProfileSyncEnded(prefs);
  // Back to the defaults of a profile that was just signed in: listed on the
  // other devices, and its open tabs synced.
  prefs->SetBoolean(prefs::kCloudChromeProfileSyncEnabled, true);
  prefs->SetBoolean(prefs::kCloudChromeTabSyncEnabled, true);
  profiles_tracker_ = UploadChangeTracker();
  Notify();
}

void CloudTabSyncService::EndSyncOfDeletedProfiles(
    const std::vector<SyncedProfile>& account_list) {
  const std::vector<std::string> deleted = DeletedProfileIds(account_list);
  ProfileManager* manager =
      g_browser_process ? g_browser_process->profile_manager() : nullptr;
  const std::string subject = subject_id();
  if (deleted.empty() || !manager || subject.empty()) {
    return;
  }
  bool ended = false;
  for (Profile* profile : manager->GetLoadedProfiles()) {
    if (!IsPublishableProfile(profile) || !profile->GetPrefs()) {
      continue;
    }
    const std::string id = ResolveProfileSyncId(
        profile->GetPrefs(), g_browser_process->local_state(), profile->GetPath(),
        subject, /*create=*/false);
    if (IsValidProfileSyncId(id) && std::ranges::contains(deleted, id)) {
      EndProfileSync(profile);
      ended = true;
    }
  }
  if (ended) {
    profiles_tracker_ = UploadChangeTracker();
    Notify();
  }
}

void CloudTabSyncService::ReplaceTakenProfileIds(
    const std::vector<SyncedProfile>& account_list) {
  ProfileManager* manager =
      g_browser_process ? g_browser_process->profile_manager() : nullptr;
  const std::string subject = subject_id();
  if (!manager || subject.empty()) {
    return;
  }
  bool replaced = false;
  for (Profile* profile : manager->GetLoadedProfiles()) {
    if (!IsPublishableProfile(profile) || !profile->GetPrefs()) {
      continue;
    }
    PrefService* prefs = profile->GetPrefs();
    const std::string id = ResolveProfileSyncId(
        prefs, g_browser_process->local_state(), profile->GetPath(), subject,
        /*create=*/false);
    if (!IsValidProfileSyncId(id)) {
      continue;
    }
    // An ID the account does not list was refused: another account owns it.
    const bool ours = std::any_of(
        account_list.begin(), account_list.end(),
        [&](const SyncedProfile& listed) { return listed.profile_sync_id == id; });
    if (!ours) {
      RememberBoundProfile(RotateProfileSyncId(prefs, subject));
      replaced = true;
    }
  }
  if (replaced) {
    // Publish again with the new IDs.
    profiles_tracker_ = UploadChangeTracker();
  }
}

void CloudTabSyncService::RememberBoundProfile(
    const std::string& profile_sync_id) {
  PrefService* local_state =
      g_browser_process ? g_browser_process->local_state() : nullptr;
  if (!local_state) {
    return;
  }
  const base::ListValue& known = local_state->GetList(kBoundProfilesPref);
  for (const base::Value& value : known) {
    if (value.is_string() && value.GetString() == profile_sync_id) {
      return;
    }
  }
  ScopedListPrefUpdate update(local_state, kBoundProfilesPref);
  update->Append(profile_sync_id);
}

bool CloudTabSyncService::IsBoundLocally(
    const std::string& profile_sync_id) const {
  PrefService* local_state =
      g_browser_process ? g_browser_process->local_state() : nullptr;
  if (local_state) {
    for (const base::Value& value : local_state->GetList(kBoundProfilesPref)) {
      if (value.is_string() && value.GetString() == profile_sync_id) {
        return true;
      }
    }
  }
  ProfileManager* manager =
      g_browser_process ? g_browser_process->profile_manager() : nullptr;
  if (manager) {
    for (Profile* profile : manager->GetLoadedProfiles()) {
      if (profile->GetPrefs() &&
          profile->GetPrefs()->GetString(prefs::kCloudChromeProfileSyncId) ==
              profile_sync_id) {
        return true;
      }
    }
  }
  return false;
}

std::vector<SyncedProfile> CloudTabSyncService::AvailableAccountProfiles()
    const {
  std::vector<SyncedProfile> result;
  if (!active()) {
    return result;
  }
  for (const SyncedProfile& profile : account_profiles_) {
    if (!profile.deleted && !profile.hidden &&
        !IsBoundLocally(profile.profile_sync_id)) {
      result.push_back(profile);
    }
  }
  return result;
}

void CloudTabSyncService::CreateProfileForSyncId(
    const std::string& profile_sync_id,
    base::OnceCallback<void(bool)> callback) {
  const std::vector<SyncedProfile> available = AvailableAccountProfiles();
  const auto it = std::find_if(
      available.begin(), available.end(), [&](const SyncedProfile& profile) {
        return profile.profile_sync_id == profile_sync_id;
      });
  if (it == available.end()) {
    std::move(callback).Run(false);
    return;
  }
  // Claim the ID before the profile exists, so a second click cannot create a
  // second profile for it.
  RememberBoundProfile(profile_sync_id);
  // The new profile's sync engine starts as soon as its services exist, before
  // the callback below runs, and an engine without an ID makes a random one
  // and syncs to it. So the ID is recorded for the directory the profile is
  // about to get, and the sync account source takes it from there.
  const std::string subject = subject_id();
  ProfileManager* manager =
      g_browser_process ? g_browser_process->profile_manager() : nullptr;
  base::FilePath expected_path;
  if (manager && !subject.empty()) {
    expected_path = manager->GetNextExpectedProfileDirectoryPath();
    BindPendingProfileSyncId(g_browser_process->local_state(), expected_path,
                             subject, profile_sync_id);
  }
  ProfileManager::CreateMultiProfileAsync(
      base::UTF8ToUTF16(it->name),
      // The server's number is not trusted: an index with no icon crashes
      // later lookups, so only a real one is passed on.
      profiles::GetSanitizedAvatarIndex(it->avatar_index),
      /*is_hidden=*/false,
      base::BindOnce(
          [](base::WeakPtr<CloudTabSyncService> service,
             std::string profile_sync_id, std::string subject,
             base::FilePath expected_path, base::OnceCallback<void(bool)> done,
             Profile* profile) {
            if (!expected_path.empty()) {
              ForgetPendingProfileSyncId(g_browser_process->local_state(),
                                         expected_path);
            }
            if (!profile || !profile->GetPrefs()) {
              std::move(done).Run(false);
              return;
            }
            // Normally already bound by the sync account source; this covers a
            // profile that was not created in the expected directory.
            if (!subject.empty()) {
              BindProfileSyncId(profile->GetPrefs(), subject, profile_sync_id);
            } else {
              profile->GetPrefs()->SetString(prefs::kCloudChromeProfileSyncId,
                                             profile_sync_id);
            }
            profile->GetPrefs()->SetBoolean(
                prefs::kCloudChromeProfileSyncEnabled, true);
            profiles::SwitchToProfile(profile->GetPath(),
                                      /*always_create=*/false);
            std::move(done).Run(true);
            if (service) {
              service->Notify();
            }
          },
          weak_factory_.GetWeakPtr(), profile_sync_id, subject,
          std::move(expected_path), std::move(callback)));
}

// --- HTTP ---

void CloudTabSyncService::Send(
    const std::string& method,
    const std::string& path,
    std::string body,
    std::unique_ptr<network::SimpleURLLoader>* slot,
    ResponseCallback callback) {
  account::CloudAccountService* account = account::CloudAccountService::Get();
  if (!account || !active() || install_token_.empty()) {
    return;
  }
  const GURL origin = account->product_origin();
  auto request = std::make_unique<network::ResourceRequest>();
  request->url = origin.Resolve(path);
  request->method = method;
  request->credentials_mode = network::mojom::CredentialsMode::kOmit;
  request->redirect_mode = network::mojom::RedirectMode::kError;
  request->load_flags = net::LOAD_DISABLE_CACHE;
  if (method != "GET") {
    // The launcher checks Origin on writes; this request speaks for its site.
    request->headers.SetHeader(net::HttpRequestHeaders::kOrigin,
                               url::Origin::Create(origin).Serialize());
  }
  request->headers.SetHeader(net::HttpRequestHeaders::kAuthorization,
                             "Bearer " + install_token_);
  *slot = network::SimpleURLLoader::Create(std::move(request),
                                           kTabSyncTrafficAnnotation);
  if (method != "GET") {
    (*slot)->AttachStringForUpload(std::move(body), "application/json");
  }
  (*slot)->SetAllowHttpErrorResults(true);
  (*slot)->SetTimeoutDuration(base::Seconds(30));
  (*slot)->DownloadToString(
      g_browser_process->shared_url_loader_factory().get(),
      base::BindOnce(&CloudTabSyncService::OnResponse,
                     weak_factory_.GetWeakPtr(), generation_, slot,
                     std::move(callback)),
      kMaxBodyBytes);
}

void CloudTabSyncService::OnResponse(
    uint64_t generation,
    std::unique_ptr<network::SimpleURLLoader>* slot,
    ResponseCallback callback,
    std::optional<std::string> body) {
  if (generation != generation_) {
    return;  // Signed out or unlinked while in flight.
  }
  int status = -1;
  if (*slot && (*slot)->ResponseInfo() && (*slot)->ResponseInfo()->headers) {
    status = (*slot)->ResponseInfo()->headers->response_code();
  }
  slot->reset();
  if (!IsSuccess(status) && status != 409) {
    // Usage statistics, if the person agreed: a request to the sync service
    // failed (409 is an expected answer that is handled).
    analytics::RecordError(analytics::ErrorCode::kSyncFailed);
  }
  std::move(callback).Run(std::move(body), status);
}

}  // namespace cloud_chrome::tab_sync
