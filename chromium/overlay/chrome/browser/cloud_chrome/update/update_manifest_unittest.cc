// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/update/update_manifest.h"

#include <array>
#include <string>

#include "base/base64.h"
#include "base/strings/string_util.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/boringssl/src/include/openssl/curve25519.h"

namespace cloud_chrome::update {
namespace {

constexpr char kCommit[] = "0123456789abcdef0123456789abcdef01234567";

class UpdateManifestTest : public testing::Test {
 protected:
  UpdateManifestTest() {
    std::array<uint8_t, 32> seed;
    seed.fill(7);
    ED25519_keypair_from_seed(public_key_.data(), private_key_.data(),
                              seed.data());
  }

  std::string Sign(std::string_view bytes) const {
    std::array<uint8_t, 64> signature;
    EXPECT_TRUE(ED25519_sign(signature.data(),
                             reinterpret_cast<const uint8_t*>(bytes.data()),
                             bytes.size(), private_key_.data()));
    return base::Base64Encode(signature);
  }

  static std::string Manifest(std::string tag = "v2026-12-18",
                              std::string platform = "macos-arm64",
                              std::string url = "",
                              std::string minimum = "null") {
    if (url.empty()) {
      url = "https://github.com/W3DevTech/cloud-chromium/releases/download/" +
            tag + "/cloud-chromium-" + tag + "-macos-arm64.zip";
    }
    return "{\"schema\":1,\"tag\":\"" + tag + "\",\"platform\":\"" + platform +
           "\",\"url\":\"" + url +
           "\",\"size\":233209001,\"sha256\":\"" + std::string(64, 'a') +
           "\",\"minimumTag\":" + minimum +
           ",\"notes\":\"https://github.com/W3DevTech/cloud-chromium/releases/"
           "tag/" +
           tag + "\"}\n";
  }

  base::expected<UpdateManifest, ManifestError> Verify(
      const std::string& manifest,
      std::string_view current_tag = "v2026-12-17") const {
    ReleaseIdentity current{*ReleaseTag::Parse(current_tag), kCommit,
                            "macos-arm64"};
    return VerifyUpdateManifest(manifest, Sign(manifest), public_key_,
                                current);
  }

