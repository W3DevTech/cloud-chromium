// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// The list of own computers and pairing with one.

#include "chrome/browser/cloud_chrome/machines/machine_registry.h"

#include <array>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "base/memory/raw_ptr.h"

#include "base/base64.h"
#include "base/base64url.h"
#include "base/containers/span.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/strings/strcat.h"
#include "base/test/task_environment.h"
#include "base/test/test_future.h"
#include "base/values.h"
#include "chrome/browser/cloud_chrome/machines/fake_machine_transport_for_testing.h"
#include "chrome/browser/cloud_chrome/machines/machine_pairing.h"
#include "chrome/browser/cloud_chrome/machines/machine_wire.h"
#include "chrome/browser/cloud_chrome/machines/scoped_loopback_machines_for_testing.h"
#include "components/os_crypt/async/browser/os_crypt_async.h"
#include "components/os_crypt/async/browser/test_utils.h"
#include "components/os_crypt/async/common/encryptor.h"
#include "components/prefs/testing_pref_service.h"
#include "crypto/keypair.h"
#include "crypto/sign.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::machines {
namespace {

constexpr char kId[] = "Cd035sdTPUEZ0XNXfkS8MusxP_U1x2yVayD5_P21JB8";

std::string Link() {
  return base::StrCat(
      {"cloudchromium-pair:100.101.102.103:7843#K7QM4XPD.", kId});
}

struct Events : MachineRegistry::Observer {
  void OnMachinePaired(const std::string& id) override { ++paired; }
  void OnMachineRemoved(const std::string& id) override { ++removed; }
  void OnMachinesChanged() override { ++changed; }
  int paired = 0;
  int removed = 0;
  int changed = 0;
};

class MachineRegistryTest : public testing::Test {
 protected:
  void SetUp() override {
    MachineRegistry::RegisterLocalStatePrefs(prefs_.registry());
    Start(os_crypt_.get());
  }
  void TearDown() override { registry_->RemoveObserver(&events_); }

  void Start(os_crypt_async::OSCryptAsync* os_crypt) {
    if (registry_) {
      registry_->RemoveObserver(&events_);
    }
    registry_ = std::make_unique<MachineRegistry>(&prefs_, os_crypt,
                                                  machine_.Factory());
    registry_->AddObserver(&events_);
  }

  MachinePairing::OfferResult Offer(MachinePairing& pairing,
                                    const std::string& link) {
    base::test::TestFuture<MachinePairing::OfferResult> future;
    pairing.Start(link, future.GetCallback());
    return future.Take();
  }

  MachinePairing::Result Confirm(MachinePairing& pairing) {
    base::test::TestFuture<MachinePairing::Result> future;
    pairing.Confirm("Work laptop", future.GetCallback());
    return future.Take();
  }

  MachinePairing::Result Pair() {
    MachinePairing pairing(registry_.get());
    EXPECT_TRUE(Offer(pairing, Link()).has_value());
    return Confirm(pairing);
  }

  base::DictValue Redeemed() {
    return *base::JSONReader::ReadDict(machine_.Last("/pair/redeem")->body,
                                       base::JSON_PARSE_RFC);
  }

