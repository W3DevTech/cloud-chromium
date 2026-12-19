// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"

#include <string>
#include <utility>

#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::spaces {

namespace {

base::Time At(int64_t milliseconds) {
  return base::Time::FromMillisecondsSinceUnixEpoch(milliseconds);
}

SpaceControlLeaseRegistry::Lease MakeLease(
    std::string space_id,
    SpaceControlLeaseRegistry::Holder holder,
    std::string principal_id,
    uint64_t epoch,
    uint64_t runtime_generation,
    base::Time expires_at) {
  return {
      .space_id = std::move(space_id),
      .holder = holder,
      .principal_id = std::move(principal_id),
      .epoch = epoch,
      .expires_at = expires_at,
      .runtime_generation = runtime_generation,
  };
}

}  // namespace

TEST(SpaceControlLeaseRegistryTest, AppliesSnapshotsAndFencesTakeover) {
  SpaceControlLeaseRegistry leases;
  const base::Time now = At(1'000);
  const auto human = MakeLease("space-a", SpaceControlLeaseRegistry::Holder::kHuman,
                               "human-a", 1, 7, now + base::Seconds(10));

  EXPECT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease(human));
  EXPECT_EQ(SpaceControlLeaseRegistry::ApplyResult::kIdempotent,
            leases.ApplyAuthoritativeLease(human));
  EXPECT_EQ(SpaceControlLeaseRegistry::FenceResult::kAllowed,
            leases.CheckCommand("space-a", 1, 7, now));
  EXPECT_TRUE(leases.IsCurrentPrincipal("space-a", "human-a", now));
  EXPECT_FALSE(leases.IsCurrentPrincipal("space-a", "agent-a", now));

  const auto agent = MakeLease("space-a", SpaceControlLeaseRegistry::Holder::kAgent,
                               "agent-a", 2, 7, now + base::Seconds(10));
  EXPECT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease(agent));
  EXPECT_EQ(SpaceControlLeaseRegistry::FenceResult::kLeaseStale,
            leases.CheckCommand("space-a", 1, 7, now));
  EXPECT_EQ(SpaceControlLeaseRegistry::FenceResult::kAllowed,
            leases.CheckCommand("space-a", 2, 7, now));
  EXPECT_FALSE(leases.IsCurrentPrincipal("space-a", "human-a", now));
  EXPECT_TRUE(leases.IsCurrentPrincipal("space-a", "agent-a", now));
}

TEST(SpaceControlLeaseRegistryTest, ExpiryAndRuntimeGenerationAreFenced) {
  SpaceControlLeaseRegistry leases;
  const base::Time now = At(2'000);
  const auto first = MakeLease("space-a", SpaceControlLeaseRegistry::Holder::kAgent,
                               "agent-a", 4, 11, now + base::Seconds(1));
  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease(first));

  EXPECT_EQ(SpaceControlLeaseRegistry::FenceResult::kLeaseStale,
            leases.CheckCommand("space-a", 4, 11, now + base::Seconds(1)));

  const auto replacement = MakeLease(
      "space-a", SpaceControlLeaseRegistry::Holder::kAgent, "agent-a", 5, 12,
      now + base::Seconds(10));
  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease(replacement));
  EXPECT_EQ(SpaceControlLeaseRegistry::FenceResult::kRuntimeReplaced,
            leases.CheckCommand("space-a", 5, 11, now));
  EXPECT_EQ(SpaceControlLeaseRegistry::FenceResult::kAllowed,
            leases.CheckCommand("space-a", 5, 12, now));
}

TEST(SpaceControlLeaseRegistryTest,
     RejectsOutOfOrderSnapshotsAndPreservesTombstone) {
  SpaceControlLeaseRegistry leases;
  const base::Time now = At(3'000);
  const auto current = MakeLease("space-a", SpaceControlLeaseRegistry::Holder::kHuman,
                                 "human-a", 3, 5, now + base::Seconds(10));
  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease(current));

  EXPECT_EQ(SpaceControlLeaseRegistry::ApplyResult::kStaleEpoch,
            leases.ApplyAuthoritativeLease(MakeLease(
                "space-a", SpaceControlLeaseRegistry::Holder::kAgent, "agent-a",
                2, 6, now + base::Seconds(10))));
  EXPECT_EQ(SpaceControlLeaseRegistry::ApplyResult::kStaleRuntimeGeneration,
            leases.ApplyAuthoritativeLease(MakeLease(
                "space-a", SpaceControlLeaseRegistry::Holder::kAgent, "agent-a",
                4, 4, now + base::Seconds(10))));
  EXPECT_EQ(SpaceControlLeaseRegistry::ApplyResult::kEpochConflict,
            leases.ApplyAuthoritativeLease(MakeLease(
                "space-a", SpaceControlLeaseRegistry::Holder::kAgent, "agent-a",
                3, 5, now + base::Seconds(10))));

  leases.ClearForProfileShutdown("space-a");
  EXPECT_FALSE(leases.GetLease("space-a"));
  EXPECT_EQ(SpaceControlLeaseRegistry::FenceResult::kNotAuthorized,
            leases.CheckCommand("space-a", 3, 5, now));
  EXPECT_EQ(SpaceControlLeaseRegistry::ApplyResult::kStaleEpoch,
            leases.ApplyAuthoritativeLease(current));

  const auto next = MakeLease("space-a", SpaceControlLeaseRegistry::Holder::kHuman,
                              "human-a", 4, 5, now + base::Seconds(10));
  EXPECT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease(next));
}

TEST(SpaceControlLeaseRegistryTest,
     KeepsSpacesIndependentAndRejectsInvalidLeases) {
  SpaceControlLeaseRegistry leases;
  const base::Time now = At(4'000);
  EXPECT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease(MakeLease(
                "space-a", SpaceControlLeaseRegistry::Holder::kHuman, "human-a",
                1, 1, now + base::Seconds(10))));
  EXPECT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease(MakeLease(
                "space-b", SpaceControlLeaseRegistry::Holder::kAgent, "agent-b",
                1, 1, now + base::Seconds(10))));
  EXPECT_EQ(SpaceControlLeaseRegistry::FenceResult::kAllowed,
            leases.CheckCommand("space-a", 1, 1, now));
  EXPECT_EQ(SpaceControlLeaseRegistry::FenceResult::kAllowed,
            leases.CheckCommand("space-b", 1, 1, now));

  EXPECT_EQ(SpaceControlLeaseRegistry::ApplyResult::kInvalidLease,
            leases.ApplyAuthoritativeLease(MakeLease(
                "", SpaceControlLeaseRegistry::Holder::kHuman, "human-a", 1, 1,
                now + base::Seconds(10))));
  EXPECT_EQ(SpaceControlLeaseRegistry::ApplyResult::kInvalidLease,
            leases.ApplyAuthoritativeLease(MakeLease(
                "space-c", SpaceControlLeaseRegistry::Holder::kHuman, "", 1, 1,
                now + base::Seconds(10))));
  EXPECT_EQ(SpaceControlLeaseRegistry::ApplyResult::kInvalidLease,
            leases.ApplyAuthoritativeLease(MakeLease(
                std::string(129, 'x'), SpaceControlLeaseRegistry::Holder::kAgent,
                "agent-a", 1, 1, now + base::Seconds(10))));
}

}  // namespace cloud_chrome::spaces
