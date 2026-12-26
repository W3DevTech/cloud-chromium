// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/machines/machine_wire.h"

#include <algorithm>
#include <utility>

#include "base/base64url.h"
#include "base/compiler_specific.h"
#include "base/json/json_reader.h"
#include "base/no_destructor.h"
#include "base/numerics/byte_conversions.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversion_utils.h"
#include "base/values.h"
#include "crypto/hash.h"
#include "net/cert/asn1_util.h"
#include "net/cert/x509_certificate.h"
#include "net/cert/x509_util.h"
#include "third_party/re2/src/re2/re2.h"

namespace cloud_chrome::machines {
namespace {

// Set through MachineTestOverrides only: no switch, preference or environment
// variable reaches these.
bool g_loopback_allowed = false;
std::optional<bool>& TailscaleOverride() {
  static std::optional<bool> on;
  return on;
}

constexpr std::string_view kRedeemLabel = "redeem-v1";
constexpr std::string_view kSessionLabel = "session-v1";

// What a name may not hold, the same as in the contract: control, direction and
// other format characters, characters that draw nothing, every space but the
// ASCII one, and surrogates.
constexpr std::pair<uint32_t, uint32_t> kForbiddenNamePoints[] = {
    {0x0000, 0x001f}, {0x007f, 0x00a0}, {0x00ad, 0x00ad}, {0x034f, 0x034f},
    {0x0600, 0x0605}, {0x061c, 0x061c}, {0x06dd, 0x06dd}, {0x070f, 0x070f},
    {0x0890, 0x0891}, {0x08e2, 0x08e2}, {0x115f, 0x1160}, {0x1680, 0x1680},
    {0x17b4, 0x17b5}, {0x180b, 0x180f}, {0x2000, 0x200f}, {0x2028, 0x202f},
    {0x205f, 0x206f}, {0x2800, 0x2800}, {0x3000, 0x3000}, {0x3164, 0x3164},
    {0xd800, 0xdfff}, {0xfe00, 0xfe0f}, {0xfeff, 0xfeff}, {0xffa0, 0xffa0},
    {0xfff0, 0xfffb}, {0x110bd, 0x110bd}, {0x110cd, 0x110cd},
    {0x13430, 0x1343f}, {0x1bca0, 0x1bca3}, {0x1d173, 0x1d17a},
    {0xe0000, 0xe0fff},
};

bool IsForbiddenNamePoint(uint32_t point) {
  return std::ranges::any_of(kForbiddenNamePoints, [point](const auto& range) {
    return point >= range.first && point <= range.second;
  });
}

}  // namespace

std::optional<std::string> NormalizePairingCode(std::string_view input) {
  std::string code;
  for (char character : input) {
    if (character == '-') {
      continue;
    }
    code.push_back(base::ToUpperASCII(character));
  }
  if (code.size() != kCodeLength ||
      code.find_first_not_of(kCodeAlphabet) != std::string::npos) {
    return std::nullopt;
  }
  return code;
}

std::string SanitizeMachineName(std::string_view utf8) {
  std::string kept;
  size_t length = 0;
  for (size_t i = 0; i < utf8.size(); ++i) {
    base_icu::UChar32 point = 0;
    // Leaves `i` on the last byte of the character; bytes that are not UTF-8,
    // lone surrogates among them, are dropped.
    if (!base::ReadUnicodeCharacter(utf8, &i, &point) ||
        IsForbiddenNamePoint(point) || (!length && point == ' ')) {
      continue;
    }
    if (length == kMaxNameLength) {
      break;
    }
    base::WriteUnicodeCharacter(point, &kept);
    ++length;
  }
  while (!kept.empty() && kept.back() == ' ') {
    kept.pop_back();
  }
  return kept;
}

bool IsTailscaleIpv4(std::string_view address) {
  const std::vector<std::string_view> parts = base::SplitStringPiece(
      address, ".", base::KEEP_WHITESPACE, base::SPLIT_WANT_ALL);
  if (parts.size() != 4) {
    return false;
  }
  int numbers[4] = {};
  size_t index = 0;
  for (std::string_view part : parts) {
    static const base::NoDestructor<re2::RE2> kNumber("0|[1-9][0-9]{0,2}");
    int value = 0;
    if (!re2::RE2::FullMatch(part, *kNumber) ||
        !base::StringToInt(part, &value) || value > 255) {
      return false;
    }
    UNSAFE_TODO(numbers[index++]) = value;
  }
  return numbers[0] == 100 && numbers[1] >= 64 && numbers[1] <= 127;
}

bool IsAllowedMachineHost(std::string_view host) {
  return IsTailscaleIpv4(host) || (g_loopback_allowed && host == "127.0.0.1");
}

std::optional<PairingLink> ParsePairingLink(std::string_view input) {
  static const base::NoDestructor<re2::RE2> kLink(
      "cloudchromium-pair:([0-9.]+):([1-9][0-9]{0,4})#([A-Za-z0-9-]+)\\."
      "([A-Za-z0-9_-]{43})");
  PairingLink link;
  std::string port_text;
  std::string code_text;
  int port = 0;
  if (!re2::RE2::FullMatch(
          base::TrimString(input, " \t\r\n", base::TRIM_ALL), *kLink,
          &link.host, &port_text, &code_text, &link.machine_id) ||
      !base::StringToInt(port_text, &port) || port > 65535 ||
      !IsAllowedMachineHost(link.host)) {
    return std::nullopt;
  }
  std::optional<std::string> code = NormalizePairingCode(code_text);
  if (!code) {
    return std::nullopt;
  }
  link.port = static_cast<uint16_t>(port);
  link.code = std::move(*code);
  return link;
}

std::string Base64Url(base::span<const uint8_t> bytes) {
  return base::Base64UrlEncode(bytes,
                               base::Base64UrlEncodePolicy::OMIT_PADDING);
}

std::string MachineIdFromSpki(std::string_view spki) {
  return Base64Url(crypto::hash::Sha256(spki));
}

std::optional<std::string> MachineIdFromCertificate(
    const net::X509Certificate& certificate) {
  std::string_view spki;
  if (!net::asn1::ExtractSPKIFromDERCert(
          net::x509_util::CryptoBufferAsStringPiece(certificate.cert_buffer()),
          &spki)) {
    return std::nullopt;
  }
  return MachineIdFromSpki(spki);
}

std::vector<uint8_t> EncodeSignedFields(
    base::span<const std::string_view> fields) {
  std::vector<uint8_t> message;
  for (std::string_view field : fields) {
    const auto length =
        base::U32ToBigEndian(static_cast<uint32_t>(field.size()));
    message.insert(message.end(), length.begin(), length.end());
    const auto bytes = base::as_byte_span(field);
    message.insert(message.end(), bytes.begin(), bytes.end());
  }
  return message;
}

std::vector<uint8_t> RedeemSigningMessage(
    std::string_view machine_id,
    std::string_view code,
    base::span<const uint8_t, 32> public_key,
    std::string_view device_name) {
  const auto code_hash = crypto::hash::Sha256(code);
  const std::string_view fields[] = {kRedeemLabel, machine_id,
                                     base::as_string_view(code_hash),
                                     base::as_string_view(public_key),
                                     device_name};
  return EncodeSignedFields(fields);
}

std::vector<uint8_t> SessionSigningMessage(std::string_view machine_id,
                                           std::string_view challenge) {
  const std::string_view fields[] = {kSessionLabel, machine_id, challenge};
  return EncodeSignedFields(fields);
}

MachineError ParseMachineError(std::string_view code) {
  if (code.empty()) {
    return MachineError::kNone;
  }
  static constexpr std::pair<std::string_view, MachineError> kCodes[] = {
      {"INVALID_ARGUMENT", MachineError::kInvalidArgument},
      {"CALLER_REFUSED", MachineError::kCallerRefused},
      {"NOT_AUTHORIZED", MachineError::kNotAuthorized},
      {"PAIRING_CODE_INVALID", MachineError::kPairingCodeInvalid},
      {"SIGNATURE_INVALID", MachineError::kSignatureInvalid},
      {"CHALLENGE_INVALID", MachineError::kChallengeInvalid},
      {"DEVICE_REMOVED", MachineError::kDeviceRemoved},
      {"RATE_LIMITED", MachineError::kRateLimited},
      {"RUNTIME_UNAVAILABLE", MachineError::kRuntimeUnavailable},
  };
  for (const auto& [name, error] : kCodes) {
    if (code == name) {
      return error;
    }
  }
  return MachineError::kUnknown;
}

MachineError MachineErrorOf(std::string_view body) {
  const std::optional<base::DictValue> dict =
      base::JSONReader::ReadDict(body, base::JSON_PARSE_RFC);
  const std::string* code = dict ? dict->FindString("errorCode") : nullptr;
  return code ? ParseMachineError(*code) : MachineError::kNone;
}

std::string NeedsUpdateText(std::string_view name) {
  return base::StrCat({name,
                       " needs an update. Update CloudChromium there; on a "
                       "computer without a screen, run cloudchromium update."});
}

std::string ProtocolRefusal(int protocol,
                            int viewer_protocol,
                            std::string_view name) {
  if (protocol > kMaxProtocol || viewer_protocol > kViewerStreamProtocol) {
    return base::StrCat({"Update this browser to use ", name, "."});
  }
  if (protocol < kMinProtocol || viewer_protocol < kViewerStreamProtocol) {
    return NeedsUpdateText(name);
  }
  return std::string();
}

bool IsMachineToken(std::string_view text, size_t max_length) {
  return !text.empty() && text.size() <= max_length &&
         std::ranges::all_of(text, [](char c) {
           return base::IsAsciiAlphaNumeric(c) || c == '-' || c == '_';
         });
}

void MachineClock::Set(double machine_time_ms) {
  read_ms_ = machine_time_ms;
  read_at_ = base::LiveTicks::Now();
}

double MachineClock::NowMs() const {
  return read_ms_
             ? *read_ms_ + (base::LiveTicks::Now() - read_at_).InMillisecondsF()
             : base::Time::Now().InMillisecondsFSinceUnixEpoch();
}

// static
std::optional<bool> MachineTestOverrides::tailscale_on() {
  return TailscaleOverride();
}

// static
void MachineTestOverrides::SetLoopbackAllowed(bool allowed) {
  g_loopback_allowed = allowed;
}

// static
void MachineTestOverrides::SetTailscaleOn(std::optional<bool> on) {
  TailscaleOverride() = on;
}

}  // namespace cloud_chrome::machines
