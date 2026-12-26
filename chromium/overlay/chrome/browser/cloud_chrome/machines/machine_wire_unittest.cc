// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Against test_data/machine-v1.json, the vectors the contract and the machine
// are tested with too.

#include "chrome/browser/cloud_chrome/machines/machine_wire.h"

#include <array>
#include <string>

#include "base/base64.h"
#include "base/base_paths.h"
#include "base/containers/span.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/json/json_reader.h"
#include "base/path_service.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversion_utils.h"
#include "base/test/task_environment.h"
#include "base/values.h"
#include "chrome/browser/cloud_chrome/machines/scoped_loopback_machines_for_testing.h"
#include "crypto/hash.h"
#include "crypto/keypair.h"
#include "crypto/sign.h"
#include "net/cert/x509_certificate.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::machines {
namespace {

class MachineWireTest : public testing::Test {
 protected:
  void SetUp() override {
    base::FilePath root;
    ASSERT_TRUE(
        base::PathService::Get(base::DIR_SRC_TEST_DATA_ROOT, &root));
    std::string json;
    ASSERT_TRUE(base::ReadFileToString(
        root.AppendASCII("chrome/browser/cloud_chrome/machines/test_data/"
                         "machine-v1.json"),
        &json));
    std::optional<base::DictValue> parsed =
        base::JSONReader::ReadDict(json, base::JSON_PARSE_RFC);
    ASSERT_TRUE(parsed);
    vectors_ = std::move(*parsed);
  }

  const base::DictValue& Dict(const char* key) {
    return *vectors_.FindDict(key);
  }
  const base::ListValue& List(const char* key) {
    return *vectors_.FindList(key);
  }
  std::string String(const char* dict, const char* key) {
    return *Dict(dict).FindString(key);
  }

