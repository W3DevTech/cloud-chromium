// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_MACHINES_MACHINE_WIRE_H_
#define CHROME_BROWSER_CLOUD_CHROME_MACHINES_MACHINE_WIRE_H_

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/containers/span.h"
#include "base/time/time.h"

namespace net {
class X509Certificate;
}  // namespace net

// The wire format between this browser and one of the person's own computers,
// as `packages/contracts/src/machine.ts` defines it. The test vectors in
// `test_data/machine-v1.json` (a copy of the contract's) pin every byte.
namespace cloud_chrome::machines {

// The range of protocol versions this browser can use.
inline constexpr int kMinProtocol = 1;
inline constexpr int kMaxProtocol = 1;
// The picture stream behind `/viewer/ws`: `document-jpeg-v1`.
inline constexpr int kViewerStreamProtocol = 1;

inline constexpr char kCodeAlphabet[] = "ABCDEFGHJKMNPQRSTVWXYZ23456789";
inline constexpr size_t kCodeLength = 8;
inline constexpr size_t kMaxNameLength = 64;
// The only origin a machine takes on `/viewer/ws`.
inline constexpr char kViewerOrigin[] = "chrome-untrusted://cloud-tab";

// Case and dashes are ignored; only ASCII letters change case.
std::optional<std::string> NormalizePairingCode(std::string_view input);

// Without control and direction characters or spaces at both ends, and at most
// 64 code points.
std::string SanitizeMachineName(std::string_view utf8);

// Four plain decimal numbers in 100.64.0.0/10.
bool IsTailscaleIpv4(std::string_view address);

// True for an address a machine may have: a Tailscale one. Browser tests can
// also allow 127.0.0.1, through test code only
// (scoped_loopback_machines_for_testing.h).
bool IsAllowedMachineHost(std::string_view host);

struct PairingLink {
  std::string host;
  uint16_t port = 0;
  std::string code;  // Normalized, without a dash.
  std::string machine_id;
};
// Nullopt means "This is not a pairing link".
std::optional<PairingLink> ParsePairingLink(std::string_view input);

// base64url without padding.
std::string Base64Url(base::span<const uint8_t> bytes);

// The base64url SHA-256 of a public key in its SubjectPublicKeyInfo form.
std::string MachineIdFromSpki(std::string_view spki);
std::optional<std::string> MachineIdFromCertificate(
    const net::X509Certificate& certificate);

// Each field as its length in 4 bytes (big endian) and its bytes.
std::vector<uint8_t> EncodeSignedFields(
    base::span<const std::string_view> fields);
// `code` is normalized, `public_key` the device's raw 32 bytes and
// `device_name` exactly what is sent.
std::vector<uint8_t> RedeemSigningMessage(
    std::string_view machine_id,
    std::string_view code,
    base::span<const uint8_t, 32> public_key,
    std::string_view device_name);
std::vector<uint8_t> SessionSigningMessage(std::string_view machine_id,
                                           std::string_view challenge);

// `errorCode` of a machine's refusal.
enum class MachineError {
  kNone,
  kInvalidArgument,
  kCallerRefused,
  kNotAuthorized,
  kPairingCodeInvalid,
  kSignatureInvalid,
  kChallengeInvalid,
  kDeviceRemoved,
  kRateLimited,
  kRuntimeUnavailable,
  kUnknown,
};
MachineError ParseMachineError(std::string_view code);
// The `errorCode` of a JSON body; kNone without one.
MachineError MachineErrorOf(std::string_view body);

// That `name` runs a CloudChromium too old for this browser, and what to do.
std::string NeedsUpdateText(std::string_view name);

// Why this browser cannot use a machine that speaks these versions, or empty.
std::string ProtocolRefusal(int protocol,
                            int viewer_protocol,
                            std::string_view name);

// Whether a token, ticket or id from a machine has the contract's form:
// base64url characters only, at least one and at most `max_length`. Such text
// goes into HTTP headers, where anything else would stop the browser.
bool IsMachineToken(std::string_view text, size_t max_length);

// A machine's clock as this browser last read it. LiveTicks go on during sleep
// and do not follow changes of this computer's clock.
class MachineClock {
 public:
  void Set(double machine_time_ms);
  // Milliseconds since the Unix epoch on the machine; this computer's own
  // before the machine's was read.
  double NowMs() const;

 private:
  std::optional<double> read_ms_;
  base::LiveTicks read_at_;
};

// Only for ScopedLoopbackMachinesForTesting, which is test code.
class MachineTestOverrides {
 public:
  // What the browser takes this computer's Tailscale to be, when a test says.
  static std::optional<bool> tailscale_on();

 private:
  friend class ScopedLoopbackMachinesForTesting;
  static void SetLoopbackAllowed(bool allowed);
  static void SetTailscaleOn(std::optional<bool> on);
};

}  // namespace cloud_chrome::machines

#endif  // CHROME_BROWSER_CLOUD_CHROME_MACHINES_MACHINE_WIRE_H_
