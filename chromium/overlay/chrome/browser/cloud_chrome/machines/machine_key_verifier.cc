// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/machines/machine_key_verifier.h"

#include <utility>

#include "chrome/browser/cloud_chrome/machines/machine_wire.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "net/base/net_errors.h"
#include "net/cert/cert_status_flags.h"
#include "net/cert/cert_verify_result.h"
#include "net/cert/x509_certificate.h"
#include "services/network/public/mojom/url_loader_factory.mojom.h"

namespace cloud_chrome::machines {

MachineKeyVerifier::MachineKeyVerifier(std::string machine_id)
    : machine_id_(std::move(machine_id)) {}

MachineKeyVerifier::~MachineKeyVerifier() = default;

mojo::PendingRemote<cert_verifier::mojom::CertVerifierService>
MachineKeyVerifier::Bind() {
  mojo::PendingRemote<cert_verifier::mojom::CertVerifierService> remote;
  receivers_.Add(this, remote.InitWithNewPipeAndPassReceiver());
  return remote;
}

void MachineKeyVerifier::EnableNetworkAccess(
    mojo::PendingRemote<network::mojom::URLLoaderFactory> url_loader_factory,
    mojo::PendingRemote<cert_verifier::mojom::URLLoaderFactoryConnector>
        reconnector) {
  // A key needs no authority, revocation list or intermediate from anywhere.
}

void MachineKeyVerifier::Verify(
    const net::CertVerifier::RequestParams& params,
    const net::NetLogSource& net_log_source,
    mojo::PendingRemote<cert_verifier::mojom::CertVerifierRequest>
        cert_verifier_request) {
  const std::optional<std::string> id =
      params.certificate() ? MachineIdFromCertificate(*params.certificate())
                           : std::nullopt;
  if (id && machine_id_.empty()) {
    machine_id_ = *id;
  }
  const bool ours = id && *id == machine_id_;
  net::CertVerifyResult result;
  result.verified_cert = params.certificate();
  result.cert_status = ours ? 0 : net::CERT_STATUS_AUTHORITY_INVALID;
  mojo::Remote<cert_verifier::mojom::CertVerifierRequest> request(
      std::move(cert_verifier_request));
  request->Complete(result, ours ? net::OK : net::ERR_CERT_AUTHORITY_INVALID);
}

void MachineKeyVerifier::Verify2QwacBinding(
    const std::string& binding,
    const std::string& hostname,
    const scoped_refptr<net::X509Certificate>& tls_certificate,
    const net::NetLogSource& net_log_source,
    Verify2QwacBindingCallback callback) {
  std::move(callback).Run(nullptr);
}

void MachineKeyVerifier::SetConfig(const net::CertVerifier::Config& config) {}

}  // namespace cloud_chrome::machines
