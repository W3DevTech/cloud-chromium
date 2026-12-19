// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_UPDATE_UPDATE_PUBLIC_KEY_H_
#define CHROME_BROWSER_CLOUD_CHROME_UPDATE_UPDATE_PUBLIC_KEY_H_

#include <array>
#include <cstdint>

namespace cloud_chrome::update {

// The raw Ed25519 public key that verifies update-<platform>.json. Its private
// half exists only as the CLOUDCHROMIUM_UPDATE_SIGNING_KEY secret of the
// release-signing GitHub environment. Same key as
// infra/ci/update-signing-public.pem in the outer repository.
inline constexpr std::array<uint8_t, 32> kUpdatePublicKey = {
    0x99, 0x4e, 0x44, 0x8f, 0xc6, 0x54, 0x91, 0x68,
    0x57, 0xb7, 0xef, 0xa3, 0x4b, 0x3f, 0x03, 0xb3,
    0xe9, 0x7f, 0xe1, 0x32, 0x9e, 0xec, 0x6f, 0x27,
    0x00, 0x5c, 0x5c, 0x7e, 0x3c, 0xba, 0x48, 0x0a,
};

}  // namespace cloud_chrome::update

#endif  // CHROME_BROWSER_CLOUD_CHROME_UPDATE_UPDATE_PUBLIC_KEY_H_
