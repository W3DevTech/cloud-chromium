// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/command_bar_lease_policy.h"

#include <utility>

namespace cloud_chrome::command_bar {

namespace {

using Holder = spaces::SpaceControlLeaseRegistry::Holder;

// An unexpired lease with a real owner. Unowned and expired leases have no
// live authoritative owner.
bool HasLiveOwner(const CommandBarLeaseFacts& facts) {
  return facts.lease && facts.lease->holder != Holder::kUnowned &&
         facts.lease->expires_at > facts.now;
}

// Denies with `reason`.
CommandBarLeaseDecision Deny(CommandBarLeaseDecision decision,
                             CommandBarDisabledReason reason) {
  decision.allowed = false;
  decision.error = CommandBarErrorCode::kRowDisabled;
  decision.reason = reason;
  return decision;
}

// The strong check for kMoveTabToCloud. Unlike P1 it refuses when nobody
// authoritative holds the Space: moving a tab is a cloud effect, so it needs a
// live human lease, not merely the absence of an agent's.
CommandBarLeaseDecision EvaluateStrong(const CommandBarLeaseFacts& facts,
                                       CommandBarLeaseDecision decision) {
  if (!facts.binding) {
    return Deny(std::move(decision), CommandBarDisabledReason::kNotPaired);
  }
  if (!HasLiveOwner(facts)) {
    return Deny(std::move(decision), CommandBarDisabledReason::kLeaseExpired);
  }
  if (facts.lease->runtime_generation != facts.binding->runtime_generation) {
    return Deny(std::move(decision),
                CommandBarDisabledReason::kRuntimeReplaced);
  }
  if (facts.lease->holder == Holder::kAgent) {
    return Deny(std::move(decision), CommandBarDisabledReason::kAgentOwnsSpace);
  }
  if (facts.lease->principal_id.empty()) {
    return Deny(std::move(decision), CommandBarDisabledReason::kLeaseExpired);
  }
  decision.allowed = true;
  return decision;
}

}  // namespace

// static
bool CommandBarLeasePolicy::IsAgentControlled(
    const CommandBarLeaseFacts& facts) {
  return facts.binding && HasLiveOwner(facts) &&
         facts.lease->holder == Holder::kAgent &&
         facts.lease->runtime_generation == facts.binding->runtime_generation;
}

// static
bool CommandBarLeasePolicy::IsHumanControlled(
    const CommandBarLeaseFacts& facts) {
  return facts.binding && HasLiveOwner(facts) &&
         facts.lease->holder == Holder::kHuman &&
         facts.lease->runtime_generation == facts.binding->runtime_generation;
}

// static
CommandBarLeaseDecision CommandBarLeasePolicy::Evaluate(
    const CommandBarLeaseFacts& facts,
    CommandBarAction action) {
  CommandBarLeaseDecision decision;
  decision.can_offer_takeover = IsAgentControlled(facts);

  if (!facts.window_registered) {
    decision.error = CommandBarErrorCode::kWindowGone;
    return decision;
  }

  if (action == CommandBarAction::kMoveTabToCloud) {
    return EvaluateStrong(facts, std::move(decision));
  }

  // kSwitchOtherSpaceTab is evaluated against the TARGET Space's facts (the
  // caller passes them) with the same rules as a human effect in the current
  // Space: activating a tab in a Space an agent drives, or whose lease lapsed,
  // is not allowed from the bar. The bar's own window is checked separately
  // with kSwitchTab.
  const bool gated = action == CommandBarAction::kHumanEffect ||
                     action == CommandBarAction::kSwitchOtherSpaceTab;
  if (!gated || !facts.binding) {
    decision.allowed = true;
    return decision;
  }

  // An expired lease on a paired Space blocks (SpaceInputGate's kLeaseStale):
  // the lease is still the Space's authority record, and it lapsed without a
  // successor, so the bar does not guess who holds the Space. Tested before the
  // holder and the runtime generation, in that gate's order, so an expired
  // lease is reported as LEASE_EXPIRED whoever held it and at whatever
  // generation. No lease at all, or an unowned one that has not expired, is
  // kNoLease: nobody authoritative owns the Space and the bar stays usable.
  if (facts.lease && facts.lease->expires_at <= facts.now) {
    decision.error = CommandBarErrorCode::kRowDisabled;
    decision.reason = CommandBarDisabledReason::kLeaseExpired;
    return decision;
  }

  // An unowned lease reaches the native registry as holder kUnowned and is
  // treated like no lease. An unexpired lease of a different runtime
  // generation is checked before the holder so that a re-bind which overwrote
  // the binding without clearing the lease is reported as RUNTIME_REPLACED
  // even when the stale lease is an agent's.
  if (HasLiveOwner(facts)) {
    if (facts.lease->runtime_generation != facts.binding->runtime_generation) {
      decision.error = CommandBarErrorCode::kRowDisabled;
      decision.reason = CommandBarDisabledReason::kRuntimeReplaced;
      return decision;
    }
    if (facts.lease->holder == Holder::kAgent) {
      decision.error = CommandBarErrorCode::kRowDisabled;
      decision.reason = CommandBarDisabledReason::kAgentOwnsSpace;
      return decision;
    }
  }

  decision.allowed = true;
  return decision;
}

}  // namespace cloud_chrome::command_bar
