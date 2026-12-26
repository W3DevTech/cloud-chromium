// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_MACHINES_MACHINE_PAIRING_H_
#define CHROME_BROWSER_CLOUD_CHROME_MACHINES_MACHINE_PAIRING_H_

#include <cstdint>
#include <memory>
#include <string>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/types/expected.h"
#include "chrome/browser/cloud_chrome/machines/machine_network.h"
#include "chrome/browser/cloud_chrome/machines/machine_registry.h"

namespace os_crypt_async {
class Encryptor;
}  // namespace os_crypt_async

namespace cloud_chrome::machines {

// Pairing with one computer (design 3.4, steps 1 and 2): first reach it and
// show the person what answers, then, after they agree, give it this
// browser's key with the code. Destroying it cancels.
class MachinePairing {
 public:
  // What answered, for the person to confirm.
  struct Offer {
    std::string machine_id;
    std::string name;
    std::string host;
    uint16_t port = 0;
    // The start of the machine id, which `cloudchromium status` also shows.
    std::string short_id;
    // Already in the list: pairing again keeps its name and key.
    bool known = false;
  };
  using OfferResult = base::expected<Offer, std::string>;
  using OfferCallback = base::OnceCallback<void(OfferResult)>;
  using Result = base::expected<Machine, std::string>;
  using ResultCallback = base::OnceCallback<void(Result)>;

  explicit MachinePairing(MachineRegistry* registry);
  MachinePairing(const MachinePairing&) = delete;
  MachinePairing& operator=(const MachinePairing&) = delete;
  ~MachinePairing();

  // From a pairing link. One Start or StartTyped per object.
  void Start(const std::string& link, OfferCallback callback);
  // From `address:port` and a code, typed by hand: no key is known yet.
  void StartTyped(const std::string& address,
                  const std::string& code,
                  OfferCallback callback);
  // After an offer. `device_name` is what the machine calls this browser.
  void Confirm(const std::string& device_name, ResultCallback callback);
  // The machine no longer takes this code: a new link is needed.
  bool code_refused() const { return code_refused_; }

 private:
  void Reach(const std::string& host,
             uint16_t port,
             const std::string& machine_id);
  void OnTailscale(bool on);
  void OnMachine(MachineTransport::Response response);
  void OnEncryptor(scoped_refptr<os_crypt_async::Encryptor> encryptor);
  void Redeem();
  void OnRedeemed(MachineTransport::Response response);
  void FailOffer(const std::string& error);
  void Fail(const std::string& error);
  std::string NoAnswerText() const;

  const raw_ptr<MachineRegistry> registry_;
  std::unique_ptr<MachineTransport> transport_;
  OfferCallback offer_callback_;
  ResultCallback result_callback_;
  Offer offer_;
  // Kept until the answer; never logged.
  std::string code_;
  std::string device_name_;
  std::string request_;
  Machine machine_;
  int attempts_ = 0;
  bool code_refused_ = false;
  base::WeakPtrFactory<MachinePairing> weak_factory_{this};
};

}  // namespace cloud_chrome::machines

#endif  // CHROME_BROWSER_CLOUD_CHROME_MACHINES_MACHINE_PAIRING_H_
