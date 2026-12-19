// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/analytics/analytics_consent.h"

#include <set>
#include <string>

#include "base/functional/bind.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_batch.h"
#include "components/prefs/pref_registry_simple.h"
#include "components/prefs/testing_pref_service.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::analytics {
namespace {

constexpr char kAnswered[] = "cloud_chrome.analytics.answered";
constexpr char kEnabled[] = "cloud_chrome.analytics.enabled";
constexpr char kId[] = "cloud_chrome.analytics.id";
constexpr char kLastVersion[] = "cloud_chrome.analytics.last_version";

class AnalyticsConsentTest : public testing::Test {
 protected:
  AnalyticsConsentTest() {
    AnalyticsConsent::RegisterPrefs(prefs_.registry());
    // Prefs the rest of the browser keeps next to these.
    prefs_.registry()->RegisterStringPref("cloud_chrome.install.id",
                                          "system-id-4711");
    prefs_.registry()->RegisterStringPref("cloud_chrome.install.token_encrypted",
                                          std::string());
  }

  TestingPrefServiceSimple prefs_;
};

TEST_F(AnalyticsConsentTest, EverythingIsOffUntilTheAnswerIsYes) {
  AnalyticsConsent consent(&prefs_);
  EXPECT_FALSE(consent.answered());
  EXPECT_FALSE(consent.enabled());
  EXPECT_TRUE(consent.id().empty());
  EXPECT_TRUE(consent.last_version().empty());
  // The same holds for a profile that exists since before this feature: the
  // prefs are simply absent.
  EXPECT_FALSE(prefs_.HasPrefPath(kEnabled) && prefs_.GetBoolean(kEnabled));
}

TEST_F(AnalyticsConsentTest, YesMakesARandomIdOnly) {
  AnalyticsConsent consent(&prefs_);
  consent.Enable();
  EXPECT_TRUE(consent.answered());
  EXPECT_TRUE(consent.enabled());
  EXPECT_TRUE(IsValidAnalyticsId(consent.id())) << consent.id();
  EXPECT_EQ(prefs_.GetString(kId), consent.id());
  // Not the system ID, and no pref of another feature was read or written.
  EXPECT_NE(consent.id(), prefs_.GetString("cloud_chrome.install.id"));
  EXPECT_EQ(prefs_.GetString("cloud_chrome.install.id"), "system-id-4711");
}

TEST_F(AnalyticsConsentTest, TheIdIsRandomAcrossConsents) {
  std::set<std::string> ids;
  for (int i = 0; i < 20; ++i) {
    AnalyticsConsent consent(&prefs_);
    consent.Enable();
    ids.insert(consent.id());
    consent.Disable();
  }
  EXPECT_EQ(ids.size(), 20u);
}

TEST_F(AnalyticsConsentTest, ANoDeletesTheIdAndAYesMakesANewOne) {
  AnalyticsConsent consent(&prefs_);
  consent.Enable();
  const std::string first = consent.id();
  consent.SetLastVersion("160.0.8195.45");
  ASSERT_FALSE(first.empty());
  ASSERT_EQ(consent.last_version(), "160.0.8195.45");

  consent.Disable();
  EXPECT_TRUE(consent.answered());
  EXPECT_FALSE(consent.enabled());
  EXPECT_TRUE(consent.id().empty());
  EXPECT_TRUE(consent.last_version().empty());
  // Deleted from the stored state, not only hidden.
  EXPECT_EQ(prefs_.GetString(kId), "");
  EXPECT_EQ(prefs_.GetString(kLastVersion), "");
  EXPECT_FALSE(prefs_.GetBoolean(kEnabled));

  consent.Enable();
  EXPECT_TRUE(consent.enabled());
  EXPECT_NE(consent.id(), first);
  EXPECT_NE(prefs_.GetString(kId), first);
  EXPECT_TRUE(consent.last_version().empty());
}

TEST_F(AnalyticsConsentTest, ANoIsRemembered) {
  {
    AnalyticsConsent consent(&prefs_);
    consent.Disable();
  }
  AnalyticsConsent again(&prefs_);
  EXPECT_TRUE(again.answered());
  EXPECT_FALSE(again.enabled());
}

TEST_F(AnalyticsConsentTest, YesWhileAlreadyYesKeepsTheId) {
  AnalyticsConsent consent(&prefs_);
  consent.Enable();
  const std::string id = consent.id();
  consent.Enable();
  EXPECT_EQ(consent.id(), id);
}

TEST_F(AnalyticsConsentTest, TheIdSurvivesARestartWhileEnabled) {
  std::string id;
  {
    AnalyticsConsent consent(&prefs_);
    consent.Enable();
    id = consent.id();
  }
  AnalyticsConsent restarted(&prefs_);
  EXPECT_TRUE(restarted.enabled());
  EXPECT_EQ(restarted.id(), id);
}

TEST_F(AnalyticsConsentTest, AYesWithoutAValidIdBecomesANo) {
  for (const char* bad : {"", "not-an-id", "0B9D4F58-3A1C-4E6B-9A52-6F1E7C8D2A30",
                          "system-id-4711"}) {
    prefs_.SetBoolean(kEnabled, true);
    prefs_.SetBoolean(kAnswered, true);
    prefs_.SetString(kId, bad);
    prefs_.SetString(kLastVersion, "160.0.8195.45");
    AnalyticsConsent consent(&prefs_);
    EXPECT_FALSE(consent.enabled()) << bad;
    EXPECT_TRUE(consent.id().empty()) << bad;
    EXPECT_EQ(prefs_.GetString(kId), "") << bad;
    EXPECT_EQ(prefs_.GetString(kLastVersion), "") << bad;
    EXPECT_FALSE(prefs_.GetBoolean(kEnabled)) << bad;
  }
}

TEST_F(AnalyticsConsentTest, AnIdWithoutAYesIsDeleted) {
  prefs_.SetBoolean(kEnabled, false);
  prefs_.SetString(kId, "0b9d4f58-3a1c-4e6b-9a52-6f1e7c8d2a30");
  prefs_.SetString(kLastVersion, "160.0.8195.45");
  AnalyticsConsent consent(&prefs_);
  EXPECT_FALSE(consent.enabled());
  EXPECT_EQ(prefs_.GetString(kId), "");
  EXPECT_EQ(prefs_.GetString(kLastVersion), "");
}

TEST_F(AnalyticsConsentTest, LastVersionIsKeptOnlyWhileEnabledAndOnlyIfAVersion) {
  AnalyticsConsent consent(&prefs_);
  consent.SetLastVersion("160.0.8195.45");
  EXPECT_EQ(prefs_.GetString(kLastVersion), "");  // not enabled
  consent.Enable();
  consent.SetLastVersion("alice@example.com");
  EXPECT_EQ(prefs_.GetString(kLastVersion), "");
  consent.SetLastVersion("160.0.8195.45");
  EXPECT_EQ(consent.last_version(), "160.0.8195.45");
}

TEST_F(AnalyticsConsentTest, AGeneratorThatMakesSomethingElseStaysOff) {
  AnalyticsConsent consent(
      &prefs_, base::BindRepeating([] { return std::string("system-id-4711"); }));
  consent.Enable();
  EXPECT_FALSE(consent.enabled());
  EXPECT_TRUE(consent.id().empty());
}

}  // namespace
}  // namespace cloud_chrome::analytics
