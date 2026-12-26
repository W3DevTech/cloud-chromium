// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/machines/paired_credentials.h"

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/base64.h"
#include "base/command_line.h"
#include "base/containers/span.h"
#include "base/functional/callback_helpers.h"
#include "base/json/json_reader.h"
#include "base/run_loop.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/test/scoped_command_line.h"
#include "base/test/task_environment.h"
#include "base/test/test_future.h"
#include "base/values.h"
#include "chrome/browser/cloud_chrome/machines/fake_machine_transport_for_testing.h"
#include "chrome/browser/cloud_chrome/machines/scoped_loopback_machines_for_testing.h"
#include "components/os_crypt/async/browser/os_crypt_async.h"
#include "components/os_crypt/async/browser/test_utils.h"
#include "components/os_crypt/async/common/encryptor.h"
#include "components/prefs/testing_pref_service.h"
#include "services/network/public/cpp/network_switches.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::machines {
namespace {

// The contract's test key and its signature of the example challenge.
constexpr char kSeedHex[] =
    "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";
constexpr char kSessionSignature[] =
    "eijUxlG6yxD30XhqvlE-iU1SB4AfvQm1WFqB3O_1w5ivKBEBPxoPQtMMHoKdoWwoidTGwxmT"
    "-x7AyxZxNEWUDQ";

class PairedCredentialsTest : public testing::Test {
 protected:
  void SetUp() override {
    MachineRegistry::RegisterLocalStatePrefs(prefs_.registry());
    registry_ = std::make_unique<MachineRegistry>(&prefs_, os_crypt_.get(),
                                                  machine_.Factory());
    base::test::TestFuture<scoped_refptr<os_crypt_async::Encryptor>> encryptor;
    registry_->GetEncryptor(encryptor.GetCallback());
    std::array<uint8_t, 32> seed;
    ASSERT_TRUE(base::HexStringToSpan(kSeedHex, seed));
    std::string ciphertext;
    ASSERT_TRUE(encryptor.Get()->EncryptString(
        std::string(base::as_string_view(seed)), &ciphertext));
    Machine machine;
    machine.id = machine_.id;
    machine.name = "Studio Linux";
    machine.host = "100.101.102.103";
    machine.port = 7843;
    machine.device_id = "3f0f2a3e-7f0e-4c6b-9a53-0c6b1d9e2a11";
    machine.encrypted_key = base::Base64Encode(ciphertext);
    registry_->Save(machine);
    credentials_ = registry_->CredentialsFor(machine_.id);
    ASSERT_TRUE(credentials_);
  }

  Credentials Get() {
    base::test::TestFuture<Credentials> future;
    credentials_->Get(future.GetCallback());
    return future.Take();
  }

  void Settle() { environment_.RunUntilIdle(); }

