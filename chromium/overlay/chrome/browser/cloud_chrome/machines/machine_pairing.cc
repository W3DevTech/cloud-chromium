// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/machines/machine_pairing.h"

#include <optional>
#include <utility>

#include "base/base64.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "base/values.h"
#include "chrome/browser/cloud_chrome/machines/machine_wire.h"
#include "components/os_crypt/async/common/encryptor.h"
#include "crypto/keypair.h"
#include "crypto/sign.h"

namespace cloud_chrome::machines {
namespace {

constexpr base::TimeDelta kTimeout = base::Seconds(10);
constexpr int kRedeemAttempts = 3;
constexpr size_t kMaxDeviceIdLength = 64;
constexpr char kNotALink[] = "This is not a pairing link";
constexpr char kNoKeyStore[] =
    "This computer has no key store to keep the pairing key safe, so it "
    "cannot be paired.";

// "100.101.102.103:7843".
bool ParseAddress(const std::string& address,
                  std::string* host,
                  uint16_t* port) {
  const std::string_view text =
      base::TrimWhitespaceASCII(address, base::TRIM_ALL);
  const size_t colon = text.find(':');
  int number = 0;
  if (colon == std::string_view::npos ||
      !base::StringToInt(text.substr(colon + 1), &number) || number <= 0 ||
      number > 65535 || !IsAllowedMachineHost(text.substr(0, colon))) {
    return false;
  }
  *host = std::string(text.substr(0, colon));
  *port = static_cast<uint16_t>(number);
  return true;
}

}  // namespace

MachinePairing::MachinePairing(MachineRegistry* registry)
    : registry_(registry) {}

MachinePairing::~MachinePairing() = default;

void MachinePairing::Start(const std::string& link, OfferCallback callback) {
  offer_callback_ = std::move(callback);
  const std::optional<PairingLink> parsed = ParsePairingLink(link);
  if (!parsed) {
    FailOffer(kNotALink);
    return;
  }
  code_ = parsed->code;
  Reach(parsed->host, parsed->port, parsed->machine_id);
}

void MachinePairing::StartTyped(const std::string& address,
                                const std::string& code,
                                OfferCallback callback) {
  offer_callback_ = std::move(callback);
  std::string host;
  uint16_t port = 0;
  if (!ParseAddress(address, &host, &port)) {
    FailOffer("Enter the address as the other computer shows it.");
    return;
  }
  const std::optional<std::string> normalized = NormalizePairingCode(code);
  if (!normalized) {
    FailOffer("Enter the code as the other computer shows it.");
    return;
  }
  code_ = *normalized;
  Reach(host, port, std::string());
}

void MachinePairing::Reach(const std::string& host,
                           uint16_t port,
                           const std::string& machine_id) {
  const std::string refusal = OwnMachinesRefusal();
  if (!refusal.empty()) {
    FailOffer(refusal);
    return;
  }
  offer_.host = host;
  offer_.port = port;
  transport_ = registry_->CreateTransport(host, port, machine_id);
  CheckTailscale(host, base::BindOnce(&MachinePairing::OnTailscale,
                                      weak_factory_.GetWeakPtr()));
}

void MachinePairing::OnTailscale(bool on) {
  if (!on) {
    FailOffer("Tailscale is off on this computer. Turn it on, then try again.");
    return;
  }
  transport_->Fetch(
      "/machine", std::string(), std::nullopt, kTimeout,
      base::BindOnce(&MachinePairing::OnMachine, weak_factory_.GetWeakPtr()));
}

void MachinePairing::OnMachine(MachineTransport::Response response) {
  const std::optional<base::DictValue> info =
      response.status == 200
          ? base::JSONReader::ReadDict(response.body, base::JSON_PARSE_RFC)
          : std::nullopt;
  const std::string* id = info ? info->FindString("machineId") : nullptr;
  const std::string* name = info ? info->FindString("name") : nullptr;
  if (!id || !name) {
    FailOffer(NoAnswerText());
    return;
  }
  // It must say the key that the connection showed.
  if (*id != transport_->machine_id()) {
    FailOffer("That computer's answer does not match its key.");
    return;
  }
  offer_.machine_id = *id;
  offer_.name = SanitizeMachineName(*name);
  if (offer_.name.empty()) {
    offer_.name = offer_.host;
  }
  offer_.short_id = id->substr(0, 8);
  if (const std::optional<Machine> known = registry_->Find(*id)) {
    offer_.name = known->name;
    offer_.known = true;
  }
  const std::string refusal = ProtocolRefusal(
      info->FindInt("protocol").value_or(0),
      info->FindInt("viewerProtocol").value_or(0), offer_.name);
  if (!refusal.empty()) {
    FailOffer(refusal);
    return;
  }
  std::move(offer_callback_).Run(offer_);
}

void MachinePairing::Confirm(const std::string& device_name,
                             ResultCallback callback) {
  if (result_callback_) {
    // Pressed twice: the first call goes on and gets the answer.
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(std::move(callback),
                       Result(base::unexpected(
                           std::string("Pairing is already under way.")))));
    return;
  }
  result_callback_ = std::move(callback);
  attempts_ = 0;
  if (offer_.machine_id.empty() || code_.empty()) {
    Fail("Get a new pairing link and start again.");
    return;
  }
  device_name_ = SanitizeMachineName(device_name);
  if (device_name_.empty()) {
    device_name_ = "CloudChromium";
  }
  registry_->GetEncryptor(base::BindOnce(&MachinePairing::OnEncryptor,
                                         weak_factory_.GetWeakPtr()));
}

