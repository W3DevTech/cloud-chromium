// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_REGISTRY_H_
#define CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_REGISTRY_H_

#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/callback_list.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_multi_source_observation.h"
#include "base/scoped_observation.h"
#include "build/build_config.h"
#include "chrome/browser/profiles/profile_observer.h"
#include "chrome/browser/ui/browser_window/public/browser_collection_observer.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"

class BrowserWindowInterface;
class Profile;

namespace cloud_chrome::spaces {

class SpaceControlLeaseRegistry;
class SpaceInputEventHandler;
#if BUILDFLAG(IS_MAC)
class SpaceInputEventHandlerMac;
#endif

// Owns the native runtime bindings for product Spaces. A Space has one profile,
// one canonical browser window for sidebar selection, and any number of
// same-profile child windows. The profile pointer is only a runtime binding;
// the product Space identity remains independent of it.
class SpaceRegistry : public ProfileObserver, public BrowserCollectionObserver {
 public:
  enum class BindResult {
    kBound,
    kInvalidSpaceId,
    kNullProfile,
    kUnknownSpace,
    kSpaceAlreadyBound,
    kNullBrowserWindow,
    kWindowProfileMismatch,
    kWindowAlreadyBound,
  };

  struct Binding {
    raw_ptr<Profile> profile = nullptr;
    // The single canonical window used by the Space sidebar. Same-profile
    // child windows are tracked separately and never replace this selection.
    raw_ptr<BrowserWindowInterface> browser_window = nullptr;
    std::unique_ptr<base::CallbackListSubscription> browser_close_subscription;
#if BUILDFLAG(IS_LINUX)
    std::unique_ptr<SpaceInputEventHandler> input_event_handler;
#endif
#if BUILDFLAG(IS_MAC)
    std::unique_ptr<SpaceInputEventHandlerMac> mac_input_event_handler;
#endif
    struct ChildWindow {
      std::unique_ptr<base::CallbackListSubscription>
          browser_close_subscription;
#if BUILDFLAG(IS_LINUX)
      std::unique_ptr<SpaceInputEventHandler> input_event_handler;
#endif
#if BUILDFLAG(IS_MAC)
      std::unique_ptr<SpaceInputEventHandlerMac> mac_input_event_handler;
#endif
    };
    std::map<BrowserWindowInterface*, ChildWindow> child_windows;
  };

  explicit SpaceRegistry(SpaceControlLeaseRegistry* control_leases = nullptr);
  SpaceRegistry(const SpaceRegistry&) = delete;
  SpaceRegistry& operator=(const SpaceRegistry&) = delete;
  ~SpaceRegistry() override;

  base::WeakPtr<SpaceRegistry> GetWeakPtr();

  using ChangeCallback = base::RepeatingClosure;

  [[nodiscard]] base::CallbackListSubscription RegisterOnChanged(
      ChangeCallback callback);

  // Space IDs are opaque to native code, but must be non-empty and bounded so
  // they can safely cross the native boundary.
  static bool IsValidSpaceId(std::string_view space_id);

  // Binds a profile to a Space. Repeating the exact same binding is
  // idempotent. A profile may own several Spaces (SP-05: Spaces are keyed by
  // window, and one window per Space), each of which must resolve to its own
  // browser window.
  BindResult BindProfile(std::string space_id, Profile* profile);

  // Binds a profile-compatible browser window to an existing Space and
  // observes its close lifecycle. A closed window is removed from the binding
  // while the Space/profile identity remains registered.
  BindResult BindBrowserWindow(std::string_view space_id,
                               BrowserWindowInterface* browser_window);

  void UnbindBrowserWindow(BrowserWindowInterface* browser_window);
  // Gives a window that is only a secondary window of a Space a new
  // window-scoped Space. True when the window is now the main window of its
  // Space.
  bool GiveWindowItsOwnSpace(BrowserWindowInterface* browser_window);
  void RemoveSpace(std::string_view space_id);

  const Binding* Find(std::string_view space_id) const;
  Binding* Find(std::string_view space_id);
  Profile* GetProfile(std::string_view space_id) const;
  // The profile-level lookup: the first Space owned by `profile` (stable,
  // id-ordered). Profile-level features that cannot be scoped to one window
  // use it; prefer GetSpaceForBrowserWindow for anything Space-scoped.
  std::optional<std::string> GetSpaceForProfile(Profile* profile) const;
  // All Space ids owned by `profile` (SP-05: a profile can own many Spaces).
  std::vector<std::string> GetSpaceIdsForProfile(Profile* profile) const;
  BrowserWindowInterface* GetBrowserWindow(std::string_view space_id) const;
  std::optional<std::string> GetSpaceForBrowserWindow(
      BrowserWindowInterface* browser_window) const;
  std::vector<std::string> GetSpaceIds() const;
  size_t size() const { return bindings_.size(); }

  // ProfileObserver:
  void OnProfileWillBeDestroyed(Profile* profile) override;

  // BrowserCollectionObserver:
  void OnBrowserCreated(BrowserWindowInterface* browser) override;
  void OnBrowserClosed(BrowserWindowInterface* browser) override;

  // Starts watching browser windows and registers the ones already open. A
  // Space-layout window whose profile has no Space yet becomes a Space of its
  // own, so the first window of a fresh profile is a Space like any other.
  void ObserveBrowserWindows();

 private:
  void EnsureBrowserCollectionObservation();
  void AttachExistingWindows(Profile* profile);
  bool AttachChildBrowserWindow(std::string_view space_id,
                                BrowserWindowInterface* browser_window);
  bool DetachChildBrowserWindow(Binding* binding,
                                BrowserWindowInterface* browser_window);
  // SP-05: decides how a newly noticed window of an already-registered profile
  // becomes a Space. The logic lives in OnBrowserCreated: a Space-layout
  // window gets (or restores) its own Space id; any other window of the
  // profile stays a secondary window of the profile's first Space.
  // Restores the Space id persisted with `browser_window`'s session extra
  // data, or nullopt when it has none (or it is invalid).
  std::optional<std::string> RestoredSpaceIdForWindow(
      BrowserWindowInterface* browser_window) const;
  // Persists `space_id` with `browser_window`'s session extra data so session
  // restore can rebind the same Space id after a restart.
  void PersistSpaceIdForWindow(BrowserWindowInterface* browser_window,
                               std::string_view space_id);
  // Creates a fresh window-scoped Space id (`window-<uuid>`) and binds
  // `browser_window` to it without adopting the profile's other windows.
  Binding* CreateWindowBinding(BrowserWindowInterface* browser_window,
                               std::string space_id);
  bool IsSpaceWindowCandidate(BrowserWindowInterface* browser_window) const;
  // SP-05 review: the Space that owns the window which opened `browser_window`
  // (through the active tab's live opener chain), when it can be resolved.
  std::optional<std::string> OpenerSpaceIdForWindow(
      BrowserWindowInterface* browser_window) const;
  void OnBrowserDidClose(std::string space_id,
                         BrowserWindowInterface* browser_window);
  void NotifyChanged();

  std::map<std::string, Binding, std::less<>> bindings_;
  base::RepeatingClosureList change_callbacks_;
  raw_ptr<SpaceControlLeaseRegistry> control_leases_ = nullptr;
  base::ScopedMultiSourceObservation<Profile, ProfileObserver>
      observed_profiles_{this};
  base::ScopedObservation<GlobalBrowserCollection, BrowserCollectionObserver>
      browser_collection_observation_{this};
  base::WeakPtrFactory<SpaceRegistry> weak_ptr_factory_{this};
};

}  // namespace cloud_chrome::spaces

#endif  // CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_REGISTRY_H_
