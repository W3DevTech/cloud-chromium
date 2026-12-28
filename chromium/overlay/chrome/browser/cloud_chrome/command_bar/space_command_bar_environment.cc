// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/space_command_bar_environment.h"

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/feature_list.h"
#include "base/hash/sha1.h"
#include "base/strings/string_number_conversions.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/utf_string_conversions.h"
#include "base/time/time.h"
#include "chrome/browser/cloud_chrome/cloud_browsing.h"
#include "chrome/browser/cloud_chrome/command_bar/autocomplete_suggestion_source.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_environment.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_features.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_suggestions.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"
#include "chrome/browser/cloud_chrome/spaces/space_registry.h"
#include "chrome/browser/cloud_chrome/spaces/space_sidebar_controller.h"
#include "chrome/browser/cloud_chrome/sync/cloud_tab_sync_service.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/tab_list/tab_list_interface.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "components/tabs/public/tab_interface.h"
#include "ui/base/base_window.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/window_open_disposition.h"
#include "url/gurl.h"

namespace cloud_chrome::command_bar {

namespace {

// A tab URL shown in a row must not carry embedded credentials.
std::string DisplayUrl(const GURL& url) {
  if (!url.has_username() && !url.has_password()) {
    return url.spec();
  }
  GURL::Replacements replacements;
  replacements.ClearUsername();
  replacements.ClearPassword();
  return url.ReplaceComponents(replacements).spec();
}

class SpaceCommandBarEnvironment : public CommandBarEnvironment {
 public:
  SpaceCommandBarEnvironment(spaces::SpaceBrowserService* service,
                             BrowserWindowInterface* window)
      : service_(service->GetWeakPtr()),
        window_(window),
        window_weak_(window->GetWeakPtr()),
        sidebar_(service->CreateSidebarController()) {}

  // CommandBarEnvironment:
  std::optional<std::string> GetCurrentSpaceId() const override {
    if (!service_) {
      return std::nullopt;
    }
    return service_->registry()->GetSpaceForBrowserWindow(window_);
  }

  CommandBarLeaseFacts GetLeaseFacts() const override {
    const std::optional<std::string> space_id = GetCurrentSpaceId();
    if (!space_id) {
      CommandBarLeaseFacts facts;
      facts.now = base::Time::Now();
      return facts;
    }
    return FactsForSpace(*space_id);
  }

  CommandBarLeaseFacts GetLeaseFactsForSpace(
      std::string_view space_id) const override {
    // Registered means the Space service still knows the Space; the binding
    // and lease are read from the same registries as the current window's.
    if (!HasSpace(space_id)) {
      CommandBarLeaseFacts facts;
      facts.now = base::Time::Now();
      return facts;
    }
    return FactsForSpace(std::string(space_id));
  }

  std::vector<OpenTab> ListOpenTabs() const override {
    std::vector<OpenTab> result;
    for (BrowserWindowInterface* window : GetCurrentSpaceWindows()) {
      TabListInterface* tab_list = TabListInterface::From(window);
      if (!tab_list) {
        continue;
      }
      for (tabs::TabInterface* tab : tab_list->GetAllTabs()) {
        if (!IsTabInCurrentSpaceProfile(tab)) {
          continue;
        }
        OpenTab entry;
        entry.tab_id = tab->GetHandle().raw_value();
        entry.title = base::UTF16ToUTF8(tab->GetTitle());
        entry.url = DisplayUrl(tab->GetURL());
        entry.last_active = tab->GetLastActiveTime();
        entry.active = tab->IsActivated();
        entry.pinned = tab->IsPinned();
        entry.reusable = tab->GetURL().SchemeIsHTTPOrHTTPS() &&
                         entry.url == tab->GetURL().spec();
        result.push_back(std::move(entry));
      }
    }
    return result;
  }

  bool HasTab(int32_t tab_id) const override {
    return FindTab(tab_id).tab != nullptr;
  }

  bool ActivateTab(int32_t tab_id) override {
    return ActivateFoundTab(FindTab(tab_id));
  }

  bool CanListAllSpaces() const override {
    // Same boundary as the bar itself: a registered Space window of a
    // non-off-the-record profile. (Off-the-record windows never get a bar.)
    Profile* profile = GetCurrentSpaceProfile();
    return profile && !profile->IsOffTheRecord();
  }

