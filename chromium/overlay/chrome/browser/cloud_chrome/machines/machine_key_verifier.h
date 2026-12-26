// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_MACHINES_MACHINE_KEY_VERIFIER_H_
#define CHROME_BROWSER_CLOUD_CHROME_MACHINES_MACHINE_KEY_VERIFIER_H_

#include <string>

#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/receiver_set.h"
#include "services/network/public/mojom/cert_verifier_service.mojom.h"
#include "services/network/public/mojom/url_loader_factory.mojom-forward.h"

namespace cloud_chrome::machines {

// The certificate check of one machine's network context: it accepts the
// machine's own key and nothing else, whatever authority signed the
// certificate, and never uses the network. It runs before anything is sent, on
// every connection of that context.
class MachineKeyVerifier : public cert_verifier::mojom::CertVerifierService {
 public:
  // With an empty `machine_id`, as for a typed address, the first key seen is
  // kept and from then on only that one is accepted.
  explicit MachineKeyVerifier(std::string machine_id);
  MachineKeyVerifier(const MachineKeyVerifier&) = delete;
  MachineKeyVerifier& operator=(const MachineKeyVerifier&) = delete;
  ~MachineKeyVerifier() override;

  mojo::PendingRemote<cert_verifier::mojom::CertVerifierService> Bind();

  const std::string& machine_id() const { return machine_id_; }

 private:
  // cert_verifier::mojom::CertVerifierService:
  void EnableNetworkAccess(
      mojo::PendingRemote<network::mojom::URLLoaderFactory> url_loader_factory,
      mojo::PendingRemote<cert_verifier::mojom::URLLoaderFactoryConnector>
          reconnector) override;
  void Verify(const net::CertVerifier::RequestParams& params,
              const net::NetLogSource& net_log_source,
              mojo::PendingRemote<cert_verifier::mojom::CertVerifierRequest>
                  cert_verifier_request) override;
  void Verify2QwacBinding(
      const std::string& binding,
      const std::string& hostname,
      const scoped_refptr<net::X509Certificate>& tls_certificate,
      const net::NetLogSource& net_log_source,
      Verify2QwacBindingCallback callback) override;
  void SetConfig(const net::CertVerifier::Config& config) override;

  std::string machine_id_;
  mojo::ReceiverSet<cert_verifier::mojom::CertVerifierService> receivers_;
};

}  // namespace cloud_chrome::machines

#endif  // CHROME_BROWSER_CLOUD_CHROME_MACHINES_MACHINE_KEY_VERIFIER_H_
