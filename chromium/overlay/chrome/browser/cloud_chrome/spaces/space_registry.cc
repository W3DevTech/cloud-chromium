// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/spaces/space_registry.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/strings/string_util.h"
#include "base/uuid.h"
#include "chrome/browser/cloud_chrome/cloud_browsing.h"
#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"
#if BUILDFLAG(IS_LINUX)
#include "chrome/browser/cloud_chrome/spaces/space_input_event_handler.h"
#endif
#if BUILDFLAG(IS_MAC)
#include "chrome/browser/cloud_chrome/spaces/space_input_event_handler_mac.h"
#endif
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/sessions/session_service.h"
#include "chrome/browser/sessions/session_service_factory.h"
#include "chrome/browser/ui/browser_init_state.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/create_browser_window.h"
#include "components/tabs/public/tab_interface.h"
#include "content/public/browser/web_contents.h"

namespace cloud_chrome::spaces {

namespace {

// Window-scoped Spaces (a Space that is not a persisted local-Space profile)
// keep their identity only for the lifetime of their window; the `window-`
// prefix distinguishes them from the durable `local-` catalog Spaces.
constexpr char kWindowSpaceIdPrefix[] = "window-";

bool IsLocalSpaceId(std::string_view space_id) {
  return base::StartsWith(space_id, "local-");
}

bool IsWindowSpaceId(std::string_view space_id) {
  return base::StartsWith(space_id, kWindowSpaceIdPrefix);
}

}  // namespace

SpaceRegistry::SpaceRegistry(SpaceControlLeaseRegistry* control_leases)
    : control_leases_(control_leases) {}

SpaceRegistry::~SpaceRegistry() {
  weak_ptr_factory_.InvalidateWeakPtrs();
}

base::WeakPtr<SpaceRegistry> SpaceRegistry::GetWeakPtr() {
  return weak_ptr_factory_.GetWeakPtr();
}

base::CallbackListSubscription SpaceRegistry::RegisterOnChanged(
    ChangeCallback callback) {
  return change_callbacks_.Add(std::move(callback));
}

// static
bool SpaceRegistry::IsValidSpaceId(std::string_view space_id) {
  return !space_id.empty() && space_id.size() <= 128 &&
         space_id.find('\0') == std::string_view::npos;
}

SpaceRegistry::BindResult SpaceRegistry::BindProfile(std::string space_id,
                                                     Profile* profile) {
  if (!IsValidSpaceId(space_id)) {
    return BindResult::kInvalidSpaceId;
  }
  if (!profile) {
    return BindResult::kNullProfile;
  }

  auto existing = bindings_.find(space_id);
  if (existing != bindings_.end()) {
    if (existing->second.profile == profile) {
      AttachExistingWindows(profile);
      return BindResult::kBound;
    }
    // A Space keeps its one profile for its whole runtime; another profile
    // cannot claim the identity while the Space is still registered.
    if (existing->second.profile || existing->second.browser_window) {
      return BindResult::kSpaceAlreadyBound;
    }
    existing->second.profile = profile;
    if (!observed_profiles_.IsObservingSource(profile)) {
      observed_profiles_.AddObservation(profile);
    }
    AttachExistingWindows(profile);
    NotifyChanged();
    return BindResult::kBound;
  }

  // SP-05 (spaces layout spec decision 1): a profile can own many Spaces.
  // Every Space resolves to its own browser window; profile-keyed lookups go
  // through GetSpaceIdsForProfile.
  Binding binding;
  binding.profile = profile;
  bindings_.emplace(std::move(space_id), std::move(binding));
  if (!observed_profiles_.IsObservingSource(profile)) {
    observed_profiles_.AddObservation(profile);
  }
  AttachExistingWindows(profile);
  NotifyChanged();
  return BindResult::kBound;
}

SpaceRegistry::BindResult SpaceRegistry::BindBrowserWindow(
    std::string_view space_id,
    BrowserWindowInterface* browser_window) {
  if (!IsValidSpaceId(space_id)) {
    return BindResult::kInvalidSpaceId;
  }
  if (!browser_window) {
    return BindResult::kNullBrowserWindow;
  }

  Binding* binding = Find(space_id);
  if (!binding) {
    return BindResult::kUnknownSpace;
  }
  if (binding->browser_window == browser_window) {
#if BUILDFLAG(IS_LINUX)
    if (!binding->input_event_handler) {
      binding->input_event_handler = std::make_unique<SpaceInputEventHandler>(
          browser_window, this, control_leases_);
    }
#endif
#if BUILDFLAG(IS_MAC)
    if (!binding->mac_input_event_handler) {
      binding->mac_input_event_handler =
          std::make_unique<SpaceInputEventHandlerMac>(browser_window, this,
                                                      control_leases_);
    }
#endif
    return BindResult::kBound;
  }
  if (binding->browser_window) {
    return BindResult::kWindowAlreadyBound;
  }
  if (browser_window->GetProfile() != binding->profile) {
    return BindResult::kWindowProfileMismatch;
  }

  // An explicitly bound canonical window may previously have been noticed as
  // a child while the Space was waiting for its primary window.
  DetachChildBrowserWindow(binding, browser_window);

  binding->browser_window = browser_window;
  binding->browser_close_subscription =
      std::make_unique<base::CallbackListSubscription>(
          browser_window->RegisterBrowserDidClose(base::BindRepeating(
              &SpaceRegistry::OnBrowserDidClose, weak_ptr_factory_.GetWeakPtr(),
              std::string(space_id))));
#if BUILDFLAG(IS_LINUX)
  binding->input_event_handler = std::make_unique<SpaceInputEventHandler>(
      browser_window, this, control_leases_);
#endif
#if BUILDFLAG(IS_MAC)
  binding->mac_input_event_handler =
      std::make_unique<SpaceInputEventHandlerMac>(browser_window, this,
                                                  control_leases_);
#endif
  NotifyChanged();
  return BindResult::kBound;
}

void SpaceRegistry::UnbindBrowserWindow(
    BrowserWindowInterface* browser_window) {
  if (!browser_window) {
    return;
  }
  std::optional<std::string> space_id =
      GetSpaceForBrowserWindow(browser_window);
  if (space_id) {
    OnBrowserDidClose(*space_id, browser_window);
  }
}

void SpaceRegistry::RemoveSpace(std::string_view space_id) {
  auto it = bindings_.find(space_id);
  if (it != bindings_.end()) {
    bindings_.erase(it);
    if (control_leases_) {
      control_leases_->ClearForProfileShutdown(space_id);
    }
    NotifyChanged();
  }
}

const SpaceRegistry::Binding* SpaceRegistry::Find(
    std::string_view space_id) const {
  auto it = bindings_.find(space_id);
  return it == bindings_.end() ? nullptr : &it->second;
}

SpaceRegistry::Binding* SpaceRegistry::Find(std::string_view space_id) {
  auto it = bindings_.find(space_id);
  return it == bindings_.end() ? nullptr : &it->second;
}

Profile* SpaceRegistry::GetProfile(std::string_view space_id) const {
  const Binding* binding = Find(space_id);
  return binding ? binding->profile.get() : nullptr;
}

std::optional<std::string> SpaceRegistry::GetSpaceForProfile(
    Profile* profile) const {
  if (!profile) {
    return std::nullopt;
  }
  for (const auto& [space_id, binding] : bindings_) {
    if (binding.profile == profile) {
      return space_id;
    }
  }
  return std::nullopt;
}

std::vector<std::string> SpaceRegistry::GetSpaceIdsForProfile(
    Profile* profile) const {
  std::vector<std::string> space_ids;
  if (!profile) {
    return space_ids;
  }
  for (const auto& [space_id, binding] : bindings_) {
    if (binding.profile == profile) {
      space_ids.push_back(space_id);
    }
  }
  return space_ids;
}

BrowserWindowInterface* SpaceRegistry::GetBrowserWindow(
    std::string_view space_id) const {
  const Binding* binding = Find(space_id);
  return binding ? binding->browser_window.get() : nullptr;
}

std::optional<std::string> SpaceRegistry::GetSpaceForBrowserWindow(
    BrowserWindowInterface* browser_window) const {
  if (!browser_window) {
    return std::nullopt;
  }
  for (const auto& [space_id, binding] : bindings_) {
    if (binding.browser_window == browser_window ||
        binding.child_windows.contains(browser_window)) {
      return space_id;
    }
  }
  return std::nullopt;
}

std::vector<std::string> SpaceRegistry::GetSpaceIds() const {
  std::vector<std::string> space_ids;
  space_ids.reserve(bindings_.size());
  for (const auto& [space_id, binding] : bindings_) {
    space_ids.push_back(space_id);
  }
  return space_ids;
}

void SpaceRegistry::OnBrowserDidClose(std::string space_id,
                                      BrowserWindowInterface* browser_window) {
  Binding* binding = Find(space_id);
  if (!binding) {
    return;
  }
  if (binding->browser_window == browser_window) {
    binding->browser_close_subscription.reset();
#if BUILDFLAG(IS_LINUX)
    binding->input_event_handler.reset();
#endif
#if BUILDFLAG(IS_MAC)
    binding->mac_input_event_handler.reset();
#endif
    binding->browser_window = nullptr;
    // SP-05: a window-scoped Space (one that is not a durable local Space)
    // exists only as long as its window. Drop the binding and tombstone its
    // lease so a late authoritative snapshot cannot revive it; the persisted
    // session id lets the same Space come back if the window is restored.
    // Local Spaces keep their identity/profile when their window closes.
    if (!IsLocalSpaceId(space_id)) {
      // The binding owned this Space's child windows (popups and windows
      // adopted while the Space waited for its canonical window); destroying
      // it would drop them silently, so re-resolve each child explicitly.
      std::vector<BrowserWindowInterface*> children;
      children.reserve(binding->child_windows.size());
      for (const auto& child : binding->child_windows) {
        children.push_back(child.first);
      }
      bindings_.erase(space_id);
      if (control_leases_) {
        control_leases_->ClearForProfileShutdown(space_id);
      }
      for (BrowserWindowInterface* child : children) {
        // The child no longer resolves to any Space, so this runs the full
        // window resolution: a Space-layout window gets a fresh Space, a
        // popup rejoins its opener's Space (or the profile's first Space).
        OnBrowserCreated(child);
      }
    }
    NotifyChanged();
    return;
  }
  if (DetachChildBrowserWindow(binding, browser_window)) {
    NotifyChanged();
  }
}

void SpaceRegistry::EnsureBrowserCollectionObservation() {
  if (browser_collection_observation_.IsObserving()) {
    return;
  }
  GlobalBrowserCollection* collection = GlobalBrowserCollection::GetInstance();
  if (!collection) {
    return;
  }
  browser_collection_observation_.Observe(collection);
}

void SpaceRegistry::ObserveBrowserWindows() {
  EnsureBrowserCollectionObservation();
  GlobalBrowserCollection* collection = GlobalBrowserCollection::GetInstance();
  if (!collection) {
    return;
  }
  collection->ForEach([this](BrowserWindowInterface* browser) {
    OnBrowserCreated(browser);
    return true;
  });
}

void SpaceRegistry::AttachExistingWindows(Profile* profile) {
  EnsureBrowserCollectionObservation();
  GlobalBrowserCollection* collection = GlobalBrowserCollection::GetInstance();
  if (!collection) {
    return;
  }
  collection->ForEach([this, profile](BrowserWindowInterface* browser) {
    if (browser && browser->GetProfile() == profile) {
      OnBrowserCreated(browser);
    }
    return true;
  });
}

void SpaceRegistry::OnBrowserCreated(BrowserWindowInterface* browser) {
  if (!browser || !browser->GetProfile()) {
    return;
  }
  // A window that already resolves to a Space (canonical or secondary) needs
  // no further registration.
  if (GetSpaceForBrowserWindow(browser)) {
    return;
  }

  Profile* profile = browser->GetProfile();
  bool profile_has_space = false;
  for (const auto& [space_id, binding] : bindings_) {
    profile_has_space |= binding.profile == profile;
  }
  // A Space-layout window of a profile that has no Space yet (the first window
  // of a fresh profile) still becomes a Space below: it restores its saved
  // Space id or gets a new one. Without this the window has no Space, and Space
  // features such as the Cmd+T command bar fall back to stock behavior. Other
  // windows of such a profile stay unregistered.
  if (!profile_has_space && !IsSpaceWindowCandidate(browser)) {
    return;
  }

  if (IsSpaceWindowCandidate(browser)) {
    // SP-05: a Space window restores the exact Space id it had before a
    // restart, if session restore carried one. This is what keeps the
    // window -> Space mapping stable for every Space of a profile, including
    // the second and later windows of one profile.
    if (std::optional<std::string> restored = RestoredSpaceIdForWindow(browser)) {
      Binding* binding = Find(*restored);
      if (!binding) {
        // SP-05 review: only a window-scoped id may mint a Space from session
        // extra data. A stale `local-` id (for example a removed local Space)
        // must not create a durable-looking binding with no catalog entry; it
        // is ignored and the window falls through to the normal assignment.
        if (IsWindowSpaceId(*restored)) {
          CreateWindowBinding(browser, std::move(*restored));
          return;
        }
      } else if (binding->profile == profile && !binding->browser_window) {
        // The Space already exists for this profile (for example a local
        // Space restored before its window), so this window becomes its
        // canonical window.
        DetachChildBrowserWindow(binding, browser);
        if (BindBrowserWindow(*restored, browser) == BindResult::kBound) {
          PersistSpaceIdForWindow(browser, *restored);
          return;
        }
      }
      // The stored id is already owned by another live window; fall through
      // and assign a fresh Space instead of stealing it.
    }

    // A Space that is still waiting for its first window adopts this window;
    // CreateWindowForSpace (or session restore) later promotes it. This keeps
    // an existing local Space mapped to its first window.
    for (const auto& [space_id, binding] : bindings_) {
      if (binding.profile == profile && !binding.browser_window) {
        std::ignore = AttachChildBrowserWindow(space_id, browser);
        return;
      }
    }

    // Every Space of the profile already has its window: this window is a new
    // Space of its own (SP-05, spaces layout spec decision 1).
    CreateWindowBinding(browser, kWindowSpaceIdPrefix +
                                     base::Uuid::GenerateRandomV4()
                                         .AsLowercaseString());
    return;
  }

  // A non-Space window (a popup, a devtools window, ...) of a Space profile
  // stays a secondary window: of its opener's Space when the opener is still
  // open (SP-05 review: never an arbitrary id-ordered Space), otherwise of the
  // profile's first Space as before.
  if (std::optional<std::string> opener_space_id =
          OpenerSpaceIdForWindow(browser)) {
    if (AttachChildBrowserWindow(*opener_space_id, browser)) {
      return;
    }
  }
  for (const auto& [space_id, binding] : bindings_) {
    if (binding.profile == profile) {
      std::ignore = AttachChildBrowserWindow(space_id, browser);
      return;
    }
  }
}

std::optional<std::string> SpaceRegistry::OpenerSpaceIdForWindow(
    BrowserWindowInterface* browser_window) const {
  if (!browser_window) {
    return std::nullopt;
  }
  tabs::TabInterface* active_tab = browser_window->GetActiveTabInterface();
  content::WebContents* contents =
      active_tab ? active_tab->GetContents() : nullptr;
  if (!contents) {
    return std::nullopt;
  }
  content::WebContents* opener =
      contents->GetFirstWebContentsInLiveOriginalOpenerChain();
  if (!opener || opener == contents) {
    return std::nullopt;
  }
  GlobalBrowserCollection* collection = GlobalBrowserCollection::GetInstance();
  BrowserWindowInterface* opener_browser =
      collection ? collection->FindBrowserWithTab(opener) : nullptr;
  if (!opener_browser) {
    return std::nullopt;
  }
  return GetSpaceForBrowserWindow(opener_browser);
}

bool SpaceRegistry::IsSpaceWindowCandidate(
    BrowserWindowInterface* browser_window) const {
  return browser_window &&
         browser_window->GetType() == BrowserWindowInterface::TYPE_NORMAL &&
         IsSpaceLayoutEnabled(browser_window->GetProfile());
}

std::optional<std::string> SpaceRegistry::RestoredSpaceIdForWindow(
    BrowserWindowInterface* browser_window) const {
  const BrowserInitState* init_state = BrowserInitState::From(browser_window);
  if (!init_state) {
    return std::nullopt;
  }
  const std::string& space_id =
      init_state->create_params().space_window_id;
  if (!IsValidSpaceId(space_id)) {
    return std::nullopt;
  }
  return space_id;
}

void SpaceRegistry::PersistSpaceIdForWindow(
    BrowserWindowInterface* browser_window,
    std::string_view space_id) {
  if (!browser_window || !browser_window->GetProfile() ||
      !IsValidSpaceId(space_id)) {
    return;
  }
  SessionService* session_service = SessionServiceFactory::GetForProfileIfExisting(
      browser_window->GetProfile());
  if (!session_service) {
    return;
  }
  session_service->AddWindowExtraData(browser_window->GetSessionID(),
                                      kCloudChromeSpaceWindowIdKey,
                                      std::string(space_id));
}

bool SpaceRegistry::GiveWindowItsOwnSpace(
    BrowserWindowInterface* browser_window) {
  const std::optional<std::string> space_id =
      GetSpaceForBrowserWindow(browser_window);
  Binding* binding = space_id ? Find(*space_id) : nullptr;
  if (!binding) {
    return false;
  }
  if (binding->browser_window == browser_window) {
    return true;
  }
  return DetachChildBrowserWindow(binding, browser_window) &&
         CreateWindowBinding(browser_window,
                             kWindowSpaceIdPrefix +
                                 base::Uuid::GenerateRandomV4()
                                     .AsLowercaseString());
}

SpaceRegistry::Binding* SpaceRegistry::CreateWindowBinding(
    BrowserWindowInterface* browser_window,
    std::string space_id) {
  if (!browser_window || !browser_window->GetProfile() ||
      !IsValidSpaceId(space_id) || Find(space_id)) {
    return nullptr;
  }
  Profile* profile = browser_window->GetProfile();
  Binding binding;
  binding.profile = profile;
  // `space_id` moves into the map; keep a copy for the calls below.
  const std::string binding_id = space_id;
  bindings_.emplace(std::move(space_id), std::move(binding));
  if (!observed_profiles_.IsObservingSource(profile)) {
    observed_profiles_.AddObservation(profile);
  }
  if (BindBrowserWindow(binding_id, browser_window) == BindResult::kBound) {
    PersistSpaceIdForWindow(browser_window, binding_id);
  }
  NotifyChanged();
  return Find(binding_id);
}

void SpaceRegistry::OnBrowserClosed(BrowserWindowInterface* browser) {
  if (std::optional<std::string> space_id = GetSpaceForBrowserWindow(browser)) {
    OnBrowserDidClose(*space_id, browser);
  }
}

bool SpaceRegistry::AttachChildBrowserWindow(
    std::string_view space_id,
    BrowserWindowInterface* browser_window) {
  Binding* binding = Find(space_id);
  if (!binding || !browser_window ||
      browser_window->GetProfile() != binding->profile) {
    return false;
  }
  if (binding->browser_window == browser_window ||
      binding->child_windows.contains(browser_window)) {
    return true;
  }
  if (GetSpaceForBrowserWindow(browser_window)) {
    return false;
  }

  Binding::ChildWindow child_window;
  child_window.browser_close_subscription =
      std::make_unique<base::CallbackListSubscription>(
          browser_window->RegisterBrowserDidClose(base::BindRepeating(
              &SpaceRegistry::OnBrowserDidClose, weak_ptr_factory_.GetWeakPtr(),
              std::string(space_id))));
#if BUILDFLAG(IS_LINUX)
  child_window.input_event_handler = std::make_unique<SpaceInputEventHandler>(
      browser_window, this, control_leases_);
#endif
#if BUILDFLAG(IS_MAC)
  child_window.mac_input_event_handler =
      std::make_unique<SpaceInputEventHandlerMac>(browser_window, this,
                                                  control_leases_);
#endif
  binding->child_windows.emplace(browser_window, std::move(child_window));
  NotifyChanged();
  return true;
}

bool SpaceRegistry::DetachChildBrowserWindow(
    Binding* binding,
    BrowserWindowInterface* browser_window) {
  if (!binding) {
    return false;
  }
  auto child = binding->child_windows.find(browser_window);
  if (child == binding->child_windows.end()) {
    return false;
  }
  child->second.browser_close_subscription.reset();
#if BUILDFLAG(IS_LINUX)
  child->second.input_event_handler.reset();
#endif
#if BUILDFLAG(IS_MAC)
  child->second.mac_input_event_handler.reset();
#endif
  binding->child_windows.erase(child);
  return true;
}

void SpaceRegistry::OnProfileWillBeDestroyed(Profile* profile) {
  if (observed_profiles_.IsObservingSource(profile)) {
    observed_profiles_.RemoveObservation(profile);
  }

  std::vector<std::string> shutdown_space_ids;
  for (auto& [space_id, binding] : bindings_) {
    if (binding.profile != profile) {
      continue;
    }
    shutdown_space_ids.push_back(space_id);
    binding.browser_close_subscription.reset();
#if BUILDFLAG(IS_LINUX)
    binding.input_event_handler.reset();
#endif
#if BUILDFLAG(IS_MAC)
    binding.mac_input_event_handler.reset();
#endif
    binding.child_windows.clear();
    binding.browser_window = nullptr;
    binding.profile = nullptr;
  }

  // Finish all registry mutations before notifying either the lease or
  // registry observers. An observer is allowed to remove a Space reentrantly.
  for (const std::string& space_id : shutdown_space_ids) {
    if (control_leases_) {
      control_leases_->ClearForProfileShutdown(space_id);
    }
  }
  if (!shutdown_space_ids.empty()) {
    NotifyChanged();
  }
}

void SpaceRegistry::NotifyChanged() {
  change_callbacks_.Notify();
}

}  // namespace cloud_chrome::spaces
