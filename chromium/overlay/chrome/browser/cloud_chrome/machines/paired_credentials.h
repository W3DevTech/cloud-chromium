// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_MACHINES_PAIRED_CREDENTIALS_H_
#define CHROME_BROWSER_CLOUD_CHROME_MACHINES_PAIRED_CREDENTIALS_H_

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "chrome/browser/cloud_chrome/machines/credential_source.h"
#include "chrome/browser/cloud_chrome/machines/machine_network.h"
#include "chrome/browser/cloud_chrome/machines/machine_registry.h"
#include "chrome/browser/cloud_chrome/machines/machine_wire.h"
#include "crypto/keypair.h"

namespace cloud_chrome::machines {

// This browser's sign-in to one machine (design 3.4, steps 3 and 4): one
// bearer in memory, shared by every session with it, and one sign-in at a
// time. The bearer is renewed with itself at about 50 minutes, so that open
// pictures and the records that stop a command from running twice carry on.
class PairedCredentials {
 public:
  // How the computer was found, for a list of computers.
  struct Health {
    enum class State {
      kConnected,
      kOffline,
      kNeedsUpdate,
      kRemovedThere,
      kOtherComputer,
      kTailscaleOff,
      kProblem,
    };
    State state = State::kConnected;
    // What to do about it; empty when connected.
    std::string detail;
  };
  // The state in a few words, for a list.
  static const char* Label(Health::State state);

  PairedCredentials(MachineRegistry* registry,
                    const Machine& machine,
                    std::unique_ptr<MachineTransport> transport);
  PairedCredentials(const PairedCredentials&) = delete;
  PairedCredentials& operator=(const PairedCredentials&) = delete;
  ~PairedCredentials();

  void Get(CredentialSource::Callback callback);
  // False once `bearer` must not be used. Also starts a renewal that is due.
  bool IsCurrent(const std::string& bearer);
  void Refused(const std::string& bearer);
  double NowMs() const { return clock_.NowMs(); }
  void RefreshClock();

  MachineTransport* transport() { return transport_.get(); }
  const std::string& name() const { return machine_.name; }
  // The person gave the computer another name; what is said about it from now
  // on uses that one.
  void SetName(const std::string& name) { machine_.name = name; }
  std::string NoAnswerText() const;
  // True once the machine said that it does not know this browser any more.
  bool removed_by_machine() const { return removed_; }
  // Why a menu should not offer the machine now, in a few words, or empty. What
  // was found last: "offline" and the like is believed for a minute only.
  std::string UnavailableReason() const;
  // Asks the machine whether it answers, for the next UnavailableReason().
  void Probe();

  // For a list that shows each computer's state: asks the machine now whether
  // it answers and still knows this browser, and signs in when there is no
  // session. `done` runs once, later, when health() says what was found.
  void Check(base::OnceClosure done);
  Health health() const;

  // Ends this browser's access there. `done` gets false when the machine was
  // not told.
  void Leave(base::OnceCallback<void(bool)> done);
  // Whoever waits gets `reason`, later.
  void Abort(const std::string& reason);
  // A place for one request that the machine holds open, shared by all
  // sessions with it. Nullopt while all are taken.
  std::optional<base::ScopedClosureRunner> HoldLongPoll();
  // Renews now, as the timer does at 50 minutes.
  void RenewForTesting() { SignIn(); }
  const std::string& bearer_for_testing() const { return bearer_; }
  base::LiveTicks expires_at_for_testing() const { return expires_at_; }

 private:
  bool Current() const;
  void SignIn();
  void OnTailscale(bool on);
  void OnEncryptor(scoped_refptr<os_crypt_async::Encryptor> encryptor);
  void RequestMachine();
  void OnMachine(MachineTransport::Response response);
  void RequestChallenge();
  void OnChallenge(MachineTransport::Response response);
  void OnSession(base::LiveTicks sent, MachineTransport::Response response);
  void OnClock(MachineTransport::Response response);
  void OnProbeTailscale(bool on);
  void OnProbe(MachineTransport::Response response);
  // Empty once the machine answered.
  void SetUnavailable(const std::string& reason);
  // What was said while Tailscale was off no longer holds.
  void TailscaleIsOn();
  // A refusal or no answer at any step.
  void Refusal(const MachineTransport::Response& response);
  void Fail(const std::string& error);
  void Finish(const std::string& error);
  void FinishChecks();
  std::string RemovedText() const;
  void Renew();
  void Leaving(base::OnceCallback<void(bool)> done,
               bool again,
               Credentials credentials);
  void OnLeft(base::OnceCallback<void(bool)> done,
              bool again,
              const std::string& bearer,
              MachineTransport::Response response);
  void EndLongPoll();

  const raw_ptr<MachineRegistry> registry_;
  Machine machine_;
  const std::unique_ptr<MachineTransport> transport_;
  std::optional<crypto::keypair::PrivateKey> key_;

  std::string bearer_;
  base::LiveTicks expires_at_;
  base::LiveTicks renew_at_;
  // Used since the last sign-in: only then does the timer renew it.
  bool used_ = false;
  bool removed_ = false;
  bool signing_in_ = false;
  bool challenged_again_ = false;
  bool probing_ = false;
  bool checking_ = false;
  // It said that its release is no longer safe to use.
  bool outdated_ = false;
  std::vector<base::OnceClosure> checks_;
  // Why the last sign-in or check did not work, in a sentence.
  std::string problem_;
  std::string unavailable_;
  base::TimeTicks unavailable_since_;
  int long_polls_ = 0;
  std::vector<CredentialSource::Callback> waiting_;
  MachineClock clock_;
  base::OneShotTimer renew_timer_;
  base::WeakPtrFactory<PairedCredentials> weak_factory_{this};
};

}  // namespace cloud_chrome::machines

#endif  // CHROME_BROWSER_CLOUD_CHROME_MACHINES_PAIRED_CREDENTIALS_H_
