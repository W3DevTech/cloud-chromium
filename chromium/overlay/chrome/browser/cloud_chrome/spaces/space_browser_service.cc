// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"

#include <algorithm>
#include <utility>

#include "base/base64.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_recorder.h"
#include "chrome/browser/cloud_chrome/local_agent/agent_secrets.h"
#include "base/functional/bind.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "base/uuid.h"
#include "base/values.h"
#include "chrome/browser/browser_process.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_control_service.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_notices.h"
#include "chrome/browser/cloud_chrome/spaces/space_profile_manager.h"
#include "chrome/browser/cloud_chrome/spaces/space_sidebar_controller.h"
#include "chrome/browser/cloud_chrome/spaces/space_window_switcher.h"
#include "chrome/browser/global_features.h"
#include "chrome/browser/profiles/keep_alive/profile_keep_alive_types.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/tab_list/tab_list_interface.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "components/os_crypt/async/browser/os_crypt_async.h"
#include "components/os_crypt/async/common/encryptor.h"
#include "components/prefs/pref_registry_simple.h"
#include "components/tabs/public/tab_interface.h"
#include "content/public/browser/web_contents.h"
#include "components/prefs/pref_service.h"
#include "components/prefs/scoped_user_pref_update.h"
#include "ui/base/base_window.h"