void MachinePairing::OnEncryptor(
    scoped_refptr<os_crypt_async::Encryptor> encryptor) {
  if (!encryptor || !encryptor->IsEncryptionAvailable()) {
    Fail(kNoKeyStore);
    return;
  }
  // The answer to this code was lost. The machine may have taken it, and
  // accepts the same request again, so the same key and bytes are sent.
  if (std::optional<MachineRegistry::Unanswered> unanswered =
          registry_->TakeUnanswered(offer_.machine_id, code_)) {
    request_ = std::move(unanswered->request);
    machine_ = std::move(unanswered->machine);
    machine_.host = offer_.host;
    machine_.port = offer_.port;
    Redeem();
    return;
  }
  // A machine that is paired again keeps the key, so that an answer lost on
  // the way does not leave this browser with one the machine does not know.
  std::optional<crypto::keypair::PrivateKey> key;
  std::string ciphertext;
  std::string seed;
  if (const std::optional<Machine> known =
          registry_->Find(offer_.machine_id);
      known && base::Base64Decode(known->encrypted_key, &ciphertext) &&
      encryptor->DecryptString(ciphertext, &seed) && seed.size() == 32) {
    key = crypto::keypair::PrivateKey::FromEd25519PrivateKey(
        base::as_byte_span(seed).first<32>());
  }
  if (!key) {
    key = crypto::keypair::PrivateKey::GenerateEd25519();
  }
  const auto private_seed = key->ToEd25519PrivateKey();
  // Encrypted before the code is used: nothing is paired that cannot be kept.
  std::string encrypted;
  if (!encryptor->EncryptString(
          std::string(base::as_string_view(private_seed)), &encrypted)) {
    Fail(kNoKeyStore);
    return;
  }
  const auto public_key = key->ToEd25519PublicKey();
  const std::vector<uint8_t> signature = crypto::sign::Sign(
      crypto::sign::ED25519, *key,
      RedeemSigningMessage(offer_.machine_id, code_,
                           base::span(public_key).first<32>(), device_name_));
  request_ =
      base::WriteJson(
          base::DictValue()
              .Set("code", base::StrCat({std::string_view(code_).substr(0, 4),
                                         "-",
                                         std::string_view(code_).substr(4)}))
              .Set("devicePublicKey", Base64Url(public_key))
              .Set("deviceName", device_name_)
              .Set("signature", Base64Url(signature)))
          .value_or("{}");
  machine_.id = offer_.machine_id;
  machine_.name = offer_.name;
  machine_.host = offer_.host;
  machine_.port = offer_.port;
  machine_.encrypted_key = base::Base64Encode(encrypted);
  Redeem();
}

void MachinePairing::Redeem() {
  ++attempts_;
  transport_->Fetch(
      "/pair/redeem", std::string(), request_, kTimeout,
      base::BindOnce(&MachinePairing::OnRedeemed, weak_factory_.GetWeakPtr()));
}

void MachinePairing::OnRedeemed(MachineTransport::Response response) {
  // The same request again: the machine answers a code it already took for
  // the same key as before.
  if (response.status == -1 && !transport_->refused_other_key() &&
      attempts_ < kRedeemAttempts) {
    Redeem();
    return;
  }
  const std::optional<base::DictValue> body =
      response.status == 200
          ? base::JSONReader::ReadDict(response.body, base::JSON_PARSE_RFC)
          : std::nullopt;
  const std::string* device = body ? body->FindString("deviceId") : nullptr;
  if (!device || !IsMachineToken(*device, kMaxDeviceIdLength)) {
    const MachineError error = MachineErrorOf(response.body);
    if (response.status == -1 || error == MachineError::kRateLimited) {
      registry_->KeepUnanswered(code_, {machine_, request_});
    }
    switch (error) {
      case MachineError::kPairingCodeInvalid:
        code_refused_ = true;
        Fail(
            "This link has expired. Get a new one on that computer: choose Add "
            "a browser under Settings > Machines, or run cloudchromium pair.");
        return;
      case MachineError::kRateLimited:
        Fail(base::StrCat(
            {offer_.name, " got too many requests. Try again in a minute."}));
        return;
      case MachineError::kCallerRefused:
        Fail(base::StrCat(
            {offer_.name,
             " does not accept this computer. Check that both are in the same "
             "Tailscale network."}));
        return;
      default:
        Fail(response.status == -1
                 ? NoAnswerText()
                 : base::StrCat({"Could not pair with ", offer_.name, "."}));
        return;
    }
  }
  machine_.device_id = *device;
  machine_.last_seen = base::Time::Now().InSecondsFSinceUnixEpoch();
  code_.clear();
  request_.clear();
  base::WeakPtr<MachinePairing> self = weak_factory_.GetWeakPtr();
  registry_->Save(machine_);
  if (self) {
    std::move(result_callback_).Run(machine_);
  }
}

std::string MachinePairing::NoAnswerText() const {
  if (transport_->refused_other_key()) {
    return "This is not the computer the link is from. Get a new link on the "
           "computer you want to use.";
  }
  return "That computer is not answering. Check that it is awake and that "
         "Tailscale is on, on both computers.";
}

void MachinePairing::FailOffer(const std::string& error) {
  code_.clear();
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(
                     [](base::WeakPtr<MachinePairing> self, std::string error) {
                       if (self) {
                         std::move(self->offer_callback_)
                             .Run(base::unexpected(std::move(error)));
                       }
                     },
                     weak_factory_.GetWeakPtr(), error));
}

void MachinePairing::Fail(const std::string& error) {
  request_.clear();
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(
                     [](base::WeakPtr<MachinePairing> self, std::string error) {
                       if (self) {
                         std::move(self->result_callback_)
                             .Run(base::unexpected(std::move(error)));
                       }
                     },
                     weak_factory_.GetWeakPtr(), error));
}

}  // namespace cloud_chrome::machines
