// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/machines/paired_credentials.h"

#include <utility>

#include "base/base64.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/strings/strcat.h"
#include "base/task/sequenced_task_runner.h"
#include "components/os_crypt/async/common/encryptor.h"
#include "crypto/sign.h"

namespace cloud_chrome::machines {
namespace {

constexpr base::TimeDelta kTimeout = base::Seconds(10);
// The bearer's last moments are not used: the request has to get there.
constexpr base::TimeDelta kExpiryMargin = base::Seconds(10);
constexpr base::TimeDelta kRenewAgain = base::Minutes(1);
// The contract's session lasts an hour.
constexpr base::TimeDelta kMaxLifetime = base::Hours(1);
constexpr size_t kMaxTokenLength = 256;
// A machine speaks HTTP/1.1, so a browser has 6 connections to it. Some of
// them must stay free for input, tickets and renewals.
constexpr int kMaxLongPolls = 4;

std::optional<base::DictValue> Ok(const MachineTransport::Response& response) {
  if (response.status != 200) {
    return std::nullopt;
  }
  return base::JSONReader::ReadDict(response.body, base::JSON_PARSE_RFC);
}

}  // namespace

PairedCredentials::PairedCredentials(
    MachineRegistry* registry,
    const Machine& machine,
    std::unique_ptr<MachineTransport> transport)
    : registry_(registry),
      machine_(machine),
      transport_(std::move(transport)) {}

PairedCredentials::~PairedCredentials() = default;

bool PairedCredentials::Current() const {
  // Asked at each use: a timer runs late after sleep.
  return !bearer_.empty() &&
         base::LiveTicks::Now() < expires_at_ - kExpiryMargin;
}

void PairedCredentials::Get(CredentialSource::Callback callback) {
  const std::string refusal = OwnMachinesRefusal();
  if (!refusal.empty() || removed_ || Current()) {
    Credentials credentials;
    if (!refusal.empty()) {
      credentials.error = refusal;
    } else if (removed_) {
      credentials.error =
          base::StrCat({machine_.name,
                        " no longer accepts this browser. Remove it here and "
                        "pair it again."});
    } else {
      used_ = true;
      if (base::LiveTicks::Now() >= renew_at_) {
        SignIn();
      }
      credentials.origin = transport_->origin();
      credentials.bearer = bearer_;
    }
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(std::move(callback), std::move(credentials)));
    return;
  }
  waiting_.push_back(std::move(callback));
  SignIn();
}

bool PairedCredentials::IsCurrent(const std::string& bearer) {
  if (bearer != bearer_ || !Current()) {
    return false;
  }
  used_ = true;
  if (base::LiveTicks::Now() >= renew_at_) {
    SignIn();
  }
  return true;
}

void PairedCredentials::Refused(const std::string& bearer) {
  // Sessions of several profiles share it, and one may have signed in again.
  if (bearer == bearer_) {
    bearer_.clear();
    renew_timer_.Stop();
  }
}

std::string PairedCredentials::NoAnswerText() const {
  if (transport_->refused_other_key()) {
    return "This is not the computer you paired with, so this browser stopped "
           "using it. If you replaced that computer, remove it here and pair "
           "again.";
  }
  return base::StrCat({machine_.name,
                       " is not answering. Check that it is awake and that "
                       "Tailscale is on, on both computers."});
}

void PairedCredentials::SignIn() {
  if (signing_in_ || removed_) {
    return;
  }
  signing_in_ = true;
  challenged_again_ = false;
  CheckTailscale(std::string(transport_->origin().host()),
                 base::BindOnce(&PairedCredentials::OnTailscale,
                                weak_factory_.GetWeakPtr()));
}

void PairedCredentials::OnTailscale(bool on) {
  if (!on) {
    Fail("Tailscale is off on this computer. Turn it on, then try again.");
    return;
  }
  if (key_) {
    RequestMachine();
    return;
  }
  registry_->GetEncryptor(base::BindOnce(&PairedCredentials::OnEncryptor,
                                         weak_factory_.GetWeakPtr()));
}

void PairedCredentials::OnEncryptor(
    scoped_refptr<os_crypt_async::Encryptor> encryptor) {
  std::string ciphertext;
  std::string seed;
  if (!base::Base64Decode(machine_.encrypted_key, &ciphertext) ||
      !encryptor->DecryptString(ciphertext, &seed) || seed.size() != 32) {
    Fail(base::StrCat({"The key for ", machine_.name,
                       " can no longer be read. Pair it again."}));
    return;
  }
  key_ = crypto::keypair::PrivateKey::FromEd25519PrivateKey(
      base::as_byte_span(seed).first<32>());
  RequestMachine();
}

