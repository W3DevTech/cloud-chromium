// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/update/update_manifest.h"

#include <array>
#include <string>
#include <vector>

#include "base/base64.h"
#include "base/json/json_reader.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/stringprintf.h"
#include "base/time/time.h"
#include "base/values.h"
#include "build/build_config.h"
#include "third_party/boringssl/src/include/openssl/curve25519.h"

namespace cloud_chrome::update {
namespace {

bool ParseFixedDigits(std::string_view text, size_t length, int* out) {
  if (text.size() != length) {
    return false;
  }
  for (char c : text) {
    if (!base::IsAsciiDigit(c)) {
      return false;
    }
  }
  return base::StringToInt(text, out);
}

bool IsLowerHex(std::string_view text) {
  for (char c : text) {
    if (!base::IsAsciiDigit(c) && !(c >= 'a' && c <= 'f')) {
      return false;
    }
  }
  return true;
}

}  // namespace

// static
std::optional<ReleaseTag> ReleaseTag::Parse(std::string_view text) {
  // v2026-12-17 or v2026-12-17.2
  if (text.size() < 11 || text[0] != 'v' || text[5] != '-' || text[8] != '-') {
    return std::nullopt;
  }
  ReleaseTag tag;
  if (!ParseFixedDigits(text.substr(1, 4), 4, &tag.year) ||
      !ParseFixedDigits(text.substr(6, 2), 2, &tag.month) ||
      !ParseFixedDigits(text.substr(9, 2), 2, &tag.day)) {
    return std::nullopt;
  }
  if (text.size() > 11) {
    std::string_view suffix = text.substr(11);
    if (suffix.size() < 2 || suffix.size() > 4 || suffix[0] != '.' ||
        suffix[1] == '0') {
      return std::nullopt;
    }
    suffix.remove_prefix(1);
    if (!ParseFixedDigits(suffix, suffix.size(), &tag.sequence)) {
      return std::nullopt;
    }
  }
  base::Time::Exploded exploded = {};
  exploded.year = tag.year;
  exploded.month = tag.month;
  exploded.day_of_month = tag.day;
  base::Time unused;
  if (!exploded.HasValidValues() ||
      !base::Time::FromUTCExploded(exploded, &unused)) {
    return std::nullopt;
  }
  return tag;
}

std::string ReleaseTag::ToString() const {
  std::string text =
      base::StringPrintf("v%04d-%02d-%02d", year, month, day);
  if (sequence > 0) {
    text += "." + base::NumberToString(sequence);
  }
  return text;
}

// static
std::optional<ReleaseIdentity> ReleaseIdentity::Parse(std::string_view json) {
  std::optional<base::DictValue> dict =
      base::JSONReader::ReadDict(json, base::JSON_PARSE_RFC);
  if (!dict) {
    return std::nullopt;
  }
  const std::string* tag = dict->FindString("tag");
  const std::string* commit = dict->FindString("commit");
  const std::string* platform = dict->FindString("platform");
  if (!tag || !commit || !platform || platform->empty()) {
    return std::nullopt;
  }
  std::optional<ReleaseTag> parsed = ReleaseTag::Parse(*tag);
  if (!parsed || commit->size() != 40 || !IsLowerHex(*commit)) {
    return std::nullopt;
  }
  return ReleaseIdentity{*parsed, *commit, *platform};
}

std::string_view CurrentUpdatePlatform() {
#if BUILDFLAG(IS_MAC) && defined(ARCH_CPU_ARM64)
  return "macos-arm64";
#elif BUILDFLAG(IS_LINUX) && defined(ARCH_CPU_X86_64)
  return "linux-x86_64";
#else
  return "";
#endif
}

base::expected<UpdateManifest, ManifestError> VerifyUpdateManifest(
    std::string_view manifest_bytes,
    std::string_view signature_base64,
    base::span<const uint8_t, 32> public_key,
    const ReleaseIdentity& current) {
  std::string trimmed_signature(
      base::TrimWhitespaceASCII(signature_base64, base::TRIM_ALL));
  std::optional<std::vector<uint8_t>> signature =
      base::Base64Decode(trimmed_signature);
  if (!signature || signature->size() != 64 ||
      !ED25519_verify(reinterpret_cast<const uint8_t*>(manifest_bytes.data()),
                      manifest_bytes.size(), signature->data(),
                      public_key.data())) {
    return base::unexpected(ManifestError::kBadSignature);
  }

  std::optional<base::DictValue> dict =
      base::JSONReader::ReadDict(manifest_bytes, base::JSON_PARSE_RFC);
  if (!dict) {
    return base::unexpected(ManifestError::kMalformed);
  }
  std::optional<int> schema = dict->FindInt("schema");
  const std::string* tag = dict->FindString("tag");
  const std::string* platform = dict->FindString("platform");
  const std::string* url = dict->FindString("url");
  std::optional<double> size = dict->FindDouble("size");
  const std::string* sha256 = dict->FindString("sha256");
  const std::string* notes = dict->FindString("notes");
  const base::Value* minimum = dict->Find("minimumTag");
  if (schema != 1 || !tag || !platform || !url || !size || !sha256) {
    return base::unexpected(ManifestError::kMalformed);
  }
  UpdateManifest manifest;
  std::optional<ReleaseTag> parsed_tag = ReleaseTag::Parse(*tag);
  if (!parsed_tag || *size <= 0 || *size > 4.0 * 1024 * 1024 * 1024 ||
      sha256->size() != 64 || !IsLowerHex(*sha256)) {
    return base::unexpected(ManifestError::kMalformed);
  }
  if (minimum && !minimum->is_none()) {
    if (!minimum->is_string()) {
      return base::unexpected(ManifestError::kMalformed);
    }
    manifest.minimum_tag = ReleaseTag::Parse(minimum->GetString());
    if (!manifest.minimum_tag) {
      return base::unexpected(ManifestError::kMalformed);
    }
  }
  manifest.tag = *parsed_tag;
  manifest.platform = *platform;
  manifest.url = *url;
  manifest.size = static_cast<int64_t>(*size);
  manifest.sha256 = *sha256;
  // Kept only when it is this repository's release page; it is opened from
  // the app menu.
  if (notes && base::StartsWith(*notes, kReleasePagePrefix) &&
      notes->find_first_of("?#\\ ") == std::string::npos &&
      notes->find("..") == std::string::npos) {
    manifest.notes_url = *notes;
  }

  if (manifest.platform != current.platform) {
    return base::unexpected(ManifestError::kWrongPlatform);
  }
  // The download and its release page must both be this repository's.
  const std::string tag_path = manifest.tag.ToString() + "/";
  if (!base::StartsWith(manifest.url,
                        std::string(kReleaseDownloadPrefix) + tag_path) ||
      manifest.url.find("..") != std::string::npos ||
      manifest.url.find_first_of("?#\\ ") != std::string::npos) {
    return base::unexpected(ManifestError::kUntrustedUrl);
  }
  if (!(manifest.tag > current.tag)) {
    return base::unexpected(ManifestError::kNotNewer);
  }
  return manifest;
}

bool IsUpdateRequired(const UpdateManifest& manifest,
                      const ReleaseIdentity& current) {
  return manifest.minimum_tag && current.tag < *manifest.minimum_tag;
}

}  // namespace cloud_chrome::update
