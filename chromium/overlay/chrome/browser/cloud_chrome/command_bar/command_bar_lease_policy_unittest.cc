// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/command_bar_lease_policy.h"

#include "chrome/browser/cloud_chrome/command_bar/command_bar_item.h"
#include "chrome/browser/cloud_chrome/command_bar/fake_command_bar_environment.h"
#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::command_bar {

namespace {

using Holder = spaces::SpaceControlLeaseRegistry::Holder;

constexpr uint64_t kGeneration = 2;

// A paired, registered Space at runtime generation 2, "now" = t1000.
CommandBarLeaseFacts PairedFacts() {
  CommandBarLeaseFacts facts;
  facts.window_registered = true;
  facts.binding = CommandBarLeaseFacts::Binding{
      .product_space_id = "product-1",
      .profile_ref = "/profiles/space-a",
      .native_instance_id = "native-1",
      .runtime_generation = kGeneration,
  };
  facts.now = TestTime(1000);
  return facts;
}

void SetLease(CommandBarLeaseFacts& facts,
              Holder holder,
              uint64_t generation,
              base::Time expires_at) {
  facts.lease = CommandBarLeaseFacts::Lease{
      .holder = holder,
      .principal_id = "principal",
      .epoch = 1,
      .runtime_generation = generation,
      .expires_at = expires_at,
  };
}

CommandBarLeaseDecision HumanEffect(const CommandBarLeaseFacts& facts) {
  return CommandBarLeasePolicy::Evaluate(facts,
                                         CommandBarAction::kHumanEffect);
}

}  // namespace

// [P1] Rule 1: an unregistered window is never a plain local Space.
TEST(CommandBarLeasePolicyTest, UnregisteredWindowIsWindowGoneForEveryAction) {
  CommandBarLeaseFacts facts = PairedFacts();
  facts.window_registered = false;
  for (CommandBarAction action :
       {CommandBarAction::kHumanEffect, CommandBarAction::kSwitchTab,
        CommandBarAction::kSwitchSpace, CommandBarAction::kNewLocalSpace}) {
    const CommandBarLeaseDecision decision =
        CommandBarLeasePolicy::Evaluate(facts, action);
    EXPECT_FALSE(decision.allowed);
    EXPECT_EQ(decision.error, CommandBarErrorCode::kWindowGone);
    EXPECT_EQ(decision.reason, CommandBarDisabledReason::kNone);
  }
}

// [P1] Rule 2: no binding is a plain local Space, even with a stray lease.
TEST(CommandBarLeasePolicyTest, NeverPairedSpaceIsAllowed) {
  CommandBarLeaseFacts facts;
  facts.window_registered = true;
  facts.now = TestTime(1000);
  EXPECT_TRUE(HumanEffect(facts).allowed);

  SetLease(facts, Holder::kAgent, kGeneration, TestTime(2000));
  const CommandBarLeaseDecision decision = HumanEffect(facts);
  EXPECT_TRUE(decision.allowed);
  EXPECT_FALSE(decision.can_offer_takeover);
}

// [P1] Rule 3: no authoritative owner means nothing to defer to. This is the
// state of every paired Space after a restart (leases are memory-only), so it
// must stay usable.
TEST(CommandBarLeasePolicyTest, PairedSpaceWithNoLeaseOrAnUnownedLeaseIsAllowed) {
  CommandBarLeaseFacts facts = PairedFacts();
  EXPECT_TRUE(HumanEffect(facts).allowed);  // No lease.

  SetLease(facts, Holder::kUnowned, kGeneration, TestTime(2000));
  EXPECT_TRUE(HumanEffect(facts).allowed);
}