  base::test::TaskEnvironment environment_{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  ScopedLoopbackMachinesForTesting tailscale_;
  FakeMachine machine_;
  TestingPrefServiceSimple prefs_;
  std::unique_ptr<os_crypt_async::OSCryptAsync> os_crypt_ =
      os_crypt_async::GetTestOSCryptAsyncForTesting();
  Events events_;
  std::unique_ptr<MachineRegistry> registry_;
};

TEST_F(MachineRegistryTest, PairsFromALinkAndKeepsTheKeyEncrypted) {
  MachinePairing pairing(registry_.get());
  const MachinePairing::OfferResult offer = Offer(pairing, Link());
  ASSERT_TRUE(offer.has_value()) << offer.error();
  EXPECT_EQ(offer->name, "Studio Linux");
  EXPECT_EQ(offer->short_id, "Cd035sdT");
  EXPECT_FALSE(offer->known);
  // Nothing is paired before the person agrees.
  EXPECT_EQ(machine_.Count("/pair/redeem"), 0);
  EXPECT_TRUE(registry_->List().empty());

  ASSERT_TRUE(Confirm(pairing).has_value());
  EXPECT_EQ(events_.paired, 1);
  const std::vector<Machine> machines = registry_->List();
  ASSERT_EQ(machines.size(), 1u);
  EXPECT_EQ(machines[0].id, kId);
  EXPECT_EQ(machines[0].host, "100.101.102.103");
  EXPECT_EQ(machines[0].port, 7843);
  EXPECT_EQ(machines[0].device_id, "3f0f2a3e-7f0e-4c6b-9a53-0c6b1d9e2a11");

  const base::DictValue request = Redeemed();
  EXPECT_EQ(*request.FindString("code"), "K7QM-4XPD");
  EXPECT_EQ(*request.FindString("deviceName"), "Work laptop");

  // What is stored opens, with the key store, to the key whose public half was
  // sent, and is not that key itself.
  base::test::TestFuture<scoped_refptr<os_crypt_async::Encryptor>> encryptor;
  registry_->GetEncryptor(encryptor.GetCallback());
  std::string ciphertext;
  std::string seed;
  ASSERT_TRUE(
      base::Base64Decode(machines[0].encrypted_key, &ciphertext));
  ASSERT_TRUE(encryptor.Get()->DecryptString(ciphertext, &seed));
  ASSERT_EQ(seed.size(), 32u);
  EXPECT_EQ(ciphertext.find(seed), std::string::npos);
  const auto key = crypto::keypair::PrivateKey::FromEd25519PrivateKey(
      base::as_byte_span(seed).first<32>());
  const auto public_key = key.ToEd25519PublicKey();
  EXPECT_EQ(*request.FindString("devicePublicKey"), Base64Url(public_key));
  EXPECT_EQ(*request.FindString("signature"),
            Base64Url(crypto::sign::Sign(
                crypto::sign::ED25519, key,
                RedeemSigningMessage(kId, "K7QM4XPD",
                                     base::span(public_key).first<32>(),
                                     "Work laptop"))));
  const std::string stored =
      *base::WriteJson(prefs_.GetValue("cloud_chrome.machines"));
  EXPECT_EQ(stored.find("K7QM"), std::string::npos);
  EXPECT_EQ(stored.find(base::Base64Encode(seed)), std::string::npos);
}

TEST_F(MachineRegistryTest, PairingAgainKeepsTheKeyAndTheName) {
  ASSERT_TRUE(Pair().has_value());
  const std::string key = *Redeemed().FindString("devicePublicKey");
  registry_->Rename(kId, "  Attic  ");
  ASSERT_TRUE(Pair().has_value());
  EXPECT_EQ(*Redeemed().FindString("devicePublicKey"), key);
  ASSERT_EQ(registry_->List().size(), 1u);
  EXPECT_EQ(registry_->List()[0].name, "Attic");
}

TEST_F(MachineRegistryTest, SendsTheSameRequestAfterALostAnswer) {
  machine_.Next("/pair/redeem", -1, "");
  ASSERT_TRUE(Pair().has_value());
  std::vector<std::string> bodies;
  for (const FakeMachine::Sent& sent : machine_.sent) {
    if (sent.path == "/pair/redeem") {
      bodies.push_back(sent.body);
    }
  }
  ASSERT_EQ(bodies.size(), 2u);
  EXPECT_EQ(bodies[0], bodies[1]);
}

TEST_F(MachineRegistryTest, TakesOnlyADeviceIdOfTheContractsForm) {
  for (const char* body : {R"({"deviceId":""})", R"({"deviceId":"a\nb"})",
                           R"({"deviceId":"a\u0000b"})"}) {
    machine_.Next("/pair/redeem", 200, body);
    const MachinePairing::Result result = Pair();
    ASSERT_FALSE(result.has_value()) << body;
    EXPECT_EQ(result.error(), "Could not pair with Studio Linux.");
  }
  machine_.Next("/pair/redeem", 200,
                base::StrCat({R"({"deviceId":")", std::string(65, 'a'),
                              R"("})"}));
  EXPECT_FALSE(Pair().has_value());
  EXPECT_TRUE(registry_->List().empty());
}

TEST_F(MachineRegistryTest, ASecondConfirmLeavesTheFirstAlone) {
  MachinePairing pairing(registry_.get());
  ASSERT_TRUE(Offer(pairing, Link()).has_value());
  base::test::TestFuture<MachinePairing::Result> first;
  base::test::TestFuture<MachinePairing::Result> second;
  pairing.Confirm("Work laptop", first.GetCallback());
  pairing.Confirm("Work laptop", second.GetCallback());
  EXPECT_EQ(second.Get().error(), "Pairing is already under way.");
  EXPECT_TRUE(first.Get().has_value());
  environment_.RunUntilIdle();
  EXPECT_EQ(machine_.Count("/pair/redeem"), 1);
}

// The machine may have taken the code, and takes it again only for the same
// key.
TEST_F(MachineRegistryTest, PressingAgainAfterNoAnswerSendsTheSameRequest) {
  for (bool new_pairing : {false, true}) {
    machine_.sent.clear();
    for (int i = 0; i < 3; ++i) {
      machine_.Next("/pair/redeem", -1, "");
    }
    auto pairing = std::make_unique<MachinePairing>(registry_.get());
    ASSERT_TRUE(Offer(*pairing, Link()).has_value());
    ASSERT_FALSE(Confirm(*pairing).has_value());
    if (new_pairing) {
      pairing = std::make_unique<MachinePairing>(registry_.get());
      ASSERT_TRUE(Offer(*pairing, Link()).has_value());
    }
    // Lost again: still the same request, with all its tries.
    machine_.Next("/pair/redeem", -1, "");
    machine_.Next("/pair/redeem", -1, "");
    ASSERT_TRUE(Confirm(*pairing).has_value()) << new_pairing;
    std::set<std::string> bodies;
    for (const FakeMachine::Sent& sent : machine_.sent) {
      if (sent.path == "/pair/redeem") {
        bodies.insert(sent.body);
      }
    }
    EXPECT_EQ(machine_.Count("/pair/redeem"), 6) << new_pairing;
    EXPECT_EQ(bodies.size(), 1u) << new_pairing;
    base::test::TestFuture<bool> told;
    registry_->Remove(kId, told.GetCallback());
    ASSERT_TRUE(told.Get());
  }
}

TEST_F(MachineRegistryTest, ForgetsAnUnansweredRequestWithItsCode) {
  for (int i = 0; i < 3; ++i) {
    machine_.Next("/pair/redeem", -1, "");
  }
  ASSERT_FALSE(Pair().has_value());
  const std::string key = *Redeemed().FindString("devicePublicKey");
  environment_.FastForwardBy(base::Minutes(6));
  ASSERT_TRUE(Pair().has_value());
  EXPECT_NE(*Redeemed().FindString("devicePublicKey"), key);
}

// A settings page may drop what it was given when the list changes.
TEST_F(MachineRegistryTest, AnObserverMayTakeAwayWhatTheCallWasGiven) {
  struct Changes : MachineRegistry::Observer {
    void OnMachinePaired(const std::string& id) override { Change(); }
    void OnMachineRemoved(const std::string& id) override { Change(); }
    void Change() {
      if (given) {
        *given = "gone";
      }
    }
    raw_ptr<std::string> given = nullptr;
  } changes;
  struct Reads : MachineRegistry::Observer {
    void OnMachinePaired(const std::string& id) override { read = id; }
    void OnMachineRemoved(const std::string& id) override { read = id; }
    std::string read;
  } reads;
  ASSERT_TRUE(Pair().has_value());
  Machine machine = registry_->List()[0];
  registry_->AddObserver(&changes);
  registry_->AddObserver(&reads);
  changes.given = &machine.id;
  registry_->Save(machine);
  EXPECT_EQ(reads.read, kId);

  std::string id = kId;
  changes.given = &id;
  base::test::TestFuture<bool> told;
  registry_->Remove(id, told.GetCallback());
  EXPECT_EQ(reads.read, kId);
  EXPECT_TRUE(told.Get());
  registry_->RemoveObserver(&changes);
  registry_->RemoveObserver(&reads);
}

TEST_F(MachineRegistryTest, SaysThatALinkExpired) {
  machine_.Next("/pair/redeem", 403,
                R"({"errorCode":"PAIRING_CODE_INVALID"})");
  const MachinePairing::Result result = Pair();
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error(),
            "This link has expired. Get a new one on that computer: choose Add "
            "a browser under Settings > Machines, or run cloudchromium pair.");
  EXPECT_TRUE(registry_->List().empty());
}

TEST_F(MachineRegistryTest, RefusesWhatIsNotTheComputerOfTheLink) {
  machine_.other_key = true;
  MachinePairing pairing(registry_.get());
  const MachinePairing::OfferResult offer = Offer(pairing, Link());
  ASSERT_FALSE(offer.has_value());
  EXPECT_EQ(offer.error(),
            "This is not the computer the link is from. Get a new link on the "
            "computer you want to use.");

  MachinePairing not_a_link(registry_.get());
  EXPECT_EQ(Offer(not_a_link, "https://example.com").error(),
            "This is not a pairing link");
}

TEST_F(MachineRegistryTest, PairsNothingWithoutAKeyStore) {
  os_crypt_async::OSCryptAsync none({});
  Start(&none);
  const MachinePairing::Result result = Pair();
  ASSERT_FALSE(result.has_value());
  EXPECT_NE(result.error().find("no key store"), std::string::npos);
  EXPECT_EQ(machine_.Count("/pair/redeem"), 0);
  EXPECT_TRUE(registry_->List().empty());
}

TEST_F(MachineRegistryTest, RemovingForgetsAtOnceAndTellsTheMachine) {
  ASSERT_TRUE(Pair().has_value());
  base::test::TestFuture<bool> told;
  registry_->Remove(kId, told.GetCallback());
  EXPECT_TRUE(registry_->List().empty());
  EXPECT_EQ(events_.removed, 1);
  EXPECT_FALSE(registry_->CredentialsFor(kId));
  EXPECT_TRUE(told.Get());
  EXPECT_EQ(machine_.Count("/pair/leave"), 1);
}

TEST_F(MachineRegistryTest, SaysWhenTheMachineCouldNotBeTold) {
  ASSERT_TRUE(Pair().has_value());
  machine_.offline = true;
  base::test::TestFuture<bool> told;
  registry_->Remove(kId, told.GetCallback());
  EXPECT_FALSE(told.Get());
  EXPECT_TRUE(registry_->List().empty());
}

}  // namespace
}  // namespace cloud_chrome::machines