namespace cloud_chrome::spaces {

namespace {

constexpr char kLocalSpacesPref[] = "cloud_chrome.local_spaces";
// Names given to Spaces, oldest first: {id, name}. They stay on this computer.
constexpr char kSpaceNamesPref[] = "cloud_chrome.space_names";
constexpr size_t kMaxSpaceNames = 100;
// The Space that was last on screen, shown again after a restart.
constexpr char kLastSpacePref[] = "cloud_chrome.last_space";
constexpr char kNativeSpaceBindingsPref[] =
    "cloud_chrome.native_space_bindings";

}  // namespace

SpaceBrowserService::SpaceBrowserService()
    : registry_(&control_leases_),
      browser_controller_(&registry_),
      native_instance_id_(base::Uuid::GenerateRandomV4().AsLowercaseString()) {
  // SP-05 review: a window-scoped Space that leaves the registry (its window
  // closed) must not keep its cloud binding: the stale entry would keep its
  // product Space id claimed and be persisted until Local State was cleaned.
  registry_changed_subscription_ = registry_.RegisterOnChanged(
      base::BindRepeating(&SpaceBrowserService::OnRegistryChanged,
                          base::Unretained(this)));
}

void SpaceBrowserService::InitializeProfiles() {
  if (g_browser_process && g_browser_process->profile_manager()) {
    profile_manager_ = std::make_unique<SpaceProfileManager>(
        g_browser_process->profile_manager());
  }
  LoadLocalSpaces();
  LoadNativeSpaceBindings();
  RestoreLocalSpaceProfiles();
  // After the saved Spaces are loaded, so a restored Space keeps its window.
  registry_.ObserveBrowserWindows();
}

SpaceBrowserService::~SpaceBrowserService() {
  weak_ptr_factory_.InvalidateWeakPtrs();
}

agent_control::AgentControlService* SpaceBrowserService::agent_control() {
  if (!agent_control_) {
    agent_control_ = std::make_unique<agent_control::AgentControlService>();
    agent_control_->SetFactoryProvider(base::BindRepeating([]() {
      return g_browser_process ? g_browser_process->shared_url_loader_factory()
                               : nullptr;
    }));
  }
  return agent_control_.get();
}

agent_control::AgentNotices* SpaceBrowserService::agent_notices() {
  if (!agent_notices_) {
    agent_notices_ = std::make_unique<agent_control::AgentNotices>(
        base::BindRepeating(
            [](SpaceBrowserService* service) {
              BrowserWindowInterface* window =
                  service->window_switcher()->visible_space();
              const std::optional<std::string> space_id =
                  window && !window->IsDeleteScheduled()
                      ? service->GetSpaceForWindow(window)
                      : std::nullopt;
              return space_id ? std::make_pair(window, *space_id)
                              : std::make_pair(static_cast<
                                                   BrowserWindowInterface*>(
                                                   nullptr),
                                               std::string());
            },
            base::Unretained(this)));
    notices_subscription_ = window_switcher()->RegisterOnChanged(
        base::BindRepeating(&agent_control::AgentNotices::OnShownSpaceChanged,
                            base::Unretained(agent_notices_.get())));
  }
  return agent_notices_.get();
}

SpaceWindowSwitcher* SpaceBrowserService::window_switcher() {
  if (!window_switcher_) {
    window_switcher_ = std::make_unique<SpaceWindowSwitcher>();
    // Agent and cloud Spaces stay live off screen (user decision,
    // 2026-12-10): a hidden window would otherwise stop rendering and an agent
    // would act on stale frames.
    window_switcher_->SetKeepLiveCallback(base::BindRepeating(
        &SpaceBrowserService::ShouldKeepSpaceLive, base::Unretained(this)));
    window_switcher_->SetNameStore(
        base::BindRepeating(&SpaceBrowserService::LoadSpaceName,
                            base::Unretained(this)),
        base::BindRepeating(&SpaceBrowserService::SaveSpaceName,
                            base::Unretained(this)));
    if (g_browser_process && g_browser_process->local_state()) {
      const std::string last_space =
          g_browser_process->local_state()->GetString(kLastSpacePref);
      SpaceWindowSwitcher::IsLastSpaceCallback is_last;
      if (!last_space.empty()) {
        is_last = base::BindRepeating(
            [](SpaceBrowserService* service, const std::string& space_id,
               BrowserWindowInterface* window) {
              return service->GetSpaceForWindow(window) == space_id;
            },
            base::Unretained(this), last_space);
      }
      window_switcher_->SetLastSpaceStore(
          std::move(is_last),
          base::BindRepeating(&SpaceBrowserService::SaveLastSpace,
                              base::Unretained(this)));
    }
    keep_live_lease_subscription_ =
        control_leases_.RegisterOnChanged(base::BindRepeating(
            &SpaceWindowSwitcher::UpdateKeepLive,
            base::Unretained(window_switcher_.get())));
  }
  return window_switcher_.get();
}

bool SpaceBrowserService::ShouldKeepSpaceLive(
    BrowserWindowInterface* window) const {
  if (!window || !window->GetProfile()) {
    return false;
  }
  // SP-05: lease and cloud binding apply to the window's own Space, so a
  // second Space window of the same profile is not kept live by the first's
  // lease. Resolve any registered Space (not only a durable `local-` one):
  // a window-scoped Space that is paired or agent-leased must keep rendering
  // while hidden, exactly like a local Space.
  const std::optional<std::string> space_id = GetSpaceForWindow(window);
  if (!space_id) {
    return false;
  }
  if (native_bindings_.contains(*space_id)) {
    return true;
  }
  const std::optional<SpaceControlLeaseRegistry::Lease> lease =
      control_leases_.GetLease(*space_id);
  return lease &&
         lease->holder == SpaceControlLeaseRegistry::Holder::kAgent &&
         lease->expires_at > base::Time::Now();
}

base::WeakPtr<SpaceBrowserService> SpaceBrowserService::GetWeakPtr() {
  return weak_ptr_factory_.GetWeakPtr();
}

std::unique_ptr<SpaceSidebarController>
SpaceBrowserService::CreateSidebarController() {
  return std::make_unique<SpaceSidebarController>(
      &registry_, &control_leases_,
      base::BindRepeating(
          [](base::WeakPtr<SpaceBrowserService> service,
             std::string_view space_id) {
            if (!service) {
              return std::string();
            }
            std::string name = service->GetLocalSpaceName(space_id);
            if (!name.empty() || space_id.starts_with("local-")) {
              return name;
            }
            // SP-05: a window-scoped Space has no catalog name. Use the Space's
            // window name so the command bar's Space rows still label it.
            BrowserWindowInterface* window =
                service->registry()->GetBrowserWindow(space_id);
            return window
                       ? base::UTF16ToUTF8(
                             service->window_switcher()->GetName(window))
                       : std::string();
          },
          weak_ptr_factory_.GetWeakPtr()));
}

std::string SpaceBrowserService::GetLocalSpaceName(
    std::string_view space_id) const {
  for (const auto& [id, name] : local_spaces_) {
    if (id == space_id) {
      return name;
    }
  }
  return std::string();
}

void SpaceBrowserService::ActivateSpace(std::string_view space_id) {
  BrowserWindowInterface* browser_window = registry_.GetBrowserWindow(space_id);
  if (browser_window && browser_window->GetWindow()) {
    // This method is called only from an explicit Space selection in the
    // browser UI. A selected Space may have a window that was hidden; Show()
    // both presents that window and activates it if it is already visible.
    browser_window->GetWindow()->Show();
    browser_window->GetWindow()->Activate();
    return;
  }

  // A local Space keeps its identity/profile when its last window closes.
  // Reopen only on an explicit sidebar selection, never during startup. A
  // window-scoped Space (SP-05) has no profile to reopen: it lives and dies
  // with its window.
  if (!profile_manager_ || !registry_.Find(space_id) ||
      GetLocalSpaceName(space_id).empty()) {
    return;
  }
  profile_manager_->EnsureProfile(
      std::string(space_id),
      base::BindOnce(
          [](base::WeakPtr<SpaceBrowserService> service, std::string id,
             Profile* profile) {
            if (!service || !profile ||
                !service->KeepLocalSpaceProfileAlive(id, profile)) {
              return;
            }
            service->browser_controller_.CreateWindowForSpace(
                id, profile,
                base::BindOnce([](BrowserWindowInterface* created) {
                  if (created && created->GetWindow()) {
                    created->GetWindow()->Show();
                    created->GetWindow()->Activate();
                  }
                }));
          },
          weak_ptr_factory_.GetWeakPtr(), std::string(space_id)));
}

void SpaceBrowserService::RemoveLocalSpace(std::string_view space_id) {
  auto entry = local_spaces_.begin();
  while (entry != local_spaces_.end() && entry->first != space_id) {
    ++entry;
  }
  if (entry == local_spaces_.end()) {
    return;
  }

  BrowserWindowInterface* browser_window = registry_.GetBrowserWindow(space_id);
  registry_.RemoveSpace(space_id);
  if (browser_window && browser_window->GetWindow()) {
    browser_window->GetWindow()->Close();
  }
  local_space_keep_alives_.erase(std::string(space_id));
  native_bindings_.erase(std::string(space_id));
  native_command_consumers_.erase(std::string(space_id));
  local_spaces_.erase(entry);
  PersistLocalSpaces();
  if (g_browser_process && g_browser_process->local_state()) {
    ScopedListPrefUpdate names(g_browser_process->local_state(),
                               kSpaceNamesPref);
    names->EraseIf([&](const base::Value& value) {
      const std::string* id =
          value.is_dict() ? value.GetDict().FindString("id") : nullptr;
      return id && *id == space_id;
    });
  }
}

std::u16string SpaceBrowserService::LoadSpaceName(
    BrowserWindowInterface* window) const {
  const std::optional<std::string> space_id = GetSpaceForWindow(window);
  if (!space_id || !g_browser_process || !g_browser_process->local_state()) {
    return std::u16string();
  }
  for (const base::Value& value :
       g_browser_process->local_state()->GetList(kSpaceNamesPref)) {
    const base::DictValue* entry = value.GetIfDict();
    const std::string* id = entry ? entry->FindString("id") : nullptr;
    if (id && *id == *space_id) {
      const std::string* name = entry->FindString("name");
      return name ? base::UTF8ToUTF16(*name) : std::u16string();
    }
  }
  return std::u16string();
}

void SpaceBrowserService::SaveSpaceName(BrowserWindowInterface* window,
                                        const std::u16string& name) {
  const std::optional<std::string> space_id = GetSpaceForWindow(window);
  // An agent's Space of its own profile leaves with its profile: a name kept
  // for it would be of no use, also once the connection no longer binds it.
  const ProfileAttributesEntry* entry =
      window && g_browser_process && g_browser_process->profile_manager()
          ? g_browser_process->profile_manager()
                ->GetProfileAttributesStorage()
                .GetProfileAttributesWithPath(window->GetProfile()->GetPath())
          : nullptr;
  if (entry && entry->IsOmitted() && entry->IsEphemeral()) {
    return;
  }
  if (!space_id || IsLocalAgentSpace(*space_id) || !g_browser_process ||
      !g_browser_process->local_state()) {
    return;
  }
  ScopedListPrefUpdate names(g_browser_process->local_state(), kSpaceNamesPref);
  names->EraseIf([&](const base::Value& value) {
    const std::string* id =
        value.is_dict() ? value.GetDict().FindString("id") : nullptr;
    return !id || *id == *space_id;
  });
  if (name.empty()) {
    return;
  }
  names->Append(base::DictValue()
                    .Set("id", *space_id)
                    .Set("name", base::UTF16ToUTF8(name)));
  // A closed window keeps its name, because reopening it restores its id. Only
  // a long list is trimmed, oldest first, sparing the Spaces that are open.
  for (size_t i = 0; i < names->size() && names->size() > kMaxSpaceNames;) {
    const std::string* id = (*names)[i].GetDict().FindString("id");
    if (id && registry_.GetBrowserWindow(*id)) {
      ++i;
    } else {
      names->erase(names->begin() + i);
    }
  }
}

void SpaceBrowserService::SaveLastSpace(BrowserWindowInterface* window) {
  const std::optional<std::string> space_id = GetSpaceForWindow(window);
  if (space_id && !IsLocalAgentSpace(*space_id) && g_browser_process &&
      g_browser_process->local_state()) {
    g_browser_process->local_state()->SetString(kLastSpacePref, *space_id);
  }
}

void SpaceBrowserService::RegisterLocalStatePrefs(
    PrefRegistrySimple* registry) {
  registry->RegisterListPref(kLocalSpacesPref);
  registry->RegisterListPref(kNativeSpaceBindingsPref);
  registry->RegisterListPref(kSpaceNamesPref);
  registry->RegisterStringPref(kLastSpacePref, std::string());
}

void SpaceBrowserService::LoadLocalSpaces() {
  if (!g_browser_process || !g_browser_process->local_state()) {
    return;
  }
  for (const base::Value& value :
       g_browser_process->local_state()->GetList(kLocalSpacesPref)) {
    const base::DictValue* entry = value.GetIfDict();
    if (!entry) {
      continue;
    }
    const std::string* id = entry->FindString("id");
    const std::string* name = entry->FindString("name");
    if (!id || !name || !SpaceProfileManager::IsValidSpaceId(*id) ||
        !id->starts_with("local-") || name->empty()) {
      continue;
    }
    local_spaces_.emplace_back(*id, *name);
    ++next_local_space_number_;
  }
}

void SpaceBrowserService::LoadNativeSpaceBindings() {
  if (!g_browser_process || !g_browser_process->local_state()) {
    return;
  }
  for (const base::Value& value :
       g_browser_process->local_state()->GetList(kNativeSpaceBindingsPref)) {
    const base::DictValue* entry = value.GetIfDict();
    if (!entry) {
      continue;
    }
    if (const std::string* plain = entry->FindString("channelToken")) {
      // A binding saved before channel tokens were encrypted: load it now. The
      // first save after the encryptor is ready rewrites it encrypted.
      AddLoadedNativeBinding(*entry, *plain);
    } else if (entry->FindString("channelTokenEncrypted")) {
      // Decrypting needs OSCrypt, which is ready a moment later.
      pending_encrypted_bindings_.push_back(entry->Clone());
    }
  }
  if (g_browser_process->os_crypt_async()) {
    g_browser_process->os_crypt_async()->GetInstance(base::BindOnce(
        &SpaceBrowserService::OnEncryptor, weak_ptr_factory_.GetWeakPtr()));
  }
}

void SpaceBrowserService::OnEncryptor(
    scoped_refptr<os_crypt_async::Encryptor> encryptor) {
  encryptor_ = std::move(encryptor);
  std::vector<base::DictValue> pending;
  pending.swap(pending_encrypted_bindings_);
  for (const base::DictValue& entry : pending) {
    std::string ciphertext;
    std::string token;
    if (base::Base64Decode(*entry.FindString("channelTokenEncrypted"),
                           &ciphertext) &&
        encryptor_->DecryptString(ciphertext, &token)) {
      AddLoadedNativeBinding(entry, token);
    }
  }
  // Writes every binding encrypted, which also migrates plaintext entries.
  PersistNativeSpaceBindings();
}

void SpaceBrowserService::AddLoadedNativeBinding(
    const base::DictValue& entry,
    const std::string& channel_token_value) {
  const std::string* local_space_id = entry.FindString("localSpaceId");
  const std::string* product_space_id = entry.FindString("productSpaceId");
  const std::string* profile_ref = entry.FindString("profileRef");
  const std::string* channel_token = &channel_token_value;
  const std::string* native_instance_id = entry.FindString("nativeInstanceId");
  const std::optional<int> runtime_generation =
      entry.FindInt("runtimeGeneration");
  if (!local_space_id || !product_space_id || !profile_ref ||
      !runtime_generation || *runtime_generation < 1 ||
      !SpaceProfileManager::IsValidSpaceId(*local_space_id) ||
      !SpaceProfileManager::IsValidSpaceId(*product_space_id) ||
      // SP-05: durable bindings persist for catalog Spaces (`local-`) and
      // for window-scoped Spaces (`window-`, SP-05 session identity).
      (!local_space_id->starts_with("local-") &&
       !local_space_id->starts_with("window-")) ||
      channel_token->empty() || channel_token->size() > 256 ||
      (local_space_id->starts_with("local-") &&
       GetLocalSpaceName(*local_space_id).empty())) {
    return;
  }
  NativeSpaceBinding binding{
      .local_space_id = *local_space_id,
      .product_space_id = *product_space_id,
      .profile_ref = *profile_ref,
      .channel_token = *channel_token,
      .native_instance_id = native_instance_id ? *native_instance_id : "",
      .runtime_generation = static_cast<uint64_t>(*runtime_generation),
  };
  for (const auto& [existing_local_id, existing] : native_bindings_) {
    // SP-05 review: collide only on the product Space id, exactly like the
    // runtime rule in BindProductSpaceForWindow. profile_ref is not unique
    // any more (several Spaces of one profile share the profile), so a
    // `local-` and a `window-` binding of the same profile are both valid
    // and both must survive a restart.
    if (existing_local_id != binding.local_space_id &&
        existing.product_space_id == binding.product_space_id) {
      return;
    }
  }
  native_bindings_.emplace(binding.local_space_id, std::move(binding));
}

void SpaceBrowserService::PersistLocalSpaces() {
  if (!g_browser_process || !g_browser_process->local_state()) {
    return;
  }
  base::ListValue entries;
  for (const auto& [id, name] : local_spaces_) {
    entries.Append(base::DictValue().Set("id", id).Set("name", name));
  }
  g_browser_process->local_state()->SetList(kLocalSpacesPref,
                                            std::move(entries));
  PersistNativeSpaceBindings();
}

void SpaceBrowserService::PersistNativeSpaceBindings() {
  if (!g_browser_process || !g_browser_process->local_state()) {
    return;
  }
  if (!encryptor_) {
    if (g_browser_process->os_crypt_async()) {
      // The channel tokens are saved encrypted. Until OSCrypt is ready the
      // saved list stays as it is; OnEncryptor() saves everything once it is.
      return;
    }
  }
  base::ListValue entries;
  for (const auto& [local_space_id, binding] : native_bindings_) {
    if (binding.local_agent) {
      continue;
    }
    std::string ciphertext;
    if (!encryptor_ ||
        !encryptor_->EncryptString(binding.channel_token, &ciphertext)) {
      continue;  // A token is never saved in plain text.
    }
    entries.Append(base::DictValue()
                       .Set("localSpaceId", local_space_id)
                       .Set("productSpaceId", binding.product_space_id)
                       .Set("profileRef", binding.profile_ref)
                       .Set("channelTokenEncrypted",
                            base::Base64Encode(ciphertext))
                       .Set("nativeInstanceId", binding.native_instance_id)
                       .Set("runtimeGeneration",
                            static_cast<int>(binding.runtime_generation)));
  }
  g_browser_process->local_state()->SetList(kNativeSpaceBindingsPref,
                                            std::move(entries));
}

void SpaceBrowserService::OnRegistryChanged() {
  std::vector<std::string> current = registry_.GetSpaceIds();
  bool pruned = false;
  for (const std::string& previous_id : registry_space_snapshot_) {
    if (std::find(current.begin(), current.end(), previous_id) !=
        current.end()) {
      continue;
    }
    // The Space left the registry. A durable local Space keeps its identity
    // and binding when its window closes (only RemoveLocalSpace erases it); a
    // window-scoped Space exists only as long as its window, so drop its cloud
    // binding and command consumer with it. Without this, the dead
    // `window-<id>` entry kept its product Space id claimed and was persisted
    // to Local State.
    if (previous_id.starts_with("local-")) {
      continue;
    }
    pruned |= native_bindings_.erase(previous_id) > 0;
    pruned |= native_command_consumers_.erase(previous_id) > 0;
  }
  registry_space_snapshot_ = std::move(current);
  if (pruned) {
    PersistNativeSpaceBindings();
  }
}

void SpaceBrowserService::RestoreLocalSpaceProfiles() {
  if (!profile_manager_) {
    return;
  }
  for (const auto& [id, name] : local_spaces_) {
    profile_manager_->EnsureProfile(
        id, base::BindOnce(
                [](base::WeakPtr<SpaceBrowserService> service,
                   std::string space_id, Profile* profile) {
                  if (service && profile &&
                      service->KeepLocalSpaceProfileAlive(space_id, profile)) {
                    service->registry_.BindProfile(std::move(space_id),
                                                   profile);
                  }
                },
                weak_ptr_factory_.GetWeakPtr(), id));
  }
}

bool SpaceBrowserService::KeepLocalSpaceProfileAlive(
    std::string_view space_id,
    Profile* profile) {
  if (!profile || GetLocalSpaceName(space_id).empty()) {
    return false;
  }
  auto existing = local_space_keep_alives_.find(space_id);
  if (existing != local_space_keep_alives_.end()) {
    return existing->second && existing->second->profile() == profile;
  }
  auto keep_alive = ScopedProfileKeepAlive::TryAcquire(
      profile, ProfileKeepAliveOrigin::kCloudChromeSpace);
  if (!keep_alive) {
    return false;
  }
  local_space_keep_alives_.emplace(std::string(space_id),
                                   std::move(keep_alive));
  return true;
}

void SpaceBrowserService::CreateLocalSpace() {
  if (!profile_manager_) {
    return;
  }
  const std::string id =
      "local-" + base::Uuid::GenerateRandomV4().AsLowercaseString();
  const std::string name =
      "Local Space " + base::NumberToString(next_local_space_number_++);
  local_spaces_.emplace_back(id, name);
  PersistLocalSpaces();
  profile_manager_->EnsureProfile(
      id, base::BindOnce(
              [](base::WeakPtr<SpaceBrowserService> service,
                 std::string space_id, Profile* profile) {
                if (!service || !profile ||
                    !service->KeepLocalSpaceProfileAlive(space_id, profile)) {
                  return;
                }
                service->browser_controller_.CreateWindowForSpace(
                    space_id, profile,
                    base::BindOnce([](BrowserWindowInterface* created) {
                      if (created) {
                        // Usage statistics, if the person agreed.
                        analytics::Record(analytics::Event::kSpaceCreated);
                      }
                      if (created && created->GetWindow()) {
                        created->GetWindow()->Show();
                        created->GetWindow()->Activate();
                      }
                    }));
              },
              weak_ptr_factory_.GetWeakPtr(), id));
}

bool SpaceBrowserService::BindProductSpaceForWindow(
    BrowserWindowInterface* browser_window,
    std::string product_space_id,
    std::string channel_token,
    uint64_t runtime_generation) {
  if (!browser_window || !browser_window->GetProfile() ||
      !SpaceControlLeaseRegistry::IsValidSpaceId(product_space_id) ||
      channel_token.empty() || channel_token.size() > 256 ||
      runtime_generation == 0) {
    return false;
  }
  // SP-05: the binding is per window, so it resolves the window's own Space.
  // A second Space window of the same profile pairs to its own product Space
  // without touching the first window's binding.
  const std::optional<std::string> local_space_id =
      registry_.GetSpaceForBrowserWindow(browser_window);
  if (!local_space_id ||
      registry_.GetProfile(*local_space_id) != browser_window->GetProfile() ||
      !registry_.Find(*local_space_id)) {
    return false;
  }

  const std::string profile_ref =
      browser_window->GetProfile()->GetPath().AsUTF8Unsafe();
  auto existing = native_bindings_.find(*local_space_id);
  if (existing != native_bindings_.end() &&
      (existing->second.local_agent ||
       existing->second.product_space_id != product_space_id ||
       existing->second.profile_ref != profile_ref)) {
    return false;
  }
  // One product Space is bound at most once; profile_ref is no longer unique
  // because several Spaces of one profile share the profile.
  for (const auto& [bound_local_id, binding] : native_bindings_) {
    if (bound_local_id != *local_space_id &&
        binding.product_space_id == product_space_id) {
      return false;
    }
  }

  native_bindings_[*local_space_id] = NativeSpaceBinding{
      .local_space_id = *local_space_id,
      .product_space_id = std::move(product_space_id),
      .profile_ref = profile_ref,
      .channel_token = std::move(channel_token),
      .native_instance_id = native_instance_id_,
      .runtime_generation = runtime_generation,
  };
  PersistNativeSpaceBindings();
  return true;
}

bool SpaceBrowserService::BindProductSpaceForProfile(
    Profile* profile,
    std::string product_space_id,
    std::string channel_token,
    uint64_t runtime_generation) {
  if (!profile ||
      !SpaceControlLeaseRegistry::IsValidSpaceId(product_space_id) ||
      channel_token.empty() || channel_token.size() > 256 ||
      runtime_generation == 0) {
    return false;
  }
  const std::optional<std::string> local_space_id =
      registry_.GetSpaceForProfile(profile);
  if (!local_space_id || registry_.GetProfile(*local_space_id) != profile ||
      !registry_.Find(*local_space_id)) {
    return false;
  }
  const std::string profile_ref = profile->GetPath().AsUTF8Unsafe();
  auto existing = native_bindings_.find(*local_space_id);
  if (existing != native_bindings_.end() &&
      (existing->second.local_agent ||
       existing->second.product_space_id != product_space_id ||
       existing->second.profile_ref != profile_ref)) {
    return false;
  }
  for (const auto& [bound_local_id, binding] : native_bindings_) {
    if (bound_local_id != *local_space_id &&
        binding.product_space_id == product_space_id) {
      return false;
    }
  }
  native_bindings_[*local_space_id] = NativeSpaceBinding{
      .local_space_id = *local_space_id,
      .product_space_id = std::move(product_space_id),
      .profile_ref = profile_ref,
      .channel_token = std::move(channel_token),
      .native_instance_id = native_instance_id_,
      .runtime_generation = runtime_generation,
  };
  PersistNativeSpaceBindings();
  return true;
}

bool SpaceBrowserService::BindLocalAgentSpaceForWindow(
    BrowserWindowInterface* window,
    std::string channel_token) {
  if (!window || !window->GetProfile() || channel_token.empty()) {
    return false;
  }
  // A Space still waiting for its first window (a local Space of a shared
  // profile) took this one as a secondary window. The agent gets a Space of
  // its own instead: that one is the user's, and so are its name and its lease
  // history.
  if (!registry_.GiveWindowItsOwnSpace(window)) {
    return false;
  }
  const std::optional<std::string> space_id =
      registry_.GetSpaceForBrowserWindow(window);
  if (!space_id || native_bindings_.contains(*space_id) ||
      registry_.GetProfile(*space_id) != window->GetProfile()) {
    return false;
  }
  native_bindings_[*space_id] = NativeSpaceBinding{
      .local_space_id = *space_id,
      .product_space_id = *space_id,
      .profile_ref = window->GetProfile()->GetPath().AsUTF8Unsafe(),
      .channel_token = std::move(channel_token),
      .native_instance_id = native_instance_id_,
      .runtime_generation = 1,
      .local_agent = true,
  };
  return true;
}

void SpaceBrowserService::UnbindLocalAgentSpace(
    const std::string& local_space_id) {
  if (!IsLocalAgentSpace(local_space_id)) {
    return;
  }
  native_bindings_.erase(local_space_id);
  native_command_consumers_.erase(local_space_id);
  control_leases_.ClearForProfileShutdown(local_space_id);
}

void SpaceBrowserService::SetAgentOnlyCallback(AgentOnlyCallback callback) {
  agent_only_ = std::move(callback);
}

void SpaceBrowserService::SetAgentSpaceCallback(AgentOnlyCallback callback) {
  agent_space_ = std::move(callback);
}

void SpaceBrowserService::SetAgentRefusedCallback(
    AgentRefusedCallback callback) {
  agent_refused_ = std::move(callback);
}

void SpaceBrowserService::SetAgentDialogsCallback(
    AgentDialogsCallback callback) {
  agent_dialogs_ = std::move(callback);
}

void SpaceBrowserService::SetAgentTabClosingCallback(
    AgentTabClosingCallback callback) {
  agent_tab_closing_ = std::move(callback);
}

// static
content::JavaScriptDialogManager* SpaceBrowserService::AgentDialogManager(
    content::WebContents* contents) {
  GlobalFeatures* features =
      g_browser_process ? g_browser_process->GetFeatures() : nullptr;
  SpaceBrowserService* service =
      features ? features->space_browser_service() : nullptr;
  return service && service->agent_dialogs_ && contents
             ? service->agent_dialogs_.Run(contents)
             : nullptr;
}

// static
void SpaceBrowserService::ReportAgentTabClosing(content::WebContents* contents,
                                                bool by_script) {
  GlobalFeatures* features =
      g_browser_process ? g_browser_process->GetFeatures() : nullptr;
  SpaceBrowserService* service =
      features ? features->space_browser_service() : nullptr;
  if (service && service->agent_tab_closing_ && contents) {
    service->agent_tab_closing_.Run(contents, by_script);
  }
}

// static
bool SpaceBrowserService::IsAgentsPage(content::WebContents* contents) {
  return IsInUnseenAgentWindow(contents) || IsAgentHeldContents(contents) ||
         IsLeftInAgentSpace(contents);
}

// static
bool SpaceBrowserService::IsLeftInAgentSpace(content::WebContents* contents) {
  tabs::TabInterface* tab =
      contents ? tabs::TabInterface::MaybeGetFromContents(contents) : nullptr;
  BrowserWindowInterface* window =
      tab ? tab->GetBrowserWindowInterface() : nullptr;
  GlobalFeatures* features =
      g_browser_process ? g_browser_process->GetFeatures() : nullptr;
  SpaceBrowserService* service =
      features ? features->space_browser_service() : nullptr;
  return window && service && service->agent_space_ &&
         service->agent_space_.Run(window) &&
         local_agent::SecretHideList::IsLeftByAgent(contents);
}

// static
bool SpaceBrowserService::MayAgentPageOpenTab(content::WebContents* contents,
                                              bool user_gesture,
                                              const GURL& address) {
  tabs::TabInterface* tab =
      contents ? tabs::TabInterface::MaybeGetFromContents(contents) : nullptr;
  TabListInterface* tabs =
      tab && tab->GetBrowserWindowInterface()
          ? TabListInterface::From(tab->GetBrowserWindowInterface())
          : nullptr;
  const bool full = !tabs || tabs->GetTabCount() >= kMaxAgentTabs;
  if (user_gesture && !full) {
    return true;
  }
  ReportAgentRefusal(contents, user_gesture ? "too_many_tabs" : "new_tab",
                     /*main_navigation=*/false, address);
  return false;
}

// static
void SpaceBrowserService::ReportAgentRefusal(content::WebContents* contents,
                                             std::string_view reason,
                                             bool main_navigation,
                                             const GURL& address) {
  GlobalFeatures* features =
      g_browser_process ? g_browser_process->GetFeatures() : nullptr;
  SpaceBrowserService* service =
      features ? features->space_browser_service() : nullptr;
  if (service && service->agent_refused_ && contents) {
    service->agent_refused_.Run(contents, reason, main_navigation, address);
  }
}

bool SpaceBrowserService::IsAgentOnly(BrowserWindowInterface* window) const {
  return window && agent_only_ && agent_only_.Run(window);
}

bool SpaceBrowserService::IsHeldByLocalAgent(
    content::WebContents* contents) const {
  if (!contents) {
    return false;
  }
  // Also in a Space no one has looked at, whoever holds it by now: its pages
  // go on running after the agent has finished or left.
  if (tabs::TabInterface* tab =
          tabs::TabInterface::MaybeGetFromContents(contents);
      tab) {
    BrowserWindowInterface* window = tab->GetBrowserWindowInterface();
    if (IsAgentOnly(window)) {
      return true;
    }
    // Also off screen again after the person had a look and did not use the
    // page. On screen it is theirs to use: an address they type must load.
    if (window && window->GetWindow() && !window->GetWindow()->IsVisible() &&
        IsLeftInAgentSpace(contents)) {
      return true;
    }
  }
  const std::optional<std::string> space_id = GetSpaceForWebContents(contents);
  if (!space_id || !IsLocalAgentSpace(*space_id)) {
    return false;
  }
  const std::optional<SpaceControlLeaseRegistry::Lease> lease =
      control_leases_.GetLease(*space_id);
  return lease &&
         lease->holder == SpaceControlLeaseRegistry::Holder::kAgent &&
         lease->expires_at > base::Time::Now();
}

// static
bool SpaceBrowserService::IsAgentOnlyWindow(BrowserWindowInterface* window) {
  GlobalFeatures* features =
      g_browser_process ? g_browser_process->GetFeatures() : nullptr;
  SpaceBrowserService* service =
      features ? features->space_browser_service() : nullptr;
  return service && service->IsAgentOnly(window);
}

// static
bool SpaceBrowserService::IsAgentHeldContents(content::WebContents* contents) {
  GlobalFeatures* features =
      g_browser_process ? g_browser_process->GetFeatures() : nullptr;
  SpaceBrowserService* service =
      features ? features->space_browser_service() : nullptr;
  return service && service->IsHeldByLocalAgent(contents);
}

// static
bool SpaceBrowserService::IsAgentsSubmission(content::WebContents* contents) {
  return IsAgentHeldContents(contents) ||
         local_agent::SecretHideList::IsLeftByAgent(contents);
}

// static
bool SpaceBrowserService::IsInUnseenAgentWindow(
    content::WebContents* contents) {
  tabs::TabInterface* tab =
      contents ? tabs::TabInterface::MaybeGetFromContents(contents) : nullptr;
  BrowserWindowInterface* window =
      tab ? tab->GetBrowserWindowInterface() : nullptr;
  return window && window->GetWindow() && !window->GetWindow()->IsVisible() &&
         (IsAgentOnlyWindow(window) || IsLeftInAgentSpace(contents));
}

// static
bool SpaceBrowserService::WasOpenedHiddenWindow(
    BrowserWindowInterface* window) {
  GlobalFeatures* features =
      g_browser_process ? g_browser_process->GetFeatures() : nullptr;
  SpaceBrowserService* service =
      features ? features->space_browser_service() : nullptr;
  return service && service->window_switcher_ &&
         service->window_switcher_->WasOpenedHidden(window);
}

bool SpaceBrowserService::IsLocalAgentSpace(
    const std::string& local_space_id) const {
  const auto it = native_bindings_.find(local_space_id);
  return it != native_bindings_.end() && it->second.local_agent;
}

SpaceControlLeaseRegistry::ApplyResult
SpaceBrowserService::ApplyProductControlLease(Profile* profile,
                                              std::string_view product_space_id,
                                              std::string_view holder,
                                              std::string principal_id,
                                              uint64_t epoch,
                                              base::Time expires_at,
                                              uint64_t runtime_generation) {
  if (!profile) {
    return SpaceControlLeaseRegistry::ApplyResult::kInvalidLease;
  }
  // SP-05: resolve the local Space through the product binding, not through
  // the profile, so another Space window of the same profile cannot receive
  // this lease. Product Space ids are unique per native instance.
  const std::string profile_ref = profile->GetPath().AsUTF8Unsafe();
  std::optional<std::string> local_space_id;
  for (const auto& [bound_local_id, bound] : native_bindings_) {
    if (bound.product_space_id == product_space_id &&
        bound.profile_ref == profile_ref) {
      local_space_id = bound_local_id;
      break;
    }
  }
  if (!local_space_id) {
    return SpaceControlLeaseRegistry::ApplyResult::kInvalidLease;
  }
  const auto binding = GetNativeSpaceBinding(*local_space_id);
  if (!binding || binding->product_space_id != product_space_id ||
      binding->profile_ref != profile_ref ||
      binding->runtime_generation != runtime_generation ||
      registry_.GetProfile(*local_space_id) != profile) {
    return SpaceControlLeaseRegistry::ApplyResult::kStaleRuntimeGeneration;
  }
  SpaceControlLeaseRegistry::Holder native_holder;
  if (holder == "human") {
    native_holder = SpaceControlLeaseRegistry::Holder::kHuman;
  } else if (holder == "agent") {
    native_holder = SpaceControlLeaseRegistry::Holder::kAgent;
  } else if (holder == "unowned") {
    native_holder = SpaceControlLeaseRegistry::Holder::kUnowned;
  } else {
    return SpaceControlLeaseRegistry::ApplyResult::kInvalidLease;
  }
  return control_leases_.ApplyAuthoritativeLease({
      .space_id = *local_space_id,
      .holder = native_holder,
      .principal_id = std::move(principal_id),
      .epoch = epoch,
      .expires_at = expires_at,
      .runtime_generation = runtime_generation,
  });
}

void SpaceBrowserService::ClearProductControlLease(Profile* profile) {
  if (!profile) {
    return;
  }
  // Profile-level teardown clears every paired Space of the profile.
  const std::string profile_ref = profile->GetPath().AsUTF8Unsafe();
  std::vector<std::string> local_space_ids;
  for (const auto& [local_space_id, binding] : native_bindings_) {
    if (binding.profile_ref == profile_ref && !binding.local_agent) {
      local_space_ids.push_back(local_space_id);
    }
  }
  for (const std::string& local_space_id : local_space_ids) {
    control_leases_.ClearForProfileShutdown(local_space_id);
  }
}

void SpaceBrowserService::ClearProductControlLeaseForLocalSpace(
    std::string_view local_space_id) {
  const auto binding = native_bindings_.find(local_space_id);
  if (local_space_id.empty() || binding == native_bindings_.end() ||
      binding->second.local_agent) {
    return;
  }
  // Only this Space's lease is cleared; another Space window of the same
  // profile keeps its own lease.
  control_leases_.ClearForProfileShutdown(local_space_id);
}

std::optional<std::string> SpaceBrowserService::GetLocalSpaceForProfile(
    Profile* profile) const {
  const std::optional<std::string> local_space_id =
      registry_.GetSpaceForProfile(profile);
  if (!local_space_id || !local_space_id->starts_with("local-") ||
      GetLocalSpaceName(*local_space_id).empty()) {
    return std::nullopt;
  }
  return local_space_id;
}

std::optional<std::string> SpaceBrowserService::GetSpaceForWindow(
    BrowserWindowInterface* browser_window) const {
  // The registry resolves the window's own Space (SP-05): the canonical
  // window of its binding, never another Space window of the same profile.
  return registry_.GetSpaceForBrowserWindow(browser_window);
}

std::optional<std::string> SpaceBrowserService::GetLocalSpaceForWindow(
    BrowserWindowInterface* browser_window) const {
  const std::optional<std::string> space_id =
      registry_.GetSpaceForBrowserWindow(browser_window);
  if (!space_id || !space_id->starts_with("local-") ||
      GetLocalSpaceName(*space_id).empty()) {
    return std::nullopt;
  }
  return space_id;
}

BrowserWindowInterface* SpaceBrowserService::GetWindowForWebContents(
    content::WebContents* contents) const {
  GlobalBrowserCollection* collection = GlobalBrowserCollection::GetInstance();
  return contents && collection ? collection->FindBrowserWithTab(contents)
                                : nullptr;
}

std::optional<std::string> SpaceBrowserService::GetSpaceForWebContents(
    content::WebContents* contents) const {
  return GetSpaceForWindow(GetWindowForWebContents(contents));
}

std::optional<SpaceBrowserService::NativeSpaceBinding>
SpaceBrowserService::GetNativeSpaceBinding(
    std::string_view local_space_id) const {
  auto it = native_bindings_.find(local_space_id);
  return it == native_bindings_.end()
             ? std::nullopt
             : std::optional<NativeSpaceBinding>(it->second);
}

bool SpaceBrowserService::ClaimNativeCommandConsumer(
    std::string_view local_space_id,
    std::string consumer_id) {
  if (local_space_id.empty() || consumer_id.empty() ||
      !GetNativeSpaceBinding(local_space_id)) {
    return false;
  }
  auto [it, inserted] = native_command_consumers_.try_emplace(
      std::string(local_space_id), std::move(consumer_id));
  return inserted || it->second == consumer_id;
}

void SpaceBrowserService::ReleaseNativeCommandConsumer(
    std::string_view local_space_id,
    std::string_view consumer_id) {
  auto it = native_command_consumers_.find(local_space_id);
  if (it != native_command_consumers_.end() && it->second == consumer_id) {
    native_command_consumers_.erase(it);
  }
}

}  // namespace cloud_chrome::spaces