// [P1] Rule 3a (user decision): an expired lease (SpaceInputGate's
// kLeaseStale) on a paired Space BLOCKS bar effects, whoever held it.
TEST(CommandBarLeasePolicyTest, ExpiredLeaseOnAPairedSpaceBlocks) {
  for (Holder holder : {Holder::kAgent, Holder::kHuman, Holder::kUnowned}) {
    SCOPED_TRACE(static_cast<int>(holder));
    CommandBarLeaseFacts facts = PairedFacts();
    SetLease(facts, holder, kGeneration, TestTime(500));  // Expired at 1000.
    const CommandBarLeaseDecision decision = HumanEffect(facts);
    EXPECT_FALSE(decision.allowed);
    EXPECT_EQ(decision.error, CommandBarErrorCode::kRowDisabled);
    EXPECT_EQ(decision.reason, CommandBarDisabledReason::kLeaseExpired);
    // An expired agent lease is not a lease to take over.
    EXPECT_FALSE(decision.can_offer_takeover);
    EXPECT_FALSE(CommandBarLeasePolicy::IsAgentControlled(facts));
    EXPECT_FALSE(CommandBarLeasePolicy::IsHumanControlled(facts));
  }
}

// [P1] Expiry is tested before the runtime generation, in SpaceInputGate's
// order: an expired lease at a stale generation is LEASE_EXPIRED, not
// RUNTIME_REPLACED.
TEST(CommandBarLeasePolicyTest, ExpiredLeaseAtMismatchedGenerationIsExpired) {
  CommandBarLeaseFacts facts = PairedFacts();
  SetLease(facts, Holder::kAgent, kGeneration - 1, TestTime(500));
  const CommandBarLeaseDecision decision = HumanEffect(facts);
  EXPECT_FALSE(decision.allowed);
  EXPECT_EQ(decision.reason, CommandBarDisabledReason::kLeaseExpired);
}

// [P1] A lease expires exactly at expires_at, matching SpaceInputGate
// (`expires_at <= now` is stale): the lease is dead at expires_at itself, and
// one microsecond earlier it is still live.
TEST(CommandBarLeasePolicyTest, LeaseExpiringExactlyNowIsExpired) {
  CommandBarLeaseFacts facts = PairedFacts();
  SetLease(facts, Holder::kHuman, kGeneration, facts.now);
  EXPECT_FALSE(HumanEffect(facts).allowed);
  EXPECT_EQ(HumanEffect(facts).reason, CommandBarDisabledReason::kLeaseExpired);

  SetLease(facts, Holder::kHuman, kGeneration,
           facts.now + base::Microseconds(1));
  EXPECT_TRUE(HumanEffect(facts).allowed);
}

// [P1] The expiry rule applies to paired Spaces only: an unpaired local Space
// with a stray expired lease is a plain local Space.
TEST(CommandBarLeasePolicyTest, ExpiredLeaseOnAnUnpairedSpaceIsAllowed) {
  CommandBarLeaseFacts facts;
  facts.window_registered = true;
  facts.now = TestTime(1000);
  SetLease(facts, Holder::kAgent, kGeneration, TestTime(500));
  EXPECT_TRUE(HumanEffect(facts).allowed);
}

// [P1] Rule 5.
TEST(CommandBarLeasePolicyTest, UnexpiredAgentLeaseAtMatchingGenerationDenies) {
  CommandBarLeaseFacts facts = PairedFacts();
  SetLease(facts, Holder::kAgent, kGeneration, TestTime(2000));
  const CommandBarLeaseDecision decision = HumanEffect(facts);
  EXPECT_FALSE(decision.allowed);
  EXPECT_EQ(decision.error, CommandBarErrorCode::kRowDisabled);
  EXPECT_EQ(decision.reason, CommandBarDisabledReason::kAgentOwnsSpace);
  EXPECT_TRUE(decision.can_offer_takeover);
  EXPECT_TRUE(CommandBarLeasePolicy::IsAgentControlled(facts));
  EXPECT_FALSE(CommandBarLeasePolicy::IsHumanControlled(facts));
}