  std::vector<OtherSpaceTab> ListOtherSpaceTabs() const override {
    std::vector<OtherSpaceTab> result;
    const std::optional<std::string> current = GetCurrentSpaceId();
    if (!current || !CanListAllSpaces()) {
      return result;
    }
    // One Space at a time, each read from that Space's own windows and
    // filtered to that Space's own profile. Only titles and URLs of open tabs
    // are copied out; no history, no WebContents, no favicons.
    for (const spaces::SpaceSidebarController::SpaceEntry& entry :
         sidebar_->GetSnapshot()) {
      if (entry.space_id == *current) {
        continue;
      }
      for (BrowserWindowInterface* window : GetSpaceWindows(entry.space_id)) {
        TabListInterface* tab_list = TabListInterface::From(window);
        if (!tab_list) {
          continue;
        }
        for (tabs::TabInterface* tab : tab_list->GetAllTabs()) {
          if (!IsTabInSpaceProfile(entry.space_id, tab)) {
            continue;
          }
          OtherSpaceTab other;
          other.space_id = entry.space_id;
          other.space_name = entry.display_name;
          other.tab_id = tab->GetHandle().raw_value();
          other.title = base::UTF16ToUTF8(tab->GetTitle());
          other.url = DisplayUrl(tab->GetURL());
          other.last_active = tab->GetLastActiveTime();
          other.same_profile = tab->GetProfile() == GetCurrentSpaceProfile();
          other.reusable = other.same_profile &&
                           tab->GetURL().SchemeIsHTTPOrHTTPS() &&
                           other.url == tab->GetURL().spec();
          result.push_back(std::move(other));
        }
      }
    }
    return result;
  }

  bool HasOtherSpaceTab(std::string_view space_id,
                        int32_t tab_id) const override {
    const std::optional<std::string> current = GetCurrentSpaceId();
    if (!current || *current == space_id) {
      return false;
    }
    return FindTabInSpace(space_id, tab_id).tab != nullptr;
  }

  bool ActivateOtherSpaceTab(std::string_view space_id,
                             int32_t tab_id) override {
    const std::optional<std::string> current = GetCurrentSpaceId();
    if (!service_ || !current || *current == space_id ||
        !FindTabInSpace(space_id, tab_id).tab) {
      return false;
    }
    // D6: one profile window per Space. Explicit selection presents the
    // Space's window exactly as the sidebar does (the Space has a window, or
    // it would not have listed this tab, so this does not create one).
    service_->ActivateSpace(space_id);
    // Re-resolve after the call: the tab is looked up again in the Space's
    // OWN windows and profile, then only activated in place. No WebContents is
    // moved, reparented or inserted into any other window or profile.
    return ActivateFoundTab(FindTabInSpace(space_id, tab_id));
  }

  std::vector<SpaceInfo> ListSpaces() const override {
    std::vector<SpaceInfo> result;
    // Presentation data only: id and display name. Lease state and tabs of
    // other Spaces are deliberately not copied out of the snapshot.
    for (const spaces::SpaceSidebarController::SpaceEntry& entry :
         sidebar_->GetSnapshot()) {
      result.push_back(SpaceInfo{.space_id = entry.space_id,
                                 .display_name = entry.display_name});
    }
    return result;
  }

  bool HasSpace(std::string_view space_id) const override {
    return service_ && service_->registry()->Find(space_id) != nullptr;
  }

  bool ActivateSpace(std::string_view space_id) override {
    // Checked here because ActivateSpace itself returns nothing: a removed
    // Space or a missing service is the failure the bar can still report.
    if (!HasSpace(space_id)) {
      return false;
    }
    service_->ActivateSpace(space_id);
    return true;
  }

  // Same predicate as IDC_CREATE_LOCAL_SPACE. Off-the-record windows never get
  // a service (see MaybeCreateCommandBarService), so only the Space service
  // needs checking here.
  bool CanCreateLocalSpace() const override { return !!service_; }

  void CreateLocalSpace() override {
    if (CanCreateLocalSpace()) {
      service_->CreateLocalSpace();
    }
  }

  std::unique_ptr<CommandBarSuggestionSource> CreateSuggestionSource() override {
    // Bound to the Space's own profile, never another Space's.
    Profile* profile = GetCurrentSpaceProfile();
    if (!profile || profile->IsOffTheRecord()) {
      return nullptr;
    }
    return std::make_unique<AutocompleteSuggestionSource>(profile);
  }

