// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/spaces/space_input_gate.h"

#include <optional>
#include <string>

#include "base/time/time.h"
#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"
#include "chrome/browser/cloud_chrome/spaces/space_registry.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"

namespace cloud_chrome::spaces {

SpaceInputGate::SpaceInputGate(const SpaceRegistry* registry,
                               const SpaceControlLeaseRegistry* leases)
    : registry_(registry), leases_(leases) {}

SpaceInputGate::~SpaceInputGate() = default;

SpaceInputGate::Decision SpaceInputGate::CheckHumanInput(
    BrowserWindowInterface* browser_window) const {
  if (!registry_ || !leases_ || !browser_window) {
    return Decision::kUnknownWindow;
  }

  std::optional<std::string> space_id =
      registry_->GetSpaceForBrowserWindow(browser_window);
  if (!space_id) {
    return Decision::kUnknownWindow;
  }

  const base::Time now = base::Time::Now();
  std::optional<SpaceControlLeaseRegistry::Lease> lease =
      leases_->GetLease(*space_id);
  if (!lease) {
    return Decision::kNoLease;
  }
  if (lease->expires_at <= now) {
    return Decision::kLeaseStale;
  }
  if (lease->holder == SpaceControlLeaseRegistry::Holder::kAgent) {
    return Decision::kAgentOwnsSpace;
  }
  if (lease->holder == SpaceControlLeaseRegistry::Holder::kUnowned) {
    return Decision::kNoLease;
  }
  return Decision::kAllowed;
}

SpaceInputGate::Decision SpaceInputGate::CheckAgentInput(
    BrowserWindowInterface* browser_window,
    std::string_view principal_id,
    uint64_t expected_epoch,
    uint64_t expected_runtime_generation) const {
  if (!registry_ || !leases_ || !browser_window) {
    return Decision::kUnknownWindow;
  }

  std::optional<std::string> space_id =
      registry_->GetSpaceForBrowserWindow(browser_window);
  if (!space_id) {
    return Decision::kUnknownWindow;
  }

  const base::Time now = base::Time::Now();
  std::optional<SpaceControlLeaseRegistry::Lease> lease =
      leases_->GetLease(*space_id);
  if (!lease) {
    return Decision::kNoLease;
  }

  switch (leases_->CheckCommand(*space_id, expected_epoch,
                                expected_runtime_generation, now)) {
    case SpaceControlLeaseRegistry::FenceResult::kAllowed:
      if (!leases_->IsCurrentPrincipal(*space_id, principal_id, now)) {
        return Decision::kNotAuthorized;
      }
      return lease->holder == SpaceControlLeaseRegistry::Holder::kAgent
                 ? Decision::kAllowed
                 : Decision::kNotAgentOwner;
    case SpaceControlLeaseRegistry::FenceResult::kNotAuthorized:
      return Decision::kNoLease;
    case SpaceControlLeaseRegistry::FenceResult::kLeaseStale:
      return Decision::kLeaseStale;
    case SpaceControlLeaseRegistry::FenceResult::kRuntimeReplaced:
      return Decision::kRuntimeReplaced;
  }
  return Decision::kNoLease;
}

}  // namespace cloud_chrome::spaces