// [P1] Rule 6.
TEST(CommandBarLeasePolicyTest, UnexpiredHumanLeaseAtMatchingGenerationAllows) {
  CommandBarLeaseFacts facts = PairedFacts();
  SetLease(facts, Holder::kHuman, kGeneration, TestTime(2000));
  const CommandBarLeaseDecision decision = HumanEffect(facts);
  EXPECT_TRUE(decision.allowed);
  EXPECT_FALSE(decision.can_offer_takeover);
  EXPECT_TRUE(CommandBarLeasePolicy::IsHumanControlled(facts));
}

// [P1] Rule 4: the case SpaceInputGate::CheckHumanInput reports as kAllowed.
TEST(CommandBarLeasePolicyTest, UnexpiredLeaseAtOtherGenerationIsReplaced) {
  for (Holder holder : {Holder::kHuman, Holder::kAgent}) {
    for (uint64_t generation : {kGeneration - 1, kGeneration + 1}) {
      CommandBarLeaseFacts facts = PairedFacts();
      SetLease(facts, holder, generation, TestTime(2000));
      const CommandBarLeaseDecision decision = HumanEffect(facts);
      EXPECT_FALSE(decision.allowed);
      EXPECT_EQ(decision.error, CommandBarErrorCode::kRowDisabled);
      EXPECT_EQ(decision.reason, CommandBarDisabledReason::kRuntimeReplaced);
      // The agent does not hold the Space at the binding's generation, so a
      // Take over row would be wrong.
      EXPECT_FALSE(decision.can_offer_takeover);
      EXPECT_FALSE(CommandBarLeasePolicy::IsAgentControlled(facts));
      EXPECT_FALSE(CommandBarLeasePolicy::IsHumanControlled(facts));
    }
  }
}

// Activating a tab of ANOTHER Space consults the TARGET Space's facts with the
// P1 rules (user decision). The caller passes the target's facts.
CommandBarLeaseDecision OtherSpaceTab(const CommandBarLeaseFacts& target) {
  return CommandBarLeasePolicy::Evaluate(
      target, CommandBarAction::kSwitchOtherSpaceTab);
}

TEST(CommandBarLeasePolicyTest, OtherSpaceTabAllowedWithoutAnAuthoritativeOwner) {
  CommandBarLeaseFacts target;  // Plain, unpaired local Space.
  target.window_registered = true;
  target.now = TestTime(1000);
  EXPECT_TRUE(OtherSpaceTab(target).allowed);

  target = PairedFacts();  // Paired, no lease.
  EXPECT_TRUE(OtherSpaceTab(target).allowed);
  SetLease(target, Holder::kUnowned, kGeneration, TestTime(2000));
  EXPECT_TRUE(OtherSpaceTab(target).allowed);
  SetLease(target, Holder::kHuman, kGeneration, TestTime(2000));
  EXPECT_TRUE(OtherSpaceTab(target).allowed);
}

TEST(CommandBarLeasePolicyTest, OtherSpaceTabRefusedForAnAgentOwnedTarget) {
  CommandBarLeaseFacts target = PairedFacts();
  SetLease(target, Holder::kAgent, kGeneration, TestTime(2000));
  const CommandBarLeaseDecision decision = OtherSpaceTab(target);
  EXPECT_FALSE(decision.allowed);
  EXPECT_EQ(decision.error, CommandBarErrorCode::kRowDisabled);
  EXPECT_EQ(decision.reason, CommandBarDisabledReason::kAgentOwnsSpace);
}

TEST(CommandBarLeasePolicyTest, OtherSpaceTabRefusedForAStaleTarget) {
  for (Holder holder : {Holder::kAgent, Holder::kHuman}) {
    CommandBarLeaseFacts target = PairedFacts();
    SetLease(target, holder, kGeneration, TestTime(500));  // Expired.
    const CommandBarLeaseDecision decision = OtherSpaceTab(target);
    EXPECT_FALSE(decision.allowed);
    EXPECT_EQ(decision.error, CommandBarErrorCode::kRowDisabled);
    EXPECT_EQ(decision.reason, CommandBarDisabledReason::kLeaseExpired);
  }
}

