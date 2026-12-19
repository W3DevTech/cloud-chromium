// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_INPUT_GATE_H_
#define CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_INPUT_GATE_H_

#include <cstdint>
#include <string_view>

#include "base/memory/raw_ptr.h"

class BrowserWindowInterface;

namespace cloud_chrome::spaces {

class SpaceControlLeaseRegistry;
class SpaceRegistry;

// Resolves native input to a registered Space before applying the per-Space
// control lease. This is a policy seam for later event/widget integration; it
// does not itself install a global Chromium input hook.
class SpaceInputGate {
 public:
  enum class Decision {
    kAllowed,
    kUnknownWindow,
    kNoLease,
    kNotAuthorized,
    kAgentOwnsSpace,
    kNotAgentOwner,
    kLeaseStale,
    kRuntimeReplaced,
  };

  SpaceInputGate(const SpaceRegistry* registry,
                 const SpaceControlLeaseRegistry* leases);
  SpaceInputGate(const SpaceInputGate&) = delete;
  SpaceInputGate& operator=(const SpaceInputGate&) = delete;
  ~SpaceInputGate();

  Decision CheckHumanInput(BrowserWindowInterface* browser_window) const;
  Decision CheckAgentInput(BrowserWindowInterface* browser_window,
                           std::string_view principal_id,
                           uint64_t expected_epoch,
                           uint64_t expected_runtime_generation) const;

 private:
  raw_ptr<const SpaceRegistry> registry_;
  raw_ptr<const SpaceControlLeaseRegistry> leases_;
};

}  // namespace cloud_chrome::spaces

#endif  // CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_INPUT_GATE_H_