void PairedCredentials::RequestMachine() {
  // A renewal is for a machine that answered within the hour.
  if (Current()) {
    RequestChallenge();
    return;
  }
  transport_->Fetch("/machine", std::string(), std::nullopt, kTimeout,
                    base::BindOnce(&PairedCredentials::OnMachine,
                                   weak_factory_.GetWeakPtr()));
}

void PairedCredentials::OnMachine(MachineTransport::Response response) {
  const std::optional<base::DictValue> info = Ok(response);
  if (!info) {
    Refusal(response);
    return;
  }
  const std::string refusal = ProtocolRefusal(
      info->FindInt("protocol").value_or(0),
      info->FindInt("viewerProtocol").value_or(0), machine_.name);
  if (!refusal.empty()) {
    Fail(refusal);
    return;
  }
  RequestChallenge();
}

void PairedCredentials::RequestChallenge() {
  const base::DictValue request =
      base::DictValue().Set("deviceId", machine_.device_id);
  transport_->Fetch("/pair/challenge", std::string(),
                    base::WriteJson(request).value_or("{}"), kTimeout,
                    base::BindOnce(&PairedCredentials::OnChallenge,
                                   weak_factory_.GetWeakPtr()));
}

void PairedCredentials::OnChallenge(MachineTransport::Response response) {
  const std::optional<base::DictValue> body = Ok(response);
  const std::string* challenge =
      body ? body->FindString("challenge") : nullptr;
  if (!challenge) {
    Refusal(response);
    return;
  }
  const std::vector<uint8_t> signature = crypto::sign::Sign(
      crypto::sign::ED25519, *key_,
      SessionSigningMessage(machine_.id, *challenge));
  const base::DictValue request = base::DictValue()
                                      .Set("deviceId", machine_.device_id)
                                      .Set("challenge", *challenge)
                                      .Set("signature", Base64Url(signature));
  // With the current bearer the same session lasts longer.
  transport_->Fetch("/pair/session", Current() ? bearer_ : std::string(),
                    base::WriteJson(request).value_or("{}"), kTimeout,
                    base::BindOnce(&PairedCredentials::OnSession,
                                   weak_factory_.GetWeakPtr(),
                                   base::LiveTicks::Now()));
}

void PairedCredentials::OnSession(base::LiveTicks sent,
                                  MachineTransport::Response response) {
  const std::optional<base::DictValue> body = Ok(response);
  const std::string* token = body ? body->FindString("token") : nullptr;
  const std::optional<double> expires_in =
      body ? body->FindDouble("expiresInMs") : std::nullopt;
  const std::optional<double> time =
      body ? body->FindDouble("timeMs") : std::nullopt;
  if (!token || !IsMachineToken(*token, kMaxTokenLength) || !expires_in ||
      !(*expires_in > 0 &&
        *expires_in <= kMaxLifetime.InMillisecondsF()) ||
      !time) {
    if (MachineErrorOf(response.body) == MachineError::kChallengeInvalid &&
        !std::exchange(challenged_again_, true)) {
      RequestChallenge();
      return;
    }
    Refusal(response);
    return;
  }
  bearer_ = *token;
  clock_.Set(*time);
  const base::TimeDelta lifetime = base::Milliseconds(*expires_in);
  // Counted from when it was asked, so never longer than the machine does.
  expires_at_ = sent + lifetime;
  renew_at_ = sent + lifetime * 5 / 6;
  used_ = !waiting_.empty();
  renew_timer_.Start(FROM_HERE, lifetime * 5 / 6,
                     base::BindOnce(&PairedCredentials::Renew,
                                    base::Unretained(this)));
  // Only here did the machine answer.
  registry_->SetLastSeen(machine_.id);
  Finish(std::string());
}

void PairedCredentials::Renew() {
  if (used_ && Current()) {
    SignIn();
  }
}

