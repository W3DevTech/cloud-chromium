// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/sync/cloud_sync_account_source.h"

#include <string>

#include "base/files/file_path.h"
#include "chrome/browser/cloud_chrome/sync/cloud_tab_sync_model.h"
#include "chrome/common/pref_names.h"
#include "components/prefs/testing_pref_service.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::tab_sync {
namespace {

constexpr char kAda[] = "https://example.test/auth#ada";
constexpr char kBob[] = "https://example.test/auth#bob";

class ProfileSyncIdTest : public testing::Test {
 protected:
  ProfileSyncIdTest() {
    profile_prefs_.registry()->RegisterStringPref(
        prefs::kCloudChromeProfileSyncId, std::string());
    profile_prefs_.registry()->RegisterStringPref(
        prefs::kCloudChromeProfileSyncIdOwner, std::string());
    profile_prefs_.registry()->RegisterDictionaryPref(
        prefs::kCloudChromeProfileSyncIdsByAccount);
    RegisterSyncAccountLocalStatePrefs(local_state_.registry());
  }

  std::string Resolve(const std::string& subject, bool create) {
    return ResolveProfileSyncId(&profile_prefs_, &local_state_, path_, subject,
                                create);
  }

  TestingPrefServiceSimple profile_prefs_;
  TestingPrefServiceSimple local_state_;
  base::FilePath path_ = base::FilePath::FromUTF8Unsafe("/data/Profile 2");
};

TEST_F(ProfileSyncIdTest, AnIdIsMadeOnceAndKeptForTheAccount) {
  // Nothing is made without an account, or when not asked to.
  EXPECT_EQ("", Resolve("", /*create=*/true));
  EXPECT_EQ("", Resolve(kAda, /*create=*/false));
  EXPECT_TRUE(profile_prefs_.GetString(prefs::kCloudChromeProfileSyncId).empty());

  const std::string id = Resolve(kAda, /*create=*/true);
  EXPECT_TRUE(IsValidProfileSyncId(id));
  EXPECT_EQ(id, Resolve(kAda, /*create=*/true));
  EXPECT_EQ(id, Resolve(kAda, /*create=*/false));
  EXPECT_EQ(id, profile_prefs_.GetString(prefs::kCloudChromeProfileSyncId));
  EXPECT_EQ(kAda,
            profile_prefs_.GetString(prefs::kCloudChromeProfileSyncIdOwner));
  // With no account known, the current ID is still readable.
  EXPECT_EQ(id, Resolve("", /*create=*/false));
}

TEST_F(ProfileSyncIdTest, AnotherAccountGetsItsOwnIdAndSwitchingBackFindsTheFirst) {
  const std::string ada = Resolve(kAda, /*create=*/true);

  // Bob signs in on the same profile: not Ada's ID, which the server gives to
  // one account only.
  EXPECT_EQ("", Resolve(kBob, /*create=*/false));
  const std::string bob = Resolve(kBob, /*create=*/true);
  EXPECT_TRUE(IsValidProfileSyncId(bob));
  EXPECT_NE(ada, bob);
  EXPECT_EQ(kBob,
            profile_prefs_.GetString(prefs::kCloudChromeProfileSyncIdOwner));
  EXPECT_EQ(bob, profile_prefs_.GetString(prefs::kCloudChromeProfileSyncId));

  // Back to Ada: hers again, and Bob's is kept for later.
  EXPECT_EQ(ada, Resolve(kAda, /*create=*/false));
  EXPECT_EQ(bob, Resolve(kBob, /*create=*/false));
  EXPECT_EQ(ada, Resolve(kAda, /*create=*/true));
}

TEST_F(ProfileSyncIdTest, AnIdFromBeforeOwnersWereRecordedGoesToTheFirstAccount) {
  const std::string old_id = NewProfileSyncId();
  profile_prefs_.SetString(prefs::kCloudChromeProfileSyncId, old_id);
  EXPECT_EQ(old_id, Resolve(kAda, /*create=*/false));
  EXPECT_EQ(kAda,
            profile_prefs_.GetString(prefs::kCloudChromeProfileSyncIdOwner));
  EXPECT_NE(old_id, Resolve(kBob, /*create=*/true));
  EXPECT_EQ(old_id, Resolve(kAda, /*create=*/false));
}

TEST_F(ProfileSyncIdTest, AProfileCreatedFromTheAccountTakesItsPendingId) {
  const std::string chosen = NewProfileSyncId();
  BindPendingProfileSyncId(&local_state_, path_, kAda, chosen);

  // The sync engine starts before anything else could name the profile: the
  // first thing it asks for, with create on, is the chosen ID, not a new one.
  EXPECT_EQ(chosen, Resolve(kAda, /*create=*/true));
  EXPECT_EQ(chosen, profile_prefs_.GetString(prefs::kCloudChromeProfileSyncId));
  EXPECT_EQ(chosen, Resolve(kAda, /*create=*/true));
  // It was used up.
  EXPECT_TRUE(local_state_.GetDict("cloud_chrome.tab_sync.pending_profile_ids")
                  .empty());
}

TEST_F(ProfileSyncIdTest, APendingIdIsForItsAccountAndItsDirectoryOnly) {
  const std::string chosen = NewProfileSyncId();
  // Recorded for Ada; Bob is signed in when the profile starts.
  BindPendingProfileSyncId(&local_state_, path_, kAda, chosen);
  const std::string bob = Resolve(kBob, /*create=*/true);
  EXPECT_NE(chosen, bob);

  // A pending ID for a different directory does not apply here.
  const base::FilePath other = base::FilePath::FromUTF8Unsafe("/data/Profile 9");
  BindPendingProfileSyncId(&local_state_, other, kBob, NewProfileSyncId());
  EXPECT_EQ(bob, Resolve(kBob, /*create=*/true));

  // And a profile that already has an ID keeps it.
  ForgetPendingProfileSyncId(&local_state_, other);
  BindPendingProfileSyncId(&local_state_, path_, kBob, NewProfileSyncId());
  EXPECT_EQ(bob, Resolve(kBob, /*create=*/true));
}

TEST_F(ProfileSyncIdTest, ATakenIdIsReplacedForThatAccountOnly) {
  const std::string ada = Resolve(kAda, /*create=*/true);
  const std::string replaced = RotateProfileSyncId(&profile_prefs_, kAda);
  EXPECT_NE(ada, replaced);
  EXPECT_EQ(replaced, Resolve(kAda, /*create=*/false));
  // Another account's ID on this profile is not touched.
  const std::string bob = Resolve(kBob, /*create=*/true);
  EXPECT_EQ(replaced, Resolve(kAda, /*create=*/false));
  EXPECT_EQ(bob, Resolve(kBob, /*create=*/false));
}

TEST_F(ProfileSyncIdTest, ForgettingTheIdLeavesNoneUntilANewOneIsMade) {
  const std::string ada = Resolve(kAda, /*create=*/true);
  const std::string bob = Resolve(kBob, /*create=*/true);
  // Signing back in as Ada: Bob's ID is parked, Ada's is current again.
  EXPECT_EQ(ada, Resolve(kAda, /*create=*/false));
  ForgetProfileSyncId(&profile_prefs_, kAda);
  EXPECT_EQ(std::string(), Resolve(kAda, /*create=*/false));
  // The next time sync starts for Ada it gets an ID that was never used.
  const std::string fresh = Resolve(kAda, /*create=*/true);
  EXPECT_TRUE(IsValidProfileSyncId(fresh));
  EXPECT_NE(ada, fresh);
  EXPECT_NE(bob, fresh);
  // Bob's ID is untouched.
  EXPECT_EQ(bob, Resolve(kBob, /*create=*/false));
  // Forgetting for an account that holds none is harmless.
  ForgetProfileSyncId(&profile_prefs_, "someone-else");
  EXPECT_EQ(fresh, Resolve(kAda, /*create=*/false));
}

}  // namespace
}  // namespace cloud_chrome::tab_sync