  std::vector<RemoteDeviceTab> ListRemoteDeviceTabs() const override {
    std::vector<RemoteDeviceTab> result;
    // Only while this Space's profile has "Sync open tabs" on and the browser
    // is signed in and linked; the snapshot is then already in memory (the sync
    // service keeps it), so the bar reads no network.
    Profile* profile = GetCurrentSpaceProfile();
    if (!profile || profile->IsOffTheRecord() ||
        !tab_sync::CloudTabSyncService::IsTabSyncEnabled(profile)) {
      return result;
    }
    tab_sync::CloudTabSyncService* sync = tab_sync::CloudTabSyncService::Get();
    if (!sync || !sync->active()) {
      return result;
    }
    for (const tab_sync::DeviceSnapshot& device : sync->devices()) {
      for (const tab_sync::SyncedSpace& space : device.spaces) {
        for (const tab_sync::SyncedTab& tab : space.tabs) {
          result.push_back(RemoteDeviceTab{.device_name = device.device_name,
                                           .space_name = space.name,
                                           .title = tab.title,
                                           .url = tab.url});
        }
      }
    }
    return result;
  }

  std::unique_ptr<CloudTabSource> CreateCloudTabSource() override {
    // Cloud tabs are experimental: their rows appear only once the user turns
    // Cloud browsing on in chrome://settings/labs. Then they are shown
    // honestly as disabled: the production source is the disabled provider,
    // because the browser holds no product session of its own (the bearer
    // lives inside each chrome://cloud-chrome-remote page's login handler), so
    // there is nothing to read and nothing is faked. A developer can force the
    // rows off with --disable-features=CloudChromeCommandBarCloudRows.
    if (!base::FeatureList::IsEnabled(kCloudChromeCommandBarCloudRows) ||
        !IsCloudBrowsingEnabled(GetCurrentSpaceProfile())) {
      return nullptr;
    }
    return std::make_unique<DisabledCloudTabSource>();
  }

  // No deep-link path to the cloud viewer exists, so cloud rows render
  // disabled (CLOUD_VIEWER_UNAVAILABLE) and activation never opens anything.
  bool CanOpenCloudViewer() const override { return false; }
  bool OpenCloudViewer(const CloudViewerTarget& target) override {
    return false;
  }

  std::optional<OpenTab> GetCurrentTab() const override {
    // This window's own active tab, from the same window the registry
    // resolved to the Space and only if it belongs to the Space's profile.
    BrowserWindowInterface* window = window_weak_.get();
    Profile* profile = GetCurrentSpaceProfile();
    if (!window || !profile || window->GetProfile() != profile) {
      return std::nullopt;
    }
    TabListInterface* tab_list = TabListInterface::From(window);
    tabs::TabInterface* tab = tab_list ? tab_list->GetActiveTab() : nullptr;
    if (!tab || !IsTabInCurrentSpaceProfile(tab)) {
      return std::nullopt;
    }
    OpenTab entry;
    entry.tab_id = tab->GetHandle().raw_value();
    entry.title = base::UTF16ToUTF8(tab->GetTitle());
    // A page with embedded credentials is not movable and its credentials are
    // never copied out: the URL is left empty.
    const GURL& url = tab->GetURL();
    if (!url.has_username() && !url.has_password()) {
      entry.url = url.spec();
    }
    entry.last_active = tab->GetLastActiveTime();
    entry.active = true;
    return entry;
  }

  std::unique_ptr<MoveTabSource> CreateMoveTabSource() override {
    // Moving a tab to a Cloud Space is experimental: the rows appear only once
    // the user turns Cloud browsing on in chrome://settings/labs. Then the
    // only source is the disabled one: the browser holds no
    // product session of its own (the bearer lives inside each
    // chrome://cloud-chrome-remote page's login handler, which owns the
    // existing Move machinery), so there is nothing to list and nothing is
    // started or faked. A developer can force the rows off with
    // --disable-features=CloudChromeCommandBarCloudRows.
    if (!base::FeatureList::IsEnabled(kCloudChromeCommandBarCloudRows) ||
        !IsCloudBrowsingEnabled(GetCurrentSpaceProfile())) {
      return nullptr;
    }
    return std::make_unique<DisabledMoveTabSource>();
  }