void PairedCredentials::Refusal(const MachineTransport::Response& response) {
  switch (MachineErrorOf(response.body)) {
    case MachineError::kDeviceRemoved:
      removed_ = true;
      bearer_.clear();
      renew_timer_.Stop();
      Fail(base::StrCat({machine_.name,
                         " no longer accepts this browser. Remove it here and "
                         "pair it again."}));
      return;
    case MachineError::kCallerRefused:
      Fail(base::StrCat({machine_.name,
                         " does not accept this computer. Check that both are "
                         "in the same Tailscale network."}));
      return;
    case MachineError::kRateLimited:
      Fail(base::StrCat(
          {machine_.name, " got too many requests. Try again in a minute."}));
      return;
    default:
      Fail(response.status == -1
               ? NoAnswerText()
               : base::StrCat({"Could not sign in to ", machine_.name, "."}));
      return;
  }
}

void PairedCredentials::Fail(const std::string& error) {
  if (Current()) {
    // A renewal that did not work: the bearer is still good, so try later.
    renew_at_ = base::LiveTicks::Now() + kRenewAgain;
    renew_timer_.Start(FROM_HERE, kRenewAgain,
                       base::BindOnce(&PairedCredentials::Renew,
                                      base::Unretained(this)));
    Finish(std::string());
    return;
  }
  bearer_.clear();
  Finish(error);
}

void PairedCredentials::Finish(const std::string& error) {
  signing_in_ = false;
  std::vector<CredentialSource::Callback> waiting;
  waiting.swap(waiting_);
  base::WeakPtr<PairedCredentials> self = weak_factory_.GetWeakPtr();
  for (CredentialSource::Callback& callback : waiting) {
    Credentials credentials;
    credentials.error = error;
    if (error.empty() && self) {
      credentials.origin = transport_->origin();
      credentials.bearer = bearer_;
    }
    std::move(callback).Run(std::move(credentials));
  }
}

void PairedCredentials::RefreshClock() {
  transport_->Fetch("/machine", std::string(), std::nullopt, kTimeout,
                    base::BindOnce(&PairedCredentials::OnClock,
                                   weak_factory_.GetWeakPtr()));
}

void PairedCredentials::OnClock(MachineTransport::Response response) {
  const std::optional<base::DictValue> info = Ok(response);
  const std::optional<double> time =
      info ? info->FindDouble("timeMs") : std::nullopt;
  if (time) {
    clock_.Set(*time);
  }
}

void PairedCredentials::Leave(base::OnceCallback<void(bool)> done) {
  Get(base::BindOnce(&PairedCredentials::Leaving, weak_factory_.GetWeakPtr(),
                     std::move(done), /*again=*/true));
}

void PairedCredentials::Leaving(base::OnceCallback<void(bool)> done,
                                bool again,
                                Credentials credentials) {
  if (!credentials.error.empty()) {
    // A machine that forgot this browser needs no telling.
    std::move(done).Run(removed_);
    return;
  }
  transport_->Fetch(
      "/pair/leave", credentials.bearer, "{}", kTimeout,
      base::BindOnce(&PairedCredentials::OnLeft, weak_factory_.GetWeakPtr(),
                     std::move(done), again, credentials.bearer));
}

void PairedCredentials::OnLeft(base::OnceCallback<void(bool)> done,
                               bool again,
                               const std::string& bearer,
                               MachineTransport::Response response) {
  // It restarted and forgot the session: one sign-in ends this access, and
  // the key is forgotten after this.
  if (again &&
      MachineErrorOf(response.body) == MachineError::kNotAuthorized) {
    Refused(bearer);
    Get(base::BindOnce(&PairedCredentials::Leaving, weak_factory_.GetWeakPtr(),
                       std::move(done), /*again=*/false));
    return;
  }
  const std::optional<base::DictValue> body = Ok(response);
  // Without `persisted` the removal does not survive a restart there.
  std::move(done).Run(body && body->FindBool("persisted").value_or(false));
}

std::optional<base::ScopedClosureRunner> PairedCredentials::HoldLongPoll() {
  if (long_polls_ >= kMaxLongPolls) {
    return std::nullopt;
  }
  ++long_polls_;
  return base::ScopedClosureRunner(base::BindOnce(
      &PairedCredentials::EndLongPoll, weak_factory_.GetWeakPtr()));
}

void PairedCredentials::EndLongPoll() {
  --long_polls_;
}

void PairedCredentials::Abort(const std::string& reason) {
  std::vector<CredentialSource::Callback> waiting;
  waiting.swap(waiting_);
  for (CredentialSource::Callback& callback : waiting) {
    Credentials credentials;
    credentials.error = reason;
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(std::move(callback), std::move(credentials)));
  }
}

}  // namespace cloud_chrome::machines