  std::array<uint8_t, 32> public_key_;
  std::array<uint8_t, 64> private_key_;
};

TEST(ReleaseTagTest, ParsesAndOrders) {
  ASSERT_TRUE(ReleaseTag::Parse("v2026-12-17"));
  EXPECT_EQ(ReleaseTag::Parse("v2026-12-17")->ToString(), "v2026-12-17");
  EXPECT_EQ(ReleaseTag::Parse("v2026-12-17.2")->ToString(), "v2026-12-17.2");
  EXPECT_LT(*ReleaseTag::Parse("v2026-12-17"), *ReleaseTag::Parse("v2026-12-18"));
  EXPECT_LT(*ReleaseTag::Parse("v2026-12-17"),
            *ReleaseTag::Parse("v2026-12-17.2"));
  EXPECT_LT(*ReleaseTag::Parse("v2026-12-31"), *ReleaseTag::Parse("v2027-01-01"));
  for (const char* bad : {"", "2026-12-17", "v2026-13-01", "v2026-02-30",
                          "v2026-12-17.", "v2026-12-17.0", "v2026-12-17x",
                          "v26-12-17", "v2026-1-17", "V2026-12-17"}) {
    EXPECT_FALSE(ReleaseTag::Parse(bad)) << bad;
  }
}

TEST(ReleaseIdentityTest, ParsesTheStampedFile) {
  auto identity = ReleaseIdentity::Parse(
      std::string("{\"tag\":\"v2026-12-17\",\"commit\":\"") + kCommit +
      "\",\"platform\":\"macos-arm64\"}\n");
  ASSERT_TRUE(identity);
  EXPECT_EQ(identity->tag.ToString(), "v2026-12-17");
  EXPECT_EQ(identity->platform, "macos-arm64");
  EXPECT_FALSE(ReleaseIdentity::Parse("{\"tag\":\"v2026-12-17\"}"));
  EXPECT_FALSE(ReleaseIdentity::Parse(
      "{\"tag\":\"v2026-12-17\",\"commit\":\"short\",\"platform\":\"x\"}"));
  EXPECT_FALSE(ReleaseIdentity::Parse("not json"));
}

TEST_F(UpdateManifestTest, AcceptsANewerSignedManifest) {
  auto manifest = Verify(Manifest());
  ASSERT_TRUE(manifest.has_value());
  EXPECT_EQ(manifest->tag.ToString(), "v2026-12-18");
  EXPECT_EQ(manifest->size, 233209001);
  EXPECT_EQ(manifest->notes_url,
            "https://github.com/W3DevTech/cloud-chromium/releases/tag/"
            "v2026-12-18");
  EXPECT_FALSE(IsUpdateRequired(*manifest,
                                {*ReleaseTag::Parse("v2026-12-17"), kCommit,
                                 "macos-arm64"}));
}

TEST_F(UpdateManifestTest, RejectsABadSignature) {
  std::string manifest = Manifest();
  ReleaseIdentity current{*ReleaseTag::Parse("v2026-12-17"), kCommit,
                          "macos-arm64"};
  std::string tampered = manifest;
  base::ReplaceFirstSubstringAfterOffset(&tampered, 0, "233209001",
                                         "233209002");
  EXPECT_EQ(VerifyUpdateManifest(tampered, Sign(manifest), public_key_, current)
                .error(),
            ManifestError::kBadSignature);
  EXPECT_EQ(
      VerifyUpdateManifest(manifest, "not base64!", public_key_, current)
          .error(),
      ManifestError::kBadSignature);
  std::array<uint8_t, 32> other_key = public_key_;
  other_key[0] ^= 1;
  EXPECT_EQ(
      VerifyUpdateManifest(manifest, Sign(manifest), other_key, current)
          .error(),
      ManifestError::kBadSignature);
}

TEST_F(UpdateManifestTest, RejectsAnotherPlatform) {
  EXPECT_EQ(Verify(Manifest("v2026-12-18", "linux-x86_64")).error(),
            ManifestError::kWrongPlatform);
}

TEST_F(UpdateManifestTest, RejectsDownloadsOutsideThisRepository) {
  for (const char* url :
       {"https://example.com/cloud-chromium-v2026-12-18-macos-arm64.zip",
        "https://github.com/someone/cloud-chromium/releases/download/"
        "v2026-12-18/x.zip",
        "https://github.com/W3DevTech/cloud-chromium/releases/download/"
        "v2026-12-17/old.zip",
        "https://github.com/W3DevTech/cloud-chromium/releases/download/"
        "v2026-12-18/../../x.zip",
        "http://github.com/W3DevTech/cloud-chromium/releases/download/"
        "v2026-12-18/x.zip"}) {
    EXPECT_EQ(Verify(Manifest("v2026-12-18", "macos-arm64", url)).error(),
              ManifestError::kUntrustedUrl)
        << url;
  }
}

TEST_F(UpdateManifestTest, RejectsTheSameOrAnOlderTag) {
  EXPECT_EQ(Verify(Manifest("v2026-12-17")).error(), ManifestError::kNotNewer);
  EXPECT_EQ(Verify(Manifest("v2026-12-16")).error(), ManifestError::kNotNewer);
  EXPECT_TRUE(Verify(Manifest("v2026-12-17.2")).has_value());
}

TEST_F(UpdateManifestTest, RejectsMalformedManifests) {
  EXPECT_EQ(Verify("{}").error(), ManifestError::kMalformed);
  EXPECT_EQ(Verify("[1]").error(), ManifestError::kMalformed);
  std::string bad_minimum = Manifest("v2026-12-18", "macos-arm64", "", "3");
  EXPECT_EQ(Verify(bad_minimum).error(), ManifestError::kMalformed);
}

TEST_F(UpdateManifestTest, MinimumTagMarksOlderReleasesAsRequired) {
  auto manifest =
      Verify(Manifest("v2026-12-20", "macos-arm64", "", "\"v2026-12-19\""));
  ASSERT_TRUE(manifest.has_value());
  EXPECT_TRUE(IsUpdateRequired(
      *manifest,
      {*ReleaseTag::Parse("v2026-12-17"), kCommit, "macos-arm64"}));
  EXPECT_FALSE(IsUpdateRequired(
      *manifest,
      {*ReleaseTag::Parse("v2026-12-19"), kCommit, "macos-arm64"}));
}

}  // namespace
}  // namespace cloud_chrome::update