  base::DictValue vectors_;
};

std::array<uint8_t, 32> Seed(const std::string& hex) {
  std::array<uint8_t, 32> seed;
  EXPECT_TRUE(base::HexStringToSpan(hex, seed));
  return seed;
}

TEST_F(MachineWireTest, Versions) {
  EXPECT_EQ(vectors_.FindInt("protocol"), kMaxProtocol);
  EXPECT_EQ(vectors_.FindInt("viewerProtocol"), kViewerStreamProtocol);
  EXPECT_EQ(*vectors_.FindString("codeAlphabet"), kCodeAlphabet);
  EXPECT_EQ(vectors_.FindInt("codeLength"), static_cast<int>(kCodeLength));
}

TEST_F(MachineWireTest, Codes) {
  for (const base::Value& value : List("codes")) {
    const base::DictValue& code = value.GetDict();
    const std::string& input = *code.FindString("input");
    SCOPED_TRACE(input);
    const std::string* normalized = code.FindString("normalized");
    const std::optional<std::string> result = NormalizePairingCode(input);
    ASSERT_EQ(result.has_value(), !!normalized);
    if (normalized) {
      EXPECT_EQ(*result, *normalized);
      EXPECT_EQ(base::HexEncodeLower(crypto::hash::Sha256(*result)),
                *code.FindString("sha256Hex"));
    }
  }
}

TEST_F(MachineWireTest, Names) {
  for (const base::Value& value : List("names")) {
    const base::DictValue& name = value.GetDict();
    const std::string& input = *name.FindString("input");
    SCOPED_TRACE(input);
    EXPECT_EQ(SanitizeMachineName(input), *name.FindString("sanitized"));
  }
}

TEST_F(MachineWireTest, ForbiddenNameCodePoints) {
  for (const base::Value& value : List("forbiddenNameCodePoints")) {
    const std::string& range = value.GetString();
    const size_t dash = range.find('-');
    uint32_t first = 0;
    uint32_t last = 0;
    ASSERT_TRUE(base::HexStringToUInt(range.substr(0, dash), &first));
    last = first;
    if (dash != std::string::npos) {
      ASSERT_TRUE(base::HexStringToUInt(range.substr(dash + 1), &last));
    }
    for (uint32_t point = first; point <= last; ++point) {
      if (point >= 0xD800 && point <= 0xDFFF) {
        continue;  // No UTF-8 form.
      }
      std::string input = "a";
      base::WriteUnicodeCharacter(point, &input);
      input += "b";
      EXPECT_EQ(SanitizeMachineName(input), "ab") << std::hex << point;
    }
  }
}

TEST_F(MachineWireTest, Links) {
  for (const base::Value& value : List("links")) {
    const base::DictValue& link = value.GetDict();
    const std::string& input = *link.FindString("link");
    SCOPED_TRACE(input);
    const base::DictValue* parsed = link.FindDict("parsed");
    const std::optional<PairingLink> result = ParsePairingLink(input);
    ASSERT_EQ(result.has_value(), !!parsed);
    if (parsed) {
      EXPECT_EQ(result->host, *parsed->FindString("host"));
      EXPECT_EQ(result->port, parsed->FindInt("port"));
      EXPECT_EQ(result->code, *parsed->FindString("code"));
      EXPECT_EQ(result->machine_id, *parsed->FindString("machineId"));
    }
  }
}

TEST_F(MachineWireTest, OnlyTailscaleAddressesExceptInTestCode) {
  EXPECT_TRUE(IsAllowedMachineHost("100.101.102.103"));
  EXPECT_FALSE(IsAllowedMachineHost("127.0.0.1"));
  EXPECT_FALSE(IsAllowedMachineHost("192.168.1.2"));
  EXPECT_FALSE(IsAllowedMachineHost("::1"));
  EXPECT_FALSE(IsAllowedMachineHost("studio.local"));
  {
    ScopedLoopbackMachinesForTesting loopback;
    EXPECT_TRUE(IsAllowedMachineHost("127.0.0.1"));
    EXPECT_FALSE(IsAllowedMachineHost("127.0.0.2"));
    EXPECT_FALSE(IsAllowedMachineHost("192.168.1.2"));
  }
  EXPECT_FALSE(IsAllowedMachineHost("127.0.0.1"));
}

TEST_F(MachineWireTest, MachineId) {
  std::optional<std::vector<uint8_t>> spki =
      base::Base64Decode(String("machine", "spkiDerBase64"));
  ASSERT_TRUE(spki);
  EXPECT_EQ(MachineIdFromSpki(base::as_string_view(*spki)),
            String("machine", "machineId"));
  std::optional<std::vector<uint8_t>> der =
      base::Base64Decode(String("machine", "certificateDerBase64"));
  ASSERT_TRUE(der);
  scoped_refptr<net::X509Certificate> certificate =
      net::X509Certificate::CreateFromBytes(*der);
  ASSERT_TRUE(certificate);
  EXPECT_EQ(MachineIdFromCertificate(*certificate),
            String("machine", "machineId"));
}

TEST_F(MachineWireTest, SignedMessagesAndSignatures) {
  const crypto::keypair::PrivateKey key =
      crypto::keypair::PrivateKey::FromEd25519PrivateKey(
          Seed(String("device", "privateSeedHex")));
  const auto public_key = key.ToEd25519PublicKey();
  EXPECT_EQ(Base64Url(public_key), String("device", "publicKey"));
  const std::string machine_id = String("machine", "machineId");

  const std::vector<uint8_t> redeem = RedeemSigningMessage(
      machine_id, String("redeem", "code"),
      base::span(public_key).first<32>(), String("redeem", "deviceName"));
  EXPECT_EQ(base::HexEncodeLower(redeem), String("redeem", "messageHex"));
  EXPECT_EQ(
      Base64Url(crypto::sign::Sign(crypto::sign::ED25519, key, redeem)),
      String("redeem", "signature"));

  const std::vector<uint8_t> session =
      SessionSigningMessage(machine_id, String("session", "challenge"));
  EXPECT_EQ(base::HexEncodeLower(session), String("session", "messageHex"));
  EXPECT_EQ(
      Base64Url(crypto::sign::Sign(crypto::sign::ED25519, key, session)),
      String("session", "signature"));
}

TEST_F(MachineWireTest, Errors) {
  for (const auto [code, status] : Dict("errors")) {
    EXPECT_NE(ParseMachineError(code), MachineError::kUnknown) << code;
    EXPECT_NE(ParseMachineError(code), MachineError::kNone) << code;
  }
  EXPECT_EQ(MachineErrorOf(R"({"errorCode":"DEVICE_REMOVED"})"),
            MachineError::kDeviceRemoved);
  EXPECT_EQ(MachineErrorOf("<html>"), MachineError::kNone);
  EXPECT_EQ(MachineErrorOf(""), MachineError::kNone);
}

TEST_F(MachineWireTest, Protocols) {
  EXPECT_EQ(ProtocolRefusal(1, 1, "Studio"), "");
  EXPECT_EQ(ProtocolRefusal(2, 1, "Studio"),
            "Update this browser to use Studio.");
  EXPECT_EQ(ProtocolRefusal(0, 1, "Studio"),
            "Studio needs an update. Update CloudChromium there; on a computer "
            "without a screen, run cloudchromium update.");
}

TEST(MachineClockTest, FollowsTheMachinesTimeNotThisComputers) {
  base::test::TaskEnvironment environment{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  MachineClock clock;
  EXPECT_DOUBLE_EQ(clock.NowMs(),
                   base::Time::Now().InMillisecondsFSinceUnixEpoch());
  // A minute ahead of this computer.
  const double theirs =
      base::Time::Now().InMillisecondsFSinceUnixEpoch() + 60000;
  clock.Set(theirs);
  environment.FastForwardBy(base::Seconds(30));
  EXPECT_DOUBLE_EQ(clock.NowMs(), theirs + 30000);
}

}  // namespace
}  // namespace cloud_chrome::machines
