// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/machines/machine_network.h"

#include <utility>

#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "chrome/browser/cloud_chrome/machines/machine_wire.h"
#include "components/network_session_configurator/common/network_switches.h"
#include "content/public/browser/network_service_instance.h"
#include "net/base/ip_address.h"
#include "net/base/load_flags.h"
#include "net/base/net_errors.h"
#include "net/base/network_interfaces.h"
#include "net/http/http_request_headers.h"
#include "net/http/http_response_headers.h"
#include "net/proxy_resolution/proxy_config_with_annotation.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/network/public/cpp/network_switches.h"
#include "services/network/public/cpp/originating_process_id.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "services/network/public/cpp/wrapper_shared_url_loader_factory.h"
#include "services/network/public/mojom/fetch_api.mojom.h"
#include "services/network/public/mojom/network_context.mojom.h"
#include "services/network/public/mojom/url_loader_factory.mojom.h"
#include "services/network/public/mojom/url_response_head.mojom.h"

namespace cloud_chrome::machines {
namespace {

constexpr size_t kMaxBodyBytes = 64 * 1024;

constexpr net::NetworkTrafficAnnotationTag kTrafficAnnotation =
    net::DefineNetworkTrafficAnnotation("cloudchromium_own_machine", R"(
        semantics {
          sender: "CloudChromium own computers"
          description:
            "Pairs with and signs in to a computer the user owns, over "
            "Tailscale, to run tabs there."
          trigger: "The user pairs that computer or uses a tab on it."
          data:
            "The pairing code, this browser's device key signature and its "
            "name."
          destination: OTHER
          destination_other: "The user's own computer."
        }
        policy {
          cookies_allowed: NO
          setting: "Remove the computer in Settings > Machines."
          policy_exception_justification:
            "CloudChromium development builds have no policy for this yet."
        })");

GURL Origin(const std::string& host, uint16_t port) {
  return GURL(
      base::StrCat({"https://", host, ":", base::NumberToString(port)}));
}

bool HasTailscaleAddress() {
  net::NetworkInterfaceList interfaces;
  if (!net::GetNetworkList(&interfaces,
                           net::INCLUDE_HOST_SCOPE_VIRTUAL_INTERFACES)) {
    return true;  // Unknown: trying it says more than refusing would.
  }
  for (const net::NetworkInterface& interface : interfaces) {
    if (IsTailscaleIpv4(interface.address.ToString())) {
      return true;
    }
  }
  return false;
}

}  // namespace

std::string OwnMachinesRefusal() {
  const base::CommandLine& command_line =
      *base::CommandLine::ForCurrentProcess();
  if (command_line.HasSwitch(switches::kIgnoreCertificateErrors) ||
      command_line.HasSwitch(
          network::switches::kIgnoreCertificateErrorsSPKIList)) {
    return "This browser was started with a switch that turns certificate "
           "checks off, so it does not use your own computers. Start it "
           "without the switch.";
  }
  return std::string();
}

void CheckTailscale(const std::string& host,
                    base::OnceCallback<void(bool on)> callback) {
  if (std::optional<bool> on = MachineTestOverrides::tailscale_on()) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(std::move(callback), *on));
    return;
  }
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock()}, base::BindOnce(&HasTailscaleAddress),
      std::move(callback));
}

MachineTransport::Response::Response() = default;
MachineTransport::Response::Response(int status, std::string body)
    : status(status), body(std::move(body)) {}
MachineTransport::Response::Response(const Response&) = default;
MachineTransport::Response::~Response() = default;

struct MachineNetwork::Request {
  std::unique_ptr<network::SimpleURLLoader> loader;
  scoped_refptr<network::SharedURLLoaderFactory> factory;
  ResponseCallback callback;
};

MachineNetwork::MachineNetwork(const std::string& host,
                               uint16_t port,
                               const std::string& machine_id)
    : origin_(Origin(host, port)), verifier_(machine_id) {}

MachineNetwork::~MachineNetwork() = default;

const GURL& MachineNetwork::origin() const {
  return origin_;
}

std::string MachineNetwork::machine_id() const {
  return verifier_.machine_id();
}

bool MachineNetwork::refused_other_key() const {
  return refused_other_key_;
}