  std::string RouteKey(std::string_view id) const override {
    auto* binding = service_ ? service_->registry()->Find(id) : nullptr;
    auto* window = binding ? binding->browser_window.get() : nullptr;
    if (!window || window->IsDeleteScheduled() || !binding->profile ||
        window->GetProfile() != binding->profile ||
        binding->profile->IsOffTheRecord() || service_->IsAgentOnly(window) ||
        GetLeaseFactsForSpace(id).binding || !window->GetActiveTabInterface() ||
        !IsTabInSpaceProfile(id, window->GetActiveTabInterface())) {
      return {};
    }
    // A display identifier only. Rebinding a Space to another profile
    // invalidates its saved rules without exposing the profile path.
    return base::HexEncode(base::SHA1HashString(
        std::string(id) + "|" + binding->profile->GetPath().AsUTF8Unsafe()));
  }

  bool OpenRoute(std::string_view id, std::string_view key,
                 std::string_view url) override {
    if (key.empty() || RouteKey(id) != key || !IsAllowedSuggestionUrl(url) ||
        !GetCurrentTab() || GetLeaseFacts().binding) {
      return false;
    }
    auto* window = service_->registry()->Find(id)->browser_window.get();
    NavigateParams params(window, GURL(url), ui::PAGE_TRANSITION_TYPED);
    params.disposition = WindowOpenDisposition::kNewForegroundTab;
    Navigate(&params);
    if (!params.navigated_or_inserted_contents || !service_) {
      return false;
    }
    service_->ActivateSpace(id);
    return true;
  }

  bool OpenUrlInNewTab(std::string_view url,
                       uint32_t transition,
                       bool typed_internal_page) override {
    // Navigation sink: NavigateParams bound to this bar's own window, never the
    // Profile*-only form (which picks a window) or a last-active lookup. The
    // window must still be a registered Space window of the Space's own
    // profile.
    BrowserWindowInterface* window = window_weak_.get();
    Profile* profile = GetCurrentSpaceProfile();
    if (!window || !profile || window->GetProfile() != profile) {
      return false;
    }
    const GURL destination(url);
    if (!destination.is_valid()) {
      return false;
    }
    // http(s), or an allowlisted chrome:// page the person typed.
    if (!destination.SchemeIsHTTPOrHTTPS() &&
        !(typed_internal_page && IsAllowedTypedInternalUrl(url))) {
      return false;
    }
    NavigateParams params(window, destination,
                          static_cast<ui::PageTransition>(transition));
    params.disposition = WindowOpenDisposition::kNewForegroundTab;
    Navigate(&params);
    return true;
  }

 private:
  // Binding and lease facts of a registered Space `space_id`. The one place
  // that reads them, for the current window's Space and for other Spaces alike.
  CommandBarLeaseFacts FactsForSpace(const std::string& space_id) const {
    CommandBarLeaseFacts facts;
    facts.now = base::Time::Now();
    facts.window_registered = true;
    if (std::optional<spaces::SpaceBrowserService::NativeSpaceBinding> binding =
            service_->GetNativeSpaceBinding(space_id)) {
      facts.binding = CommandBarLeaseFacts::Binding{
          .product_space_id = std::move(binding->product_space_id),
          .profile_ref = std::move(binding->profile_ref),
          .native_instance_id = std::move(binding->native_instance_id),
          .runtime_generation = binding->runtime_generation,
      };
    }
    if (std::optional<spaces::SpaceControlLeaseRegistry::Lease> lease =
            service_->control_leases()->GetLease(space_id)) {
      facts.lease = CommandBarLeaseFacts::Lease{
          .holder = lease->holder,
          .principal_id = std::move(lease->principal_id),
          .epoch = lease->epoch,
          .runtime_generation = lease->runtime_generation,
          .expires_at = lease->expires_at,
      };
    }
    return facts;
  }

  struct FoundTab {
    raw_ptr<BrowserWindowInterface> window;
    raw_ptr<tabs::TabInterface> tab;
  };

  // Activates the found tab in its own window and presents that window. The
  // tab is selected in place; it is never moved between windows or profiles.
  bool ActivateFoundTab(const FoundTab& found) {
    if (!found.tab || !found.window) {
      return false;
    }
    if (TabListInterface* tab_list = TabListInterface::From(found.window)) {
      tab_list->ActivateTab(found.tab->GetHandle());
    }
    if (ui::BaseWindow* base_window = found.window->GetWindow()) {
      base_window->Show();
      base_window->Activate();
    }
    return true;
  }

