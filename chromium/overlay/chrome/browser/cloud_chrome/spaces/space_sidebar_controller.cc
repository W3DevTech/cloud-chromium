// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/spaces/space_sidebar_controller.h"

#include <utility>

#include "base/functional/bind.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"

namespace cloud_chrome::spaces {

SpaceSidebarController::SpaceSidebarController(
    SpaceRegistry* registry,
    SpaceControlLeaseRegistry* control_leases,
    NameCallback name_callback)
    : registry_(registry ? registry->GetWeakPtr() : nullptr),
      control_leases_(control_leases ? control_leases->GetWeakPtr() : nullptr),
      name_callback_(std::move(name_callback)) {
  if (registry) {
    registry_subscription_ = registry->RegisterOnChanged(
        base::BindRepeating(&SpaceSidebarController::OnSourceChanged,
                            weak_ptr_factory_.GetWeakPtr()));
  }
  if (control_leases) {
    lease_subscription_ = control_leases->RegisterOnChanged(
        base::BindRepeating(&SpaceSidebarController::OnSourceChanged,
                            weak_ptr_factory_.GetWeakPtr()));
  }
  ScheduleLeaseExpiryNotification();
}

SpaceSidebarController::~SpaceSidebarController() {
  weak_ptr_factory_.InvalidateWeakPtrs();
}

base::WeakPtr<SpaceSidebarController>
SpaceSidebarController::GetWeakPtr() {
  return weak_ptr_factory_.GetWeakPtr();
}

base::CallbackListSubscription SpaceSidebarController::RegisterOnChanged(
    ChangeCallback callback) {
  return change_callbacks_.Add(std::move(callback));
}

std::vector<SpaceSidebarController::SpaceEntry>
SpaceSidebarController::GetSnapshot() const {
  std::vector<SpaceEntry> snapshot;
  if (!registry_) {
    return snapshot;
  }

  const base::Time now = base::Time::Now();
  for (const std::string& space_id : registry_->GetSpaceIds()) {
    SpaceEntry entry;
    entry.space_id = space_id;
    if (name_callback_) {
      entry.display_name = name_callback_.Run(space_id);
    }
    entry.selected = selected_space_id_ == space_id;

    const SpaceRegistry::Binding* binding = registry_->Find(space_id);
    entry.has_profile = binding && binding->profile;
    entry.has_browser_window = binding && binding->browser_window;

    if (control_leases_) {
      std::optional<SpaceControlLeaseRegistry::Lease> lease =
          control_leases_->GetLease(space_id);
      if (lease) {
        entry.has_lease = true;
        entry.lease_holder = lease->holder;
        entry.lease_expired = lease->expires_at <= now;
        entry.lease_active = !entry.lease_expired &&
                             lease->holder !=
                                 SpaceControlLeaseRegistry::Holder::kUnowned;
      }
    }

    snapshot.push_back(std::move(entry));
  }
  return snapshot;
}

SpaceSidebarController::SelectionResult
SpaceSidebarController::SelectSpace(std::string_view space_id) {
  if (!registry_ || !registry_->Find(space_id)) {
    return SelectionResult::kUnknownSpace;
  }

  if (selected_space_id_ == space_id) {
    return SelectionResult::kSelected;
  }

  selected_space_id_ = std::string(space_id);
  NotifyChanged();
  return SelectionResult::kSelected;
}

void SpaceSidebarController::SelectActivatedWindow(
    BrowserWindowInterface* window) {
  if (registry_ && window) {
    if (auto id = registry_->GetSpaceForBrowserWindow(window)) {
      SelectSpace(*id);
    }
  }
}

void SpaceSidebarController::ClearSelection() {
  if (!selected_space_id_) {
    return;
  }
  selected_space_id_.reset();
  NotifyChanged();
}

std::optional<std::string> SpaceSidebarController::GetSelectedSpaceId() const {
  return selected_space_id_;
}

const SpaceRegistry::Binding*
SpaceSidebarController::GetSelectedBinding() const {
  if (!registry_ || !selected_space_id_) {
    return nullptr;
  }
  return registry_->Find(*selected_space_id_);
}

Profile* SpaceSidebarController::GetSelectedProfile() const {
  const SpaceRegistry::Binding* binding = GetSelectedBinding();
  return binding ? binding->profile.get() : nullptr;
}

BrowserWindowInterface*
SpaceSidebarController::GetSelectedBrowserWindow() const {
  const SpaceRegistry::Binding* binding = GetSelectedBinding();
  return binding ? binding->browser_window.get() : nullptr;
}

void SpaceSidebarController::OnSourceChanged() {
  if (selected_space_id_ &&
      (!registry_ || !registry_->Find(*selected_space_id_))) {
    selected_space_id_.reset();
  }
  ScheduleLeaseExpiryNotification();
  NotifyChanged();
}

void SpaceSidebarController::OnLeaseExpiry() {
  // Re-arm before notifying observers so a callback that destroys this
  // controller cannot leave a use-after-free on the return path.
  ScheduleLeaseExpiryNotification();
  NotifyChanged();
}

void SpaceSidebarController::ScheduleLeaseExpiryNotification() {
  if (!registry_ || !control_leases_) {
    lease_expiry_timer_.Stop();
    return;
  }

  const base::Time now = base::Time::Now();
  std::optional<base::Time> next_expiry;
  for (const std::string& space_id : registry_->GetSpaceIds()) {
    std::optional<SpaceControlLeaseRegistry::Lease> lease =
        control_leases_->GetLease(space_id);
    if (!lease || lease->expires_at <= now ||
        (next_expiry && lease->expires_at >= *next_expiry)) {
      continue;
    }
    next_expiry = lease->expires_at;
  }

  if (!next_expiry) {
    lease_expiry_timer_.Stop();
    return;
  }

  lease_expiry_timer_.Start(
      FROM_HERE, *next_expiry - now,
      base::BindOnce(&SpaceSidebarController::OnLeaseExpiry,
                     weak_ptr_factory_.GetWeakPtr()));
}

void SpaceSidebarController::NotifyChanged() {
  change_callbacks_.Notify();
}

}  // namespace cloud_chrome::spaces