TEST(CommandBarLeasePolicyTest, OtherSpaceTabRefusedForAReplacedTargetRuntime) {
  CommandBarLeaseFacts target = PairedFacts();
  SetLease(target, Holder::kHuman, kGeneration - 1, TestTime(2000));
  const CommandBarLeaseDecision decision = OtherSpaceTab(target);
  EXPECT_FALSE(decision.allowed);
  EXPECT_EQ(decision.reason, CommandBarDisabledReason::kRuntimeReplaced);
}

TEST(CommandBarLeasePolicyTest, OtherSpaceTabRefusedForAnUnregisteredTarget) {
  CommandBarLeaseFacts target = PairedFacts();
  target.window_registered = false;
  const CommandBarLeaseDecision decision = OtherSpaceTab(target);
  EXPECT_FALSE(decision.allowed);
  EXPECT_EQ(decision.error, CommandBarErrorCode::kWindowGone);
}

// Tab and Space switching and Space creation are parity actions: not
// lease-gated, so an agent-owned Space does not block them.
TEST(CommandBarLeasePolicyTest, NonHumanEffectActionsIgnoreLease) {
  CommandBarLeaseFacts facts = PairedFacts();
  SetLease(facts, Holder::kAgent, kGeneration, TestTime(2000));
  for (CommandBarAction action :
       {CommandBarAction::kSwitchTab, CommandBarAction::kSwitchSpace,
        CommandBarAction::kNewLocalSpace}) {
    EXPECT_TRUE(CommandBarLeasePolicy::Evaluate(facts, action).allowed);
  }
  SetLease(facts, Holder::kHuman, kGeneration + 1, TestTime(2000));
  EXPECT_TRUE(CommandBarLeasePolicy::Evaluate(facts,
                                              CommandBarAction::kSwitchTab)
                  .allowed);
}

// The disabledReason code table is the stable contract.
TEST(CommandBarItemTest, DisabledReasonCodesAreStable) {
  EXPECT_EQ(DisabledReasonCode(CommandBarDisabledReason::kNone), "");
  EXPECT_EQ(DisabledReasonCode(CommandBarDisabledReason::kAgentOwnsSpace),
            "AGENT_OWNS_SPACE");
  EXPECT_EQ(DisabledReasonCode(CommandBarDisabledReason::kRuntimeReplaced),
            "RUNTIME_REPLACED");
  EXPECT_EQ(DisabledReasonCode(CommandBarDisabledReason::kTakeoverUnavailable),
            "TAKEOVER_UNAVAILABLE");
  EXPECT_EQ(DisabledReasonCode(CommandBarDisabledReason::kSignInUnavailable),
            "SIGN_IN_UNAVAILABLE");
}

TEST(CommandBarItemTest, ErrorCodeNamesAreStable) {
  EXPECT_EQ(ErrorCodeName(CommandBarErrorCode::kOk), "OK");
  EXPECT_EQ(ErrorCodeName(CommandBarErrorCode::kInvalidItem), "INVALID_ITEM");
  EXPECT_EQ(ErrorCodeName(CommandBarErrorCode::kRowDisabled), "ROW_DISABLED");
  EXPECT_EQ(ErrorCodeName(CommandBarErrorCode::kWindowGone), "WINDOW_GONE");
  EXPECT_EQ(ErrorCodeName(CommandBarErrorCode::kTargetGone), "TARGET_GONE");
  EXPECT_EQ(ErrorCodeName(CommandBarErrorCode::kScopeUnavailable),
            "SCOPE_UNAVAILABLE");
  EXPECT_EQ(ErrorCodeName(CommandBarErrorCode::kBlockedUrl), "BLOCKED_URL");
}

}  // namespace cloud_chrome::command_bar