  // The canonical window plus same-profile child windows of the window's
  // current Space, from SpaceRegistry bindings. Empty when the window is not
  // registered.
  std::vector<BrowserWindowInterface*> GetCurrentSpaceWindows() const {
    const std::optional<std::string> space_id = GetCurrentSpaceId();
    if (!space_id) {
      return {};
    }
    return GetSpaceWindows(*space_id);
  }

  // The canonical window plus same-profile child windows of Space `space_id`,
  // from SpaceRegistry bindings. Empty when the Space is unknown or has no
  // window.
  std::vector<BrowserWindowInterface*> GetSpaceWindows(
      std::string_view space_id) const {
    std::vector<BrowserWindowInterface*> windows;
    if (!service_) {
      return windows;
    }
    const spaces::SpaceRegistry::Binding* binding =
        service_->registry()->Find(space_id);
    if (!binding) {
      return windows;
    }
    if (binding->browser_window) {
      windows.push_back(binding->browser_window);
    }
    for (const auto& [child, state] : binding->child_windows) {
      if (child) {
        windows.push_back(child);
      }
    }
    return windows;
  }

  // The Space's own profile, or null when the window is not registered.
  Profile* GetCurrentSpaceProfile() const {
    const std::optional<std::string> space_id = GetCurrentSpaceId();
    return space_id ? service_->registry()->GetProfile(*space_id) : nullptr;
  }

  // Defense in depth for the Space boundary: a tab counts only if it belongs
  // to the Space's own profile.
  bool IsTabInCurrentSpaceProfile(tabs::TabInterface* tab) const {
    const std::optional<std::string> space_id = GetCurrentSpaceId();
    return space_id && IsTabInSpaceProfile(*space_id, tab);
  }

  // The same boundary for any Space: a tab counts for `space_id` only if it
  // belongs to that Space's own profile.
  bool IsTabInSpaceProfile(std::string_view space_id,
                           tabs::TabInterface* tab) const {
    if (!tab || !service_ ||
        spaces::SpaceBrowserService::IsAgentsPage(tab->GetContents())) {
      return false;
    }
    Profile* profile = service_->registry()->GetProfile(space_id);
    return profile && tab->GetProfile() == profile;
  }

  FoundTab FindTab(int32_t tab_id) const {
    const std::optional<std::string> space_id = GetCurrentSpaceId();
    return space_id ? FindTabInSpace(*space_id, tab_id) : FoundTab{};
  }

  // Looks `tab_id` up only among the tabs of `space_id`'s own windows and
  // profile, so a handle can never resolve into another Space.
  FoundTab FindTabInSpace(std::string_view space_id, int32_t tab_id) const {
    for (BrowserWindowInterface* window : GetSpaceWindows(space_id)) {
      TabListInterface* tab_list = TabListInterface::From(window);
      if (!tab_list) {
        continue;
      }
      for (tabs::TabInterface* tab : tab_list->GetAllTabs()) {
        if (tab->GetHandle().raw_value() == tab_id &&
            IsTabInSpaceProfile(space_id, tab)) {
          return FoundTab{.window = window, .tab = tab};
        }
      }
    }
    return FoundTab{};
  }

  base::WeakPtr<spaces::SpaceBrowserService> service_;
  // Compared and handed to the registry only; never dereferenced here.
  const raw_ptr<BrowserWindowInterface> window_;
  // The only way the window is dereferenced (navigation), and only after the
  // registry still resolves it to a Space.
  base::WeakPtr<BrowserWindowInterface> window_weak_;
  std::unique_ptr<spaces::SpaceSidebarController> sidebar_;
};

}  // namespace

std::unique_ptr<CommandBarService> MaybeCreateCommandBarService(
    spaces::SpaceBrowserService* service,
    BrowserWindowInterface* window) {
  if (!base::FeatureList::IsEnabled(kCloudChromeCommandBar) || !service ||
      !window || window->GetType() != BrowserWindowInterface::TYPE_NORMAL) {
    return nullptr;
  }
  const Profile* profile = window->GetProfile();
  if (!profile || profile->IsOffTheRecord()) {
    return nullptr;
  }
  return std::make_unique<CommandBarService>(
      std::make_unique<SpaceCommandBarEnvironment>(service, window));
}

}  // namespace cloud_chrome::command_bar
