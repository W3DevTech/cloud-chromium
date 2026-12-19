// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_CONTROL_LEASE_H_
#define CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_CONTROL_LEASE_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>

#include "base/callback_list.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"

namespace cloud_chrome::spaces {

// UI-thread-local fencing state for one browser runtime. The control plane is
// authoritative for authorization and takeover; this registry only applies
// validated lease snapshots and gates native commands.
class SpaceControlLeaseRegistry {
 public:
  enum class Holder {
    kHuman,
    kAgent,
    kUnowned,
  };

  struct Lease {
    std::string space_id;
    Holder holder = Holder::kUnowned;
    std::string principal_id;
    uint64_t epoch = 0;
    base::Time expires_at;
    uint64_t runtime_generation = 0;
  };

  enum class ApplyResult {
    kApplied,
    kIdempotent,
    kInvalidLease,
    kStaleEpoch,
    kStaleRuntimeGeneration,
    kEpochConflict,
  };

  enum class FenceResult {
    kAllowed,
    kNotAuthorized,
    kLeaseStale,
    kRuntimeReplaced,
  };

  SpaceControlLeaseRegistry();
  SpaceControlLeaseRegistry(const SpaceControlLeaseRegistry&) = delete;
  SpaceControlLeaseRegistry& operator=(const SpaceControlLeaseRegistry&) =
      delete;
  ~SpaceControlLeaseRegistry();

  using ChangeCallback = base::RepeatingClosure;

  [[nodiscard]] base::CallbackListSubscription RegisterOnChanged(
      ChangeCallback callback);

  base::WeakPtr<SpaceControlLeaseRegistry> GetWeakPtr();

  static bool IsValidSpaceId(std::string_view space_id);

  // Applies an authoritative control-plane snapshot. A repeated identical
  // snapshot is harmless; older epochs/generations and conflicting reuse of
  // an epoch are rejected before native state changes.
  ApplyResult ApplyAuthoritativeLease(Lease lease);

  // Checks a command immediately before its native effect. Expiry is checked
  // before runtime generation and epoch to match the wire contract.
  FenceResult CheckCommand(std::string_view space_id,
                           uint64_t expected_epoch,
                           uint64_t expected_runtime_generation,
                           base::Time now) const;

  bool IsCurrentPrincipal(std::string_view space_id,
                          std::string_view principal_id,
                          base::Time now) const;

  // Drops the active lease when its profile shuts down, while retaining the
  // last epoch/generation tombstone so the old snapshot cannot be restored.
  void ClearForProfileShutdown(std::string_view space_id);

  std::optional<Lease> GetLease(std::string_view space_id) const;

  // Includes retained tombstone state for Spaces whose profile has shut down.
  size_t size() const { return states_.size(); }

 private:
  struct State {
    std::optional<Lease> active_lease;
    uint64_t last_epoch = 0;
    uint64_t last_runtime_generation = 0;
  };

  static bool IsValidLease(const Lease& lease);
  static bool AreEqual(const Lease& left, const Lease& right);

  void NotifyChanged();

  std::map<std::string, State, std::less<>> states_;
  base::RepeatingClosureList change_callbacks_;
  base::WeakPtrFactory<SpaceControlLeaseRegistry> weak_ptr_factory_{this};
};

}  // namespace cloud_chrome::spaces

#endif  // CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_CONTROL_LEASE_H_