void MachineNetwork::Completed(int net_error) {
  // Only the key check gives this error. Asked per request: the network
  // service remembers what the check said and does not ask again.
  refused_other_key_ = net_error == net::ERR_CERT_AUTHORITY_INVALID;
}

network::mojom::NetworkContext* MachineNetwork::network_context() {
  if (!OwnMachinesRefusal().empty()) {
    return nullptr;
  }
  if (context_ && context_.is_connected()) {
    return context_.get();
  }
  context_.reset();
  factory_.reset();
  ++contexts_;
  auto params = network::mojom::NetworkContextParams::New();
  params->cert_verifier_params =
      network::mojom::CertVerifierServiceRemoteParams::New(verifier_.Bind(),
                                                           mojo::NullReceiver());
  params->http_cache_enabled = false;
  params->initial_proxy_config =
      net::ProxyConfigWithAnnotation::CreateDirect();
  content::CreateNetworkContextInNetworkService(
      context_.BindNewPipeAndPassReceiver(), std::move(params));
  context_.set_disconnect_handler(base::BindOnce(&MachineNetwork::Disconnected,
                                                 base::Unretained(this)));
  return context_.get();
}

scoped_refptr<network::SharedURLLoaderFactory>
MachineNetwork::loader_factory() {
  network::mojom::NetworkContext* context = network_context();
  if (!context) {
    return nullptr;
  }
  if (!factory_) {
    mojo::PendingRemote<network::mojom::URLLoaderFactory> remote;
    auto params = network::mojom::URLLoaderFactoryParams::New();
    params->process_id = network::OriginatingProcessId::browser();
    params->is_orb_enabled = false;
    context->CreateURLLoaderFactory(remote.InitWithNewPipeAndPassReceiver(),
                                    std::move(params));
    factory_ = base::MakeRefCounted<network::WrapperSharedURLLoaderFactory>(
        std::move(remote));
  }
  return factory_;
}

void MachineNetwork::Disconnected() {
  context_.reset();
  factory_.reset();
}

void MachineNetwork::Fetch(const std::string& path,
                           const std::string& bearer,
                           std::optional<std::string> body,
                           base::TimeDelta timeout,
                           ResponseCallback callback) {
  scoped_refptr<network::SharedURLLoaderFactory> factory = loader_factory();
  if (!factory) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(std::move(callback), Response()));
    return;
  }
  auto request = std::make_unique<network::ResourceRequest>();
  request->url = origin_.Resolve(path);
  request->method = body ? "POST" : "GET";
  request->credentials_mode = network::mojom::CredentialsMode::kOmit;
  request->redirect_mode = network::mojom::RedirectMode::kError;
  request->load_flags = net::LOAD_DISABLE_CACHE;
  if (!bearer.empty()) {
    request->headers.SetHeader(net::HttpRequestHeaders::kAuthorization,
                               base::StrCat({"Bearer ", bearer}));
  }
  auto pending = std::make_unique<Request>();
  pending->loader =
      network::SimpleURLLoader::Create(std::move(request), kTrafficAnnotation);
  pending->loader->SetAllowHttpErrorResults(true);
  pending->loader->SetTimeoutDuration(timeout);
  if (body) {
    pending->loader->AttachStringForUpload(std::move(*body),
                                           "application/json");
  }
  pending->factory = std::move(factory);
  pending->callback = std::move(callback);
  network::SimpleURLLoader* loader = pending->loader.get();
  network::SharedURLLoaderFactory* raw_factory = pending->factory.get();
  const int id = ++next_id_;
  requests_[id] = std::move(pending);
  loader->DownloadToString(
      raw_factory,
      base::BindOnce(&MachineNetwork::OnFetched, weak_factory_.GetWeakPtr(), id),
      kMaxBodyBytes);
}

void MachineNetwork::OnFetched(int id, std::optional<std::string> body) {
  std::unique_ptr<Request> request = std::move(requests_[id]);
  requests_.erase(id);
  const auto* head = request->loader->ResponseInfo();
  Response response;
  if (body && head && head->headers) {
    response.status = head->headers->response_code();
    response.body = std::move(*body);
  }
  Completed(request->loader->NetError());
  std::move(request->callback).Run(std::move(response));
}

}  // namespace cloud_chrome::machines
