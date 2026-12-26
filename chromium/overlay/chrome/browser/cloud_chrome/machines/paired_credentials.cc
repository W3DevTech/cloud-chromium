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
// A computer that was asleep a moment ago may be awake now.
constexpr base::TimeDelta kUnavailableKnownFor = base::Minutes(1);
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

PairedCredentials::~PairedCredentials() {
  // Whoever waits for a check is not left waiting.
  FinishChecks();
}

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
      credentials.error = RemovedText();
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

std::string PairedCredentials::UnavailableReason() const {
  if (removed_) {
    return "removed there";
  }
  if (transport_->refused_other_key()) {
    return "a different computer answers";
  }
  return base::TimeTicks::Now() - unavailable_since_ < kUnavailableKnownFor
             ? unavailable_
             : std::string();
}

void PairedCredentials::SetUnavailable(const std::string& reason) {
  unavailable_ = reason;
  unavailable_since_ = base::TimeTicks::Now();
  // Newer than what the last sign-in said.
  if (!reason.empty()) {
    problem_.clear();
  }
}

void PairedCredentials::TailscaleIsOn() {
  if (unavailable_ == "Tailscale is off") {
    unavailable_.clear();
    problem_.clear();
  }
}

void PairedCredentials::Probe() {
  if (probing_ || signing_in_ || removed_ || !OwnMachinesRefusal().empty()) {
    return;
  }
  probing_ = true;
  CheckTailscale(std::string(transport_->origin().host()),
                 base::BindOnce(&PairedCredentials::OnProbeTailscale,
                                weak_factory_.GetWeakPtr()));
}

void PairedCredentials::OnProbeTailscale(bool on) {
  if (!on) {
    probing_ = false;
    SetUnavailable("Tailscale is off");
    return;
  }
  TailscaleIsOn();
  transport_->Fetch("/machine", std::string(), std::nullopt, kTimeout,
                    base::BindOnce(&PairedCredentials::OnProbe,
                                   weak_factory_.GetWeakPtr()));
}

void PairedCredentials::OnProbe(MachineTransport::Response response) {
  probing_ = false;
  const std::optional<base::DictValue> info = Ok(response);
  if (!info) {
    SetUnavailable(response.status == -1 ? "offline"
                                        : "does not accept this computer");
    return;
  }
  outdated_ = info->FindBool("updateRequired").value_or(false);
  SetUnavailable(ProtocolRefusal(info->FindInt("protocol").value_or(0),
                                 info->FindInt("viewerProtocol").value_or(0),
                                 machine_.name)
                         .empty()
                     ? std::string()
                     : "needs an update");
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
    SetUnavailable("Tailscale is off");
    Fail("Tailscale is off on this computer. Turn it on, then try again.");
    return;
  }
  TailscaleIsOn();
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
  // A renewal is for a machine that answered within the hour. A check asks in
  // any case.
  if (Current() && !checking_) {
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
  outdated_ = info->FindBool("updateRequired").value_or(false);
  const std::string refusal = ProtocolRefusal(
      info->FindInt("protocol").value_or(0),
      info->FindInt("viewerProtocol").value_or(0), machine_.name);
  if (!refusal.empty()) {
    SetUnavailable("needs an update");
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
  // Only looked at: the challenge showed that the machine still knows this
  // browser, and the session stays as it is.
  if (checking_ && waiting_.empty() && Current() &&
      base::LiveTicks::Now() < renew_at_) {
    problem_.clear();
    SetUnavailable(std::string());
    Finish(std::string());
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
  problem_.clear();
  SetUnavailable(std::string());
  registry_->SetLastSeen(machine_.id);
  Finish(std::string());
}

void PairedCredentials::Renew() {
  if (used_ && Current()) {
    SignIn();
  }
}

void PairedCredentials::Refusal(const MachineTransport::Response& response) {
  // It answered, whatever it said, so no older reason holds.
  if (response.status != -1) {
    SetUnavailable(std::string());
  }
  switch (MachineErrorOf(response.body)) {
    case MachineError::kDeviceRemoved:
      removed_ = true;
      bearer_.clear();
      renew_timer_.Stop();
      Fail(RemovedText());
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
      if (response.status == -1) {
        SetUnavailable("offline");
      }
      Fail(response.status == -1
               ? NoAnswerText()
               : base::StrCat({"Could not sign in to ", machine_.name, "."}));
      return;
  }
}

void PairedCredentials::Fail(const std::string& error) {
  problem_ = error;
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
  checking_ = false;
  FinishChecks();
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

void PairedCredentials::Check(base::OnceClosure done) {
  checks_.push_back(std::move(done));
  if (removed_ || !OwnMachinesRefusal().empty()) {
    FinishChecks();
    return;
  }
  checking_ = true;
  SignIn();
}

void PairedCredentials::FinishChecks() {
  std::vector<base::OnceClosure> checks;
  checks.swap(checks_);
  for (base::OnceClosure& check : checks) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(FROM_HERE,
                                                             std::move(check));
  }
}

std::string PairedCredentials::RemovedText() const {
  return base::StrCat(
      {machine_.name,
       " no longer accepts this browser. Get a new pairing link there and add "
       "it again."});
}

// static
const char* PairedCredentials::Label(Health::State state) {
  using State = Health::State;
  switch (state) {
    case State::kConnected:
      return "Connected";
    case State::kOffline:
      return "Asleep or offline";
    case State::kNeedsUpdate:
      return "Needs an update";
    case State::kRemovedThere:
      return "Removed there";
    case State::kOtherComputer:
      return "A different computer answers";
    case State::kTailscaleOff:
      return "Tailscale is off";
    case State::kProblem:
      return "Not available";
  }
}

PairedCredentials::Health PairedCredentials::health() const {
  using State = Health::State;
  // Nothing is contacted then, so nothing else is known.
  if (const std::string refusal = OwnMachinesRefusal(); !refusal.empty()) {
    return {State::kProblem, refusal};
  }
  if (removed_) {
    return {State::kRemovedThere, RemovedText()};
  }
  if (transport_->refused_other_key()) {
    return {State::kOtherComputer, NoAnswerText()};
  }
  if (unavailable_ == "offline") {
    return {State::kOffline, NoAnswerText()};
  }
  if (unavailable_ == "Tailscale is off") {
    return {State::kTailscaleOff,
            "Tailscale is off on this computer. Turn it on, then try again."};
  }
  if (unavailable_ == "needs an update") {
    return {State::kNeedsUpdate,
            problem_.empty() ? NeedsUpdateText(machine_.name) : problem_};
  }
  if (!problem_.empty()) {
    return {State::kProblem, problem_};
  }
  if (!unavailable_.empty()) {
    return {State::kProblem,
            base::StrCat({machine_.name, " ", unavailable_, "."})};
  }
  // It still works, so tabs may still be moved there.
  if (outdated_) {
    return {State::kNeedsUpdate,
            base::StrCat({machine_.name,
                          " runs a release that is no longer safe to use. Run "
                          "`cloudchromium update` there."})};
  }
  return {};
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
  FinishChecks();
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