  base::test::TaskEnvironment environment_{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  ScopedLoopbackMachinesForTesting tailscale_;
  FakeMachine machine_;
  TestingPrefServiceSimple prefs_;
  std::unique_ptr<os_crypt_async::OSCryptAsync> os_crypt_ =
      os_crypt_async::GetTestOSCryptAsyncForTesting();
  std::unique_ptr<MachineRegistry> registry_;
  raw_ptr<PairedCredentials> credentials_ = nullptr;
};

TEST_F(PairedCredentialsTest, SignsInWithItsKey) {
  machine_.time_ms = 1000000;
  const Credentials credentials = Get();
  EXPECT_EQ(credentials.error, "");
  EXPECT_EQ(credentials.bearer, "token-1");
  EXPECT_EQ(credentials.origin.spec(), "https://100.101.102.103:7843/");
  ASSERT_EQ(machine_.sent.size(), 3u);
  EXPECT_EQ(machine_.sent[0].path, "/machine");
  EXPECT_EQ(machine_.sent[1].path, "/pair/challenge");
  EXPECT_EQ(machine_.sent[2].path, "/pair/session");
  EXPECT_EQ(machine_.sent[2].bearer, "");
  const std::optional<base::DictValue> body = base::JSONReader::ReadDict(
      machine_.sent[2].body, base::JSON_PARSE_RFC);
  ASSERT_TRUE(body);
  EXPECT_EQ(*body->FindString("signature"), kSessionSignature);
  EXPECT_EQ(credentials_->NowMs(), 1000000);
  EXPECT_GT(registry_->Find(machine_.id)->last_seen, 0);
}

TEST_F(PairedCredentialsTest, OneSignInForAllWhoAsk) {
  base::test::TestFuture<Credentials> first;
  base::test::TestFuture<Credentials> second;
  credentials_->Get(first.GetCallback());
  credentials_->Get(second.GetCallback());
  EXPECT_EQ(first.Get().bearer, "token-1");
  EXPECT_EQ(second.Get().bearer, "token-1");
  EXPECT_EQ(Get().bearer, "token-1");
  EXPECT_EQ(machine_.Count("/pair/session"), 1);
}

TEST_F(PairedCredentialsTest, RenewsAUsedBearerWithItself) {
  EXPECT_EQ(Get().bearer, "token-1");
  EXPECT_TRUE(credentials_->IsCurrent("token-1"));
  environment_.FastForwardBy(base::Minutes(50));
  EXPECT_EQ(machine_.Count("/pair/session"), 2);
  EXPECT_EQ(machine_.Last("/pair/session")->bearer, "token-1");
  // Only the challenge and the session: it answered within the hour.
  EXPECT_EQ(machine_.Count("/machine"), 1);
  // The same token, now good for another hour.
  environment_.FastForwardBy(base::Minutes(30));
  EXPECT_TRUE(credentials_->IsCurrent("token-1"));
}

TEST_F(PairedCredentialsTest, LetsAnUnusedBearerEnd) {
  EXPECT_EQ(Get().bearer, "token-1");
  // Used once since the sign-in, so renewed once; not used after that.
  environment_.FastForwardBy(base::Hours(3));
  EXPECT_LE(machine_.Count("/pair/session"), 2);
  EXPECT_FALSE(credentials_->IsCurrent("token-1"));
  EXPECT_EQ(Get().bearer, "token-2");
  EXPECT_EQ(machine_.Last("/pair/session")->bearer, "");
}

TEST_F(PairedCredentialsTest, KeepsTheBearerWhenARenewalGetsNoAnswer) {
  EXPECT_EQ(Get().bearer, "token-1");
  machine_.offline = true;
  environment_.FastForwardBy(base::Minutes(52));
  EXPECT_TRUE(credentials_->IsCurrent("token-1"));
  machine_.offline = false;
  environment_.FastForwardBy(base::Minutes(2));
  Settle();
  EXPECT_EQ(machine_.Last("/pair/session")->bearer, "token-1");
  environment_.FastForwardBy(base::Minutes(30));
  EXPECT_TRUE(credentials_->IsCurrent("token-1"));
}

TEST_F(PairedCredentialsTest, ARefusalDropsOnlyTheRefusedBearer) {
  EXPECT_EQ(Get().bearer, "token-1");
  credentials_->Refused("an older one");
  EXPECT_TRUE(credentials_->IsCurrent("token-1"));
  credentials_->Refused("token-1");
  EXPECT_FALSE(credentials_->IsCurrent("token-1"));
  EXPECT_EQ(Get().bearer, "token-2");
}

TEST_F(PairedCredentialsTest, AsksForAnotherChallengeOnce) {
  machine_.Next("/pair/session", 403, R"({"errorCode":"CHALLENGE_INVALID"})");
  EXPECT_EQ(Get().bearer, "token-1");
  EXPECT_EQ(machine_.Count("/pair/challenge"), 2);
}

TEST_F(PairedCredentialsTest, ARemovedDeviceStaysRemoved) {
  machine_.Next("/pair/challenge", 403, R"({"errorCode":"DEVICE_REMOVED"})");
  EXPECT_EQ(Get().error,
            "Studio Linux no longer accepts this browser. Get a new pairing "
            "link there and add it again.");
  EXPECT_TRUE(credentials_->removed_by_machine());
  const size_t requests = machine_.sent.size();
  EXPECT_NE(Get().error, "");
  EXPECT_EQ(machine_.sent.size(), requests);
}

TEST_F(PairedCredentialsTest, SaysWhyThereIsNoAnswer) {
  machine_.offline = true;
  EXPECT_EQ(Get().error,
            "Studio Linux is not answering. Check that it is awake and that "
            "Tailscale is on, on both computers.");
  machine_.offline = false;
  machine_.other_key = true;
  EXPECT_EQ(Get().error,
            "This is not the computer you paired with, so this browser stopped "
            "using it. If you replaced that computer, remove it here and pair "
            "again.");
  EXPECT_EQ(machine_.Count("/pair/session"), 0);
}

TEST_F(PairedCredentialsTest, SaysWhichSideNeedsAnUpdate) {
  machine_.protocol = 2;
  EXPECT_EQ(Get().error, "Update this browser to use Studio Linux.");
  machine_.protocol = 0;
  EXPECT_EQ(Get().error,
            "Studio Linux needs an update. Update CloudChromium there; on a "
            "computer without a screen, run cloudchromium update.");
  EXPECT_EQ(machine_.Count("/pair/challenge"), 0);
}

TEST_F(PairedCredentialsTest, SaysThatAnUnsafeReleaseNeedsAnUpdate) {
  using State = PairedCredentials::Health::State;
  machine_.update_required = true;
  // It is told, and nothing stops working.
  EXPECT_EQ(Get().error, "");
  EXPECT_EQ(credentials_->health().state, State::kNeedsUpdate);
  EXPECT_NE(credentials_->health().detail.find("no longer safe"),
            std::string::npos)
      << credentials_->health().detail;
  EXPECT_EQ(credentials_->UnavailableReason(), "");

  machine_.update_required = false;
  credentials_->Probe();
  Settle();
  EXPECT_EQ(credentials_->health().state, State::kConnected);
}

TEST_F(PairedCredentialsTest, AsksNothingWithTailscaleOff) {
  tailscale_.SetTailscaleOn(false);
  EXPECT_EQ(Get().error,
            "Tailscale is off on this computer. Turn it on, then try again.");
  EXPECT_TRUE(machine_.sent.empty());
}

TEST_F(PairedCredentialsTest, AnOlderReasonEndsWithTheNextAnswer) {
  using State = PairedCredentials::Health::State;
  const char* refused = R"({"errorCode":"CALLER_REFUSED"})";
  const auto expect_refused = [&] {
    machine_.Next("/pair/challenge", 403, refused);
    EXPECT_NE(Get().error, "");
    EXPECT_EQ(credentials_->health().state, State::kProblem);
    EXPECT_NE(credentials_->health().detail.find("does not accept this"),
              std::string::npos)
        << credentials_->health().detail;
  };

  tailscale_.SetTailscaleOn(false);
  EXPECT_NE(Get().error, "");
  EXPECT_EQ(credentials_->health().state, State::kTailscaleOff);
  tailscale_.SetTailscaleOn(true);
  expect_refused();

  machine_.protocol = 0;
  EXPECT_NE(Get().error, "");
  EXPECT_EQ(credentials_->health().state, State::kNeedsUpdate);
  machine_.protocol = 1;
  expect_refused();

  // Also what only a look, without a sign-in, finds out.
  tailscale_.SetTailscaleOn(false);
  EXPECT_NE(Get().error, "");
  tailscale_.SetTailscaleOn(true);
  credentials_->Probe();
  Settle();
  EXPECT_EQ(credentials_->health().state, State::kConnected)
      << credentials_->health().detail;
}

TEST_F(PairedCredentialsTest, RefusesSwitchesThatTurnCertificateChecksOff) {
  for (const char* name : {"ignore-certificate-errors",
                           network::switches::kIgnoreCertificateErrorsSPKIList}) {
    base::test::ScopedCommandLine command_line;
    command_line.GetProcessCommandLine()->AppendSwitch(name);
    EXPECT_NE(Get().error.find("certificate checks off"), std::string::npos)
        << name;
  }
  EXPECT_TRUE(machine_.sent.empty());
}

TEST_F(PairedCredentialsTest, LeavingSignsInWhenItHasTo) {
  base::test::TestFuture<bool> told;
  credentials_->Leave(told.GetCallback());
  EXPECT_TRUE(told.Get());
  EXPECT_EQ(machine_.Last("/pair/leave")->bearer, "token-1");
}

// It goes into an HTTP header, where a newline would stop the browser.
TEST_F(PairedCredentialsTest, TakesOnlyATokenOfTheContractsForm) {
  const std::string longest(256, 'a');
  for (const char* token :
       {R"("")", R"("a\nb")", R"("a\rb")", R"("a\u0000b")", R"("a b")",
        R"("a.b")", "7"}) {
    machine_.Next("/pair/session", 200,
                  base::StrCat({R"({"token":)", token,
                                R"(,"expiresInMs":3600000,"timeMs":0})"}));
    EXPECT_EQ(Get().error, "Could not sign in to Studio Linux.") << token;
  }
  machine_.Next("/pair/session", 200,
                base::StrCat({R"({"token":")", longest,
                              R"(a","expiresInMs":3600000,"timeMs":0})"}));
  EXPECT_EQ(Get().error, "Could not sign in to Studio Linux.");
  for (const char* lifetime : {"0", "-1", "3600001", "1e300", R"("1")"}) {
    machine_.Next("/pair/session", 200,
                  base::StrCat({R"({"token":"fine","expiresInMs":)", lifetime,
                                R"(,"timeMs":0})"}));
    EXPECT_EQ(Get().error, "Could not sign in to Studio Linux.") << lifetime;
  }
  machine_.Next("/pair/session", 200,
                base::StrCat({R"({"token":")", longest,
                              R"(","expiresInMs":3600000,"timeMs":0})"}));
  EXPECT_EQ(Get().bearer, longest);
}

// The machine keeps sessions in memory, so a restart forgets the bearer.
TEST_F(PairedCredentialsTest, LeavingSignsInAgainWhenTheBearerIsForgotten) {
  EXPECT_EQ(Get().bearer, "token-1");
  machine_.Next("/pair/leave", 403, R"({"errorCode":"NOT_AUTHORIZED"})");
  base::test::TestFuture<bool> told;
  credentials_->Leave(told.GetCallback());
  EXPECT_TRUE(told.Get());
  EXPECT_EQ(machine_.Count("/pair/leave"), 2);
  EXPECT_EQ(machine_.Last("/pair/leave")->bearer, "token-2");
}

TEST_F(PairedCredentialsTest, LeavingSignsInAgainOnlyOnce) {
  for (int i = 0; i < 2; ++i) {
    machine_.Next("/pair/leave", 403, R"({"errorCode":"NOT_AUTHORIZED"})");
  }
  base::test::TestFuture<bool> told;
  credentials_->Leave(told.GetCallback());
  EXPECT_FALSE(told.Get());
  EXPECT_EQ(machine_.Count("/pair/leave"), 2);
}

TEST_F(PairedCredentialsTest, ARemovalThatWillNotLastIsNotTold) {
  for (const char* body :
       {R"({"removed":true,"persisted":false})", R"({"removed":true})", ""}) {
    machine_.Next("/pair/leave", 200, body);
    base::test::TestFuture<bool> told;
    credentials_->Leave(told.GetCallback());
    EXPECT_FALSE(told.Get()) << body;
  }
}

TEST_F(PairedCredentialsTest, LastSeenIsWhenTheMachineAnswered) {
  EXPECT_EQ(Get().bearer, "token-1");
  EXPECT_TRUE(credentials_->IsCurrent("token-1"));
  const double seen = registry_->Find(machine_.id)->last_seen;
  machine_.offline = true;
  // Renewals fail while the bearer is still good.
  environment_.FastForwardBy(base::Minutes(55));
  EXPECT_GT(machine_.Count("/pair/challenge"), 1);
  EXPECT_TRUE(credentials_->IsCurrent("token-1"));
  EXPECT_EQ(registry_->Find(machine_.id)->last_seen, seen);
}

// A browser has 6 connections to a machine; the others stay free.
TEST_F(PairedCredentialsTest, HoldsOnlySomeRequestsOpenAtATime) {
  std::vector<base::ScopedClosureRunner> held;
  for (int i = 0; i < 4; ++i) {
    std::optional<base::ScopedClosureRunner> hold = credentials_->HoldLongPoll();
    ASSERT_TRUE(hold) << i;
    held.push_back(std::move(*hold));
  }
  EXPECT_FALSE(credentials_->HoldLongPoll());
  held.pop_back();
  EXPECT_TRUE(credentials_->HoldLongPoll());
}

}  // namespace
}  // namespace cloud_chrome::machines
