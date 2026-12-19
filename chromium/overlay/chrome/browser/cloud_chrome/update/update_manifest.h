// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_UPDATE_UPDATE_MANIFEST_H_
#define CHROME_BROWSER_CLOUD_CHROME_UPDATE_UPDATE_MANIFEST_H_

#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "base/containers/span.h"
#include "base/types/expected.h"

namespace cloud_chrome::update {

// A release tag, `vYYYY-MM-DD` with an optional `.N` for a later release on
// the same day. Tags order by date, then by N (no suffix is N = 0).
struct ReleaseTag {
  int year = 0;
  int month = 0;
  int day = 0;
  int sequence = 0;

  static std::optional<ReleaseTag> Parse(std::string_view text);
  std::string ToString() const;
  friend auto operator<=>(const ReleaseTag&, const ReleaseTag&) = default;
};

// What cloudchromium-release.json, stamped into a release package, says about
// the running build. Local and development builds have none.
struct ReleaseIdentity {
  ReleaseTag tag;
  std::string commit;
  std::string platform;

  static std::optional<ReleaseIdentity> Parse(std::string_view json);
};

// The platform name used by release identities and manifests for this build,
// or an empty string where updates are not published.
std::string_view CurrentUpdatePlatform();

inline constexpr std::string_view kReleaseDownloadPrefix =
    "https://github.com/W3DevTech/cloud-chromium/releases/download/";
inline constexpr std::string_view kReleasePagePrefix =
    "https://github.com/W3DevTech/cloud-chromium/releases/tag/";

struct UpdateManifest {
  ReleaseTag tag;
  std::string platform;
  std::string url;
  int64_t size = 0;
  std::string sha256;  // Lowercase hex.
  std::optional<ReleaseTag> minimum_tag;
  std::string notes_url;  // Empty unless under kReleasePagePrefix.
};

enum class ManifestError {
  kBadSignature,
  kMalformed,
  kWrongPlatform,
  kUntrustedUrl,
  kNotNewer,
};

// Checks the detached base64 Ed25519 signature over the exact manifest bytes,
// then parses the manifest and accepts it only for `current.platform`, with a
// download URL under kReleaseDownloadPrefix and a tag newer than
// `current.tag`.
base::expected<UpdateManifest, ManifestError> VerifyUpdateManifest(
    std::string_view manifest_bytes,
    std::string_view signature_base64,
    base::span<const uint8_t, 32> public_key,
    const ReleaseIdentity& current);

// True when the manifest says the running release is too old to keep using.
bool IsUpdateRequired(const UpdateManifest& manifest,
                      const ReleaseIdentity& current);

}  // namespace cloud_chrome::update

#endif  // CHROME_BROWSER_CLOUD_CHROME_UPDATE_UPDATE_MANIFEST_H_
