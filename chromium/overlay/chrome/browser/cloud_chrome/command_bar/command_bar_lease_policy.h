// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_LEASE_POLICY_H_
#define CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_LEASE_POLICY_H_

#include <cstdint>
#include <optional>
#include <string>

#include "base/time/time.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_item.h"
#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"

namespace cloud_chrome::command_bar {

// Plain facts about the window's Space. A thin adapter fills this from
// SpaceRegistry, SpaceBrowserService native bindings and the lease registry;
// the policy itself reads nothing, so it is deterministic and unit testable.
struct CommandBarLeaseFacts {
  struct Binding {
    std::string product_space_id;
    std::string profile_ref;
    std::string native_instance_id;
    uint64_t runtime_generation = 0;
  };
  struct Lease {
    spaces::SpaceControlLeaseRegistry::Holder holder =
        spaces::SpaceControlLeaseRegistry::Holder::kUnowned;
    std::string principal_id;
    uint64_t epoch = 0;
    uint64_t runtime_generation = 0;
    base::Time expires_at;
  };

  // True when the window resolves to a Space through the registry as either
  // the canonical or a same-profile child window. An unregistered or
  // destroyed window is never treated as a plain local Space.
  bool window_registered = false;
  // Present only for a Space paired with a product Space.
  std::optional<Binding> binding;
  // Present only when the native lease registry holds a lease for the Space.
  std::optional<Lease> lease;
  base::Time now;
};

// What the bar is about to do. The policy is evaluated at render time (to set
// enabled/disabledReason) and again at execute time, after every asynchronous
// hop. Rendering may be stale; the effect never is.
enum class CommandBarAction {
  // A human effect that creates input in the current Space: opening a URL or
  // search suggestion, or a blank tab. Subject to policy P1.
  kHumanEffect,
  // Activating a tab of the current Space. Parity with a sidebar click; only
  // requires the window to still be a Space window.
  kSwitchTab,
  // ActivateSpace for a Space. Same parity; documented as a human effect that
  // can create and show a window in the target Space.
  kSwitchSpace,
  // CreateLocalSpace. Creation, no lease.
  kNewLocalSpace,
  // Opening the cloud viewer for a cloud Space's tab. Read-only navigation to
  // the viewer; it creates no input in the window's own Space, so only the
  // window registration is checked. The viewer enforces its own session,
  // epoch and generation fences.
  kOpenCloudViewer,
  // Activating a tab of ANOTHER Space (All Spaces scope): ActivateSpace for
  // that Space, then tab activation in its own window. Evaluated against the
  // TARGET Space's lease facts with the P1 rules: an agent-owned, expired or
  // runtime-replaced target refuses, a plain, unpaired or lease-less target
  // allows. The current Space's lease plays no part. The bar's own window is
  // checked separately with kSwitchTab. (Decided by the user; this replaces
  // the earlier sidebar-parity behavior of open item 16.)
  kSwitchOtherSpaceTab,
  // Move this tab to a Cloud Space, or resume that move. The STRONG check, the
  // same strength as the native ValidateCurrentHumanLease: the Space is paired
  // and a live lease exists whose holder is a human, whose principal is set,
  // and whose runtime generation equals the binding's. (The epoch and that the
  // principal is the signed-in subject are enforced by the MoveTabSource and
  // the server, which hold the session.) Neither P1 nor CheckHumanInput is
  // sufficient: no, unowned or expired leases are refused here.
  kMoveTabToCloud,
  // Controls that only narrow or end a move (cancel, back). Only the window
  // registration is checked: refusing them would trap the user in a move.
  kMoveControl,
};

struct CommandBarLeaseDecision {
  bool allowed = false;
  // kOk when allowed, kWindowGone for an unregistered window, kRowDisabled
  // for a lease denial.
  CommandBarErrorCode error = CommandBarErrorCode::kOk;
  // The stable row reason for a lease denial; kNone otherwise.
  CommandBarDisabledReason reason = CommandBarDisabledReason::kNone;
  // True when an unexpired agent lease at the binding's generation holds the
  // Space, i.e. a Take over row is meaningful.
  bool can_offer_takeover = false;
};

// Policy P1 (Step 1). Not an isolation boundary: omnibox navigation and page
// input on the same Space are not blocked by this check. It keeps the bar
// consistent with the existing page-input filter, and it deliberately does
// not use SpaceInputGate::CheckHumanInput, which cannot see runtime
// generation.
//
// For kHumanEffect:
//  1. Unregistered window -> WINDOW_GONE.
//  2. No binding -> allowed (plain local Space).
//  3. Binding, and no lease, or an unexpired unowned lease -> allowed (nobody
//     authoritative owns the Space; this is every paired Space after a
//     restart, since leases are memory-only).
//  3a. Binding and an EXPIRED lease (any holder, any generation) ->
//     LEASE_EXPIRED. This is SpaceInputGate's kLeaseStale, tested first like
//     that gate does. Decided by the user: a lapsed lease blocks bar effects.
//  4. Binding and an unexpired lease whose runtime generation differs from the
//     binding's -> RUNTIME_REPLACED.
//  5. Binding and an unexpired agent lease at the binding's generation ->
//     AGENT_OWNS_SPACE.
//  6. Binding and an unexpired human lease at the binding's generation ->
//     allowed.
// kSwitchOtherSpaceTab applies the same rules 1-6 to the TARGET Space's facts
// (supplied by the caller), not to the bar's own Space.
// For kMoveTabToCloud (the strong check):
//  1. Unregistered window -> WINDOW_GONE.
//  2. No binding -> NOT_PAIRED.
//  3. No lease, an unowned lease, an expired lease or a lease with no
//     principal -> LEASE_EXPIRED.
//  4. A live lease whose runtime generation differs from the binding's ->
//     RUNTIME_REPLACED.
//  5. A live agent lease at the binding's generation -> AGENT_OWNS_SPACE.
//  6. A live human lease with a principal at the binding's generation ->
//     allowed.
// Every other action only applies rule 1.
class CommandBarLeasePolicy {
 public:
  static CommandBarLeaseDecision Evaluate(const CommandBarLeaseFacts& facts,
                                          CommandBarAction action);

  // True when `facts` describe an unexpired lease held by an agent at the
  // binding's runtime generation.
  static bool IsAgentControlled(const CommandBarLeaseFacts& facts);
  // True when `facts` describe an unexpired lease held by a human at the
  // binding's runtime generation.
  static bool IsHumanControlled(const CommandBarLeaseFacts& facts);
};

}  // namespace cloud_chrome::command_bar

#endif  // CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_LEASE_POLICY_H_
