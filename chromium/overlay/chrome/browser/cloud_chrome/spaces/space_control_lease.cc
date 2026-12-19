// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"

#include <utility>

namespace cloud_chrome::spaces {

SpaceControlLeaseRegistry::SpaceControlLeaseRegistry() = default;

SpaceControlLeaseRegistry::~SpaceControlLeaseRegistry() {
  weak_ptr_factory_.InvalidateWeakPtrs();
}

base::CallbackListSubscription SpaceControlLeaseRegistry::RegisterOnChanged(
    ChangeCallback callback) {
  return change_callbacks_.Add(std::move(callback));
}

base::WeakPtr<SpaceControlLeaseRegistry>
SpaceControlLeaseRegistry::GetWeakPtr() {
  return weak_ptr_factory_.GetWeakPtr();
}

// static
bool SpaceControlLeaseRegistry::IsValidSpaceId(std::string_view space_id) {
  return !space_id.empty() && space_id.size() <= 128 &&
         space_id.find('\0') == std::string_view::npos;
}

// static
bool SpaceControlLeaseRegistry::IsValidLease(const Lease& lease) {
  if (!IsValidSpaceId(lease.space_id) || lease.epoch == 0 ||
      lease.expires_at.is_null()) {
    return false;
  }
  if (lease.holder != Holder::kUnowned && lease.principal_id.empty()) {
    return false;
  }
  return true;
}

// static
bool SpaceControlLeaseRegistry::AreEqual(const Lease& left,
                                          const Lease& right) {
  return left.space_id == right.space_id && left.holder == right.holder &&
         left.principal_id == right.principal_id &&
         left.epoch == right.epoch && left.expires_at == right.expires_at &&
         left.runtime_generation == right.runtime_generation;
}

SpaceControlLeaseRegistry::ApplyResult
SpaceControlLeaseRegistry::ApplyAuthoritativeLease(Lease lease) {
  if (!IsValidLease(lease)) {
    return ApplyResult::kInvalidLease;
  }

  State& state = states_[lease.space_id];
  if (lease.epoch < state.last_epoch) {
    return ApplyResult::kStaleEpoch;
  }
  if (lease.runtime_generation < state.last_runtime_generation) {
    return ApplyResult::kStaleRuntimeGeneration;
  }

  if (lease.epoch == state.last_epoch) {
    if (state.active_lease && AreEqual(*state.active_lease, lease)) {
      return ApplyResult::kIdempotent;
    }
    return state.active_lease ? ApplyResult::kEpochConflict
                              : ApplyResult::kStaleEpoch;
  }

  state.last_epoch = lease.epoch;
  state.last_runtime_generation = lease.runtime_generation;
  state.active_lease = std::move(lease);
  NotifyChanged();
  return ApplyResult::kApplied;
}

SpaceControlLeaseRegistry::FenceResult
SpaceControlLeaseRegistry::CheckCommand(
    std::string_view space_id,
    uint64_t expected_epoch,
    uint64_t expected_runtime_generation,
    base::Time now) const {
  auto it = states_.find(space_id);
  if (it == states_.end() || !it->second.active_lease ||
      it->second.active_lease->holder == Holder::kUnowned) {
    return FenceResult::kNotAuthorized;
  }

  const Lease& lease = *it->second.active_lease;
  if (lease.expires_at <= now) {
    return FenceResult::kLeaseStale;
  }
  if (expected_runtime_generation != lease.runtime_generation) {
    return FenceResult::kRuntimeReplaced;
  }
  if (expected_epoch != lease.epoch) {
    return FenceResult::kLeaseStale;
  }
  return FenceResult::kAllowed;
}

bool SpaceControlLeaseRegistry::IsCurrentPrincipal(
    std::string_view space_id,
    std::string_view principal_id,
    base::Time now) const {
  auto it = states_.find(space_id);
  if (it == states_.end() || !it->second.active_lease ||
      it->second.active_lease->holder == Holder::kUnowned ||
      it->second.active_lease->expires_at <= now) {
    return false;
  }
  return it->second.active_lease->principal_id == principal_id;
}

void SpaceControlLeaseRegistry::ClearForProfileShutdown(
    std::string_view space_id) {
  auto it = states_.find(space_id);
  if (it != states_.end()) {
    if (!it->second.active_lease) {
      return;
    }
    it->second.active_lease.reset();
    NotifyChanged();
  }
}

std::optional<SpaceControlLeaseRegistry::Lease>
SpaceControlLeaseRegistry::GetLease(std::string_view space_id) const {
  auto it = states_.find(space_id);
  if (it == states_.end() || !it->second.active_lease) {
    return std::nullopt;
  }
  return *it->second.active_lease;
}

void SpaceControlLeaseRegistry::NotifyChanged() {
  change_callbacks_.Notify();
}

}  // namespace cloud_chrome::spaces
