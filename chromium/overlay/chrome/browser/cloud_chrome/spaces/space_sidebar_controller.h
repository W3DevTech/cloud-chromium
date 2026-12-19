// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_SIDEBAR_CONTROLLER_H_
#define CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_SIDEBAR_CONTROLLER_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/callback_list.h"
#include "base/memory/weak_ptr.h"
#include "base/timer/timer.h"
#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"
#include "chrome/browser/cloud_chrome/spaces/space_registry.h"

class BrowserWindowInterface;
class Profile;

namespace cloud_chrome::spaces {

// Read-only presentation and selection state for a future Space sidebar. The
// controller only selects an existing Space binding; it never moves or
// inserts WebContents between profile-bound browser windows.
class SpaceSidebarController {
 public:
  enum class SelectionResult {
    kSelected,
    kUnknownSpace,
  };

  struct SpaceEntry {
    std::string space_id;
    std::string display_name;
    bool has_profile = false;
    bool has_browser_window = false;
    bool has_lease = false;
    SpaceControlLeaseRegistry::Holder lease_holder =
        SpaceControlLeaseRegistry::Holder::kUnowned;
    bool lease_active = false;
    bool lease_expired = false;
    bool selected = false;
  };

  using ChangeCallback = base::RepeatingClosure;
  using NameCallback =
      base::RepeatingCallback<std::string(std::string_view)>;

  SpaceSidebarController(SpaceRegistry* registry,
                         SpaceControlLeaseRegistry* control_leases,
                         NameCallback name_callback = NameCallback());
  SpaceSidebarController(const SpaceSidebarController&) = delete;
  SpaceSidebarController& operator=(const SpaceSidebarController&) = delete;
  ~SpaceSidebarController();

  base::WeakPtr<SpaceSidebarController> GetWeakPtr();

  [[nodiscard]] base::CallbackListSubscription RegisterOnChanged(
      ChangeCallback callback);

  // Entries are sorted by Space ID, matching SpaceRegistry's stable ordering.
  std::vector<SpaceEntry> GetSnapshot() const;

  SelectionResult SelectSpace(std::string_view space_id);
  // Synchronizes the indicator when the user returns via the OS window switcher.
  void SelectActivatedWindow(BrowserWindowInterface* window);
  void ClearSelection();

  std::optional<std::string> GetSelectedSpaceId() const;
  const SpaceRegistry::Binding* GetSelectedBinding() const;
  Profile* GetSelectedProfile() const;
  BrowserWindowInterface* GetSelectedBrowserWindow() const;

 private:
  void OnSourceChanged();
  void OnLeaseExpiry();
  void ScheduleLeaseExpiryNotification();
  void NotifyChanged();

  base::WeakPtr<SpaceRegistry> registry_;
  base::WeakPtr<SpaceControlLeaseRegistry> control_leases_;
  NameCallback name_callback_;
  base::CallbackListSubscription registry_subscription_;
  base::CallbackListSubscription lease_subscription_;
  base::RepeatingClosureList change_callbacks_;
  base::OneShotTimer lease_expiry_timer_;
  std::optional<std::string> selected_space_id_;
  base::WeakPtrFactory<SpaceSidebarController> weak_ptr_factory_{this};
};

}  // namespace cloud_chrome::spaces

#endif  // CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_SIDEBAR_CONTROLLER_H_
