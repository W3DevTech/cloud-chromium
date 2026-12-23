// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/webui/cloud_chrome_remote/cloud_chrome_login_handler.h"

#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_file.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/strings/escape.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "base/unguessable_token.h"
#include "base/uuid.h"
#include "build/build_config.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/account/cloud_account_service.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_control_client.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_control_service.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_control_session.h"
#include "chrome/browser/cloud_chrome/cloud_browsing.h"
#include "chrome/browser/cloud_chrome/launcher/cloud_launcher_client.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "chrome/browser/global_features.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/webui/cloud_chrome_remote/worker_origin.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/page_navigator.h"
#include "content/public/browser/storage_partition.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_ui.h"
#include "net/base/load_flags.h"
#include "net/http/http_response_headers.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/window_open_disposition.h"
#include "url/gurl.h"
#include "url/origin.h"

#if BUILDFLAG(IS_LINUX) || BUILDFLAG(IS_MAC)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace cloud_chrome::remote {
using cloud_chrome::spaces::SpaceControlLeaseRegistry;
namespace {

constexpr char kProductOriginSwitch[] = "cloud-chrome-product-origin";
constexpr char kNativeBridgeTokenFileSwitch[] =
    "cloud-chrome-native-bridge-token-file";
constexpr size_t kMaxNativeBridgeTokenBytes = 256;
constexpr base::TimeDelta kNativeControlPollInterval = base::Seconds(2);

std::optional<std::string> ReadNativeBridgeToken() {
#if BUILDFLAG(IS_LINUX) || BUILDFLAG(IS_MAC)
  const std::string configured =
      base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
          kNativeBridgeTokenFileSwitch);
  if (configured.empty()) {
    return std::nullopt;
  }
  const base::FilePath token_path = base::FilePath::FromUTF8Unsafe(configured);
  if (!token_path.IsAbsolute() || token_path.BaseName().empty() ||
      token_path.ReferencesParent() || token_path.BaseName().value() == "." ||
      token_path.BaseName().value() == ".." ||
      token_path.BaseName().value().find('/') != std::string::npos) {
    return std::nullopt;
  }
  base::ScopedFD directory(
      open(token_path.DirName().value().c_str(),
           O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW));
  if (!directory.is_valid()) {
    return std::nullopt;
  }
  struct stat directory_info = {};
  if (fstat(directory.get(), &directory_info) != 0 ||
      !S_ISDIR(directory_info.st_mode) || directory_info.st_uid != geteuid() ||
      (directory_info.st_mode & 0777) != 0700) {
    return std::nullopt;
  }
  base::ScopedFD token_file(openat(directory.get(),
                                   token_path.BaseName().value().c_str(),
                                   O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
  if (!token_file.is_valid()) {
    return std::nullopt;
  }
  struct stat token_info = {};
  if (fstat(token_file.get(), &token_info) != 0 ||
      !S_ISREG(token_info.st_mode) || token_info.st_uid != geteuid() ||
      (token_info.st_mode & 0777) != 0600 || token_info.st_size <= 0 ||
      token_info.st_size > static_cast<off_t>(kMaxNativeBridgeTokenBytes)) {
    return std::nullopt;
  }
  std::string token(static_cast<size_t>(token_info.st_size), '\0');
  if (!base::ReadFromFD(token_file.get(), base::span(token))) {
    return std::nullopt;
  }
  if (token.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuv"
                              "wxyz0123456789._~-") != std::string::npos) {
    return std::nullopt;
  }
  return token;
#else
  return std::nullopt;
#endif
}

std::optional<uint64_t> ReadSafeUnsigned(const base::Value* value) {
  if (!value) {
    return std::nullopt;
  }
  if (const std::optional<int> integer = value->GetIfInt()) {
    if (*integer < 0) {
      return std::nullopt;
    }
    return static_cast<uint64_t>(*integer);
  }
  const std::optional<double> number = value->GetIfDouble();
  if (!number || !std::isfinite(*number) || *number < 0 ||
      std::trunc(*number) != *number || *number > 9007199254740991.0) {
    return std::nullopt;
  }
  return static_cast<uint64_t>(*number);
}

constexpr net::NetworkTrafficAnnotationTag kLoginTrafficAnnotation =
    net::DefineNetworkTrafficAnnotation("cloud_chrome_product_login", R"(
      semantics {
        sender: "Cloud Chromium product sign-in"
        description:
          "Completes the Cloud Chromium product login through its configured "
          "control-plane origin."
        trigger: "The user chooses sign in, sign out, or Space pairing in the native viewer; the browser polls control transitions while paired."
        data: "OIDC authorization code, product session, or a scoped native Space pairing and control lease."
        destination: OTHER
        destination_other:
          "The product control-plane origin configured by the browser operator."
      }
      policy {
        cookies_allowed: NO
        setting: "This request is only made by an explicit sign-in action."
        policy_exception_justification:
          "Product authentication is required to use the registered viewer."
      })");

std::optional<GURL> ProductOrigin() {
  const std::string configured =
      base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
          kProductOriginSwitch);
  if (configured.empty() ||
      configured.find_first_of("@\\ \t\r\n?#") != std::string::npos) {
    return std::nullopt;
  }
  const GURL url(configured);
  if (!url.is_valid() || url.has_username() || url.has_password() ||
      url.has_query() || url.has_ref() || url.path() != "/") {
    return std::nullopt;
  }
  if ((url.SchemeIs("https") && url.has_host()) ||
      (url.SchemeIs("http") && url.HostIsIPAddress() &&
       url.host() == "127.0.0.1" && url.has_port())) {
    GURL origin(url::Origin::Create(url).Serialize());
    const auto worker = cloud_chrome::remote::ParseWorkerOrigin(
        base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
            "cloud-chrome-remote-worker-origin"));
    if (worker && worker->https == url::Origin::Create(origin).Serialize()) {
      return origin;
    }
  }
  return std::nullopt;
}

}  // namespace

CloudChromeLoginHandler::CloudChromeLoginHandler(
    content::WebUI* web_ui,
    mojo::PendingReceiver<mojom::PageHandler> receiver)
    : web_ui_(web_ui),
      receiver_(this, std::move(receiver)),
      native_command_consumer_id_(base::UnguessableToken::Create().ToString()) {
}
CloudChromeLoginHandler::~CloudChromeLoginHandler() {
  native_control_poll_timer_.Stop();
  StopAgentControl();
  if (g_browser_process && g_browser_process->GetFeatures()) {
    if (auto* service =
            g_browser_process->GetFeatures()->space_browser_service()) {
      service->ReleaseNativeCommandConsumer(paired_local_space_id_,
                                            native_command_consumer_id_);
    }
  }
  if (!paired_local_space_id_.empty() && web_ui_ && web_ui_->GetWebContents()) {
    auto* profile = Profile::FromBrowserContext(
        web_ui_->GetWebContents()->GetBrowserContext());
    if (g_browser_process && g_browser_process->GetFeatures() && profile) {
      if (auto* service =
              g_browser_process->GetFeatures()->space_browser_service()) {
        service->ClearProductControlLeaseForLocalSpace(
            paired_local_space_id_);
      }
    }
  }
  // The account session belongs to CloudAccountService and outlives this page;
  // it is revoked only by an explicit sign-out.
  if (account_sign_in_pending_) {
    if (auto* account = cloud_chrome::account::CloudAccountService::Get()) {
      account->CancelSignIn();
    }
  }
}

void CloudChromeLoginHandler::ListLocalMoveSources(
    ListLocalMoveSourcesCallback callback) {
  std::vector<mojom::NativeMoveSourcePtr> result;
  auto* profile = web_ui_ && web_ui_->GetWebContents()
                      ? Profile::FromBrowserContext(
                            web_ui_->GetWebContents()->GetBrowserContext())
                      : nullptr;
  auto* service =
      g_browser_process && g_browser_process->GetFeatures()
          ? g_browser_process->GetFeatures()->space_browser_service()
          : nullptr;
  if (!profile || !service || session_id_.empty() || sign_out_callback_ ||
      paired_channel_token_.empty() || !native_page_runtime_) {
    std::move(callback).Run(std::move(result), false);
    return;
  }
  const auto lease = service->control_leases()->GetLease(paired_local_space_id_);
  if (!lease || !ValidateCurrentHumanLease(paired_product_space_id_,
                                           lease->epoch)) {
    std::move(callback).Run(std::move(result), false);
    return;
  }
  auto sources = native_page_runtime_->ListTransferSources(
      profile, lease->principal_id, lease->epoch);
  if (!sources.has_value()) {
    std::move(callback).Run(std::move(result), false);
    return;
  }
  // Old offers are disposable, but a pending move retains its original source
  // identity until the transfer reaches a terminal phase.
  for (auto it = native_move_sources_.begin();
       it != native_move_sources_.end();) {
    const bool active = std::any_of(
        local_moves_.begin(), local_moves_.end(), [&](const auto& move) {
          return !move.second.terminal &&
                 move.second.source_handle == it->first;
        });
    if (!active) {
      it = native_move_sources_.erase(it);
    } else {
      ++it;
    }
  }
  native_move_source_order_.erase(
      std::remove_if(native_move_source_order_.begin(),
                     native_move_source_order_.end(), [&](const auto& handle) {
                       return !native_move_sources_.contains(handle);
                     }),
      native_move_source_order_.end());
  constexpr size_t kMaxMoveSources = 128;
  bool truncated = sources->size() > kMaxMoveSources;
  if (sources->size() > kMaxMoveSources) {
    sources->resize(kMaxMoveSources);
  }
  for (auto& source : *sources) {
    if (native_move_sources_.size() >= kMaxMoveSources) {
      truncated = true;
      break;
    }
    const std::string handle = base::Uuid::GenerateRandomV4().AsLowercaseString();
    NativeMoveSourceState state;
    state.handle = handle;
    state.page_id = std::move(source.page_id);
    state.title = std::move(source.title);
    state.url = std::move(source.url);
    state.document_identity = std::move(source.document_identity);
    state.tab_generation = source.tab_generation;
    state.epoch = lease->epoch;
    state.runtime_generation = paired_runtime_generation_;
    state.product_space_id = paired_product_space_id_;
    state.local_space_id = paired_local_space_id_;
    state.profile_ref = paired_profile_ref_;
    state.channel_token = paired_channel_token_;
    state.native_instance_id = service->native_instance_id();
    native_move_sources_.emplace(handle, state);
    native_move_source_order_.push_back(handle);
    result.push_back(mojom::NativeMoveSource::New(
        handle, state.title.empty() ? state.url : state.title, state.url));
  }
  std::move(callback).Run(std::move(result), truncated);
}

void CloudChromeLoginHandler::BeginLocalMove(
    const std::string& source_handle,
    const std::string& destination_space_id,
    BeginLocalMoveCallback callback) {
  const auto source = native_move_sources_.find(source_handle);
  auto* service =
      g_browser_process && g_browser_process->GetFeatures()
          ? g_browser_process->GetFeatures()->space_browser_service()
          : nullptr;
  if (source == native_move_sources_.end() || destination_space_id.empty() ||
      destination_space_id.size() > 128 ||
      destination_space_id == paired_product_space_id_ || !service ||
      session_id_.empty() || sign_out_callback_ ||
      !ValidateCurrentHumanLease(source->second.product_space_id,
                                 source->second.epoch)) {
    std::move(callback).Run(false, "");
    return;
  }
  while (local_moves_.size() >= 32) {
    auto terminal = std::find_if(
        local_move_order_.begin(), local_move_order_.end(),
        [&](const std::string& id) {
          const auto it = local_moves_.find(id);
          return it != local_moves_.end() && it->second.terminal;
        });
    if (terminal == local_move_order_.end()) {
      std::move(callback).Run(false, "");
      return;
    }
    completed_local_move_closes_.erase(*terminal);
    local_moves_.erase(*terminal);
    local_move_order_.erase(terminal);
  }
  const auto binding = service->GetNativeSpaceBinding(paired_local_space_id_);
  if (!binding || binding->product_space_id != source->second.product_space_id ||
      binding->local_space_id != source->second.local_space_id ||
      binding->profile_ref != source->second.profile_ref ||
      binding->channel_token != source->second.channel_token ||
      binding->native_instance_id != source->second.native_instance_id ||
      binding->runtime_generation != source->second.runtime_generation) {
    std::move(callback).Run(false, "");
    return;
  }
  const std::string transfer_id = base::Uuid::GenerateRandomV4().AsLowercaseString();
  local_moves_.emplace(
      transfer_id, LocalMoveState{source_handle, destination_space_id, false});
  local_move_order_.push_back(transfer_id);
  std::move(callback).Run(true, transfer_id);
}

void CloudChromeLoginHandler::RunLocalMove(
    const std::string& transfer_id,
    const std::string& action,
    RunLocalMoveCallback callback) {
  const auto move = local_moves_.find(transfer_id);
  const auto source = move == local_moves_.end()
                          ? native_move_sources_.end()
                          : native_move_sources_.find(move->second.source_handle);
  if (move == local_moves_.end() || source == native_move_sources_.end() ||
      (action != "start" && action != "status" && action != "cancel" &&
       action != "retry") || session_id_.empty() || sign_out_callback_ ||
      !ValidateCurrentHumanLease(source->second.product_space_id,
                                 source->second.epoch)) {
    std::move(callback).Run(
        mojom::NativeMoveResult::New(false, 0, transfer_id, ""));
    return;
  }
  RequestNativeTransfer(
      transfer_id, action,
      base::BindOnce(
          [](base::WeakPtr<CloudChromeLoginHandler> handler,
             std::string transfer_id, RunLocalMoveCallback callback, int status,
             std::string response_body) {
            if (handler && status == 200) {
              const auto parsed =
                  base::JSONReader::ReadDict(response_body, base::JSON_PARSE_RFC);
              const std::string* phase =
                  parsed ? parsed->FindString("phase") : nullptr;
              if (phase && (*phase == "completed" || *phase == "failed" ||
                            *phase == "cancelled")) {
                const auto move = handler->local_moves_.find(transfer_id);
                if (move != handler->local_moves_.end()) {
                  move->second.terminal = true;
                }
                handler->completed_local_move_closes_.erase(transfer_id);
                auto& order = handler->completed_local_move_close_order_;
                order.erase(std::remove(order.begin(), order.end(), transfer_id),
                            order.end());
              }
            }
            std::move(callback).Run(mojom::NativeMoveResult::New(
                status == 200, status, std::move(transfer_id),
                std::move(response_body)));
          },
          weak_factory_.GetWeakPtr(), transfer_id, std::move(callback)));
}

bool CloudChromeLoginHandler::ValidateCurrentHumanLease(
    std::string_view expected_space_id,
    uint64_t expected_epoch) const {
  if (session_id_.empty() || subject_id_.empty() || sign_out_callback_ ||
      expected_space_id.empty() || expected_space_id != paired_product_space_id_ ||
      paired_channel_token_.empty() || paired_profile_ref_.empty()) {
    return false;
  }
  auto* profile = web_ui_ && web_ui_->GetWebContents()
                      ? Profile::FromBrowserContext(
                            web_ui_->GetWebContents()->GetBrowserContext())
                      : nullptr;
  auto* service =
      g_browser_process && g_browser_process->GetFeatures()
          ? g_browser_process->GetFeatures()->space_browser_service()
          : nullptr;
  const auto binding = service ? service->GetNativeSpaceBinding(
                                     paired_local_space_id_)
                               : std::nullopt;
  // SP-05: the pairing belongs to this page's window Space, not to whichever
  // Space the profile happens to resolve to first.
  const auto local_space =
      service && web_ui_ && web_ui_->GetWebContents()
          ? service->GetSpaceForWebContents(web_ui_->GetWebContents())
          : std::nullopt;
  const auto lease = service && service->control_leases()
                         ? service->control_leases()->GetLease(
                               paired_local_space_id_)
                         : std::nullopt;
  return profile && service && binding && local_space &&
         *local_space == paired_local_space_id_ &&
         profile->GetPath().AsUTF8Unsafe() == paired_profile_ref_ &&
         binding->product_space_id == paired_product_space_id_ &&
         binding->local_space_id == paired_local_space_id_ &&
         binding->profile_ref == paired_profile_ref_ &&
         binding->channel_token == paired_channel_token_ &&
         binding->native_instance_id == service->native_instance_id() &&
         binding->runtime_generation == paired_runtime_generation_ && lease &&
         lease->holder == SpaceControlLeaseRegistry::Holder::kHuman &&
         lease->principal_id == subject_id_ && lease->epoch == expected_epoch &&
         lease->runtime_generation == paired_runtime_generation_ &&
         lease->expires_at > base::Time::Now();
}

void CloudChromeLoginHandler::RequestNativeTransfer(
    const std::string& transfer_id,
    const std::string& action,
    base::OnceCallback<void(int, std::string)> callback) {
  const auto move = local_moves_.find(transfer_id);
  const auto source = move == local_moves_.end()
                          ? native_move_sources_.end()
                          : native_move_sources_.find(move->second.source_handle);
  auto* service =
      g_browser_process && g_browser_process->GetFeatures()
          ? g_browser_process->GetFeatures()->space_browser_service()
          : nullptr;
  const auto origin = CurrentProductOrigin();
  if (!service || !origin || source == native_move_sources_.end() ||
      native_bridge_token_.empty() || session_id_.empty()) {
    std::move(callback).Run(0, "");
    return;
  }
  base::DictValue body;
  body.Set("spaceId", source->second.product_space_id);
  body.Set("localSpaceId", source->second.local_space_id);
  body.Set("nativeInstanceId", source->second.native_instance_id);
  body.Set("channelToken", source->second.channel_token);
  body.Set("sourceHandle", source->second.handle);
  body.Set("destinationSpaceId", move->second.destination_space_id);
  body.Set("transferId", transfer_id);
  body.Set("action", action);
  std::string serialized;
  if (!base::JSONWriter::Write(body, &serialized)) {
    std::move(callback).Run(0, "");
    return;
  }
  auto request = std::make_unique<network::ResourceRequest>();
  request->url = origin->Resolve("/product/native-spaces/transfers");
  request->method = "POST";
  request->credentials_mode = network::mojom::CredentialsMode::kOmit;
  request->redirect_mode = network::mojom::RedirectMode::kError;
  request->load_flags = net::LOAD_DISABLE_CACHE;
  request->headers.SetHeader("Authorization", "Bearer " + session_id_);
  request->headers.SetHeader("x-cloud-chrome-native-bridge",
                             native_bridge_token_);
  request->headers.SetHeader("Content-Type", "application/json");
  auto loader = network::SimpleURLLoader::Create(std::move(request),
                                                  kLoginTrafficAnnotation);
  loader->SetAllowHttpErrorResults(true);
  loader->SetTimeoutDuration(base::Seconds(65));
  loader->AttachStringForUpload(std::move(serialized), "application/json");
  uint32_t request_id = ++next_native_transfer_request_id_;
  while (native_transfer_requests_.contains(request_id)) {
    request_id = ++next_native_transfer_request_id_;
  }
  auto* loader_ptr = loader.get();
  native_transfer_requests_.emplace(
      request_id, PendingNativeTransferRequest{std::move(loader),
                                                std::move(callback)});
  auto factory = web_ui_->GetWebContents()
                     ->GetBrowserContext()
                     ->GetDefaultStoragePartition()
                     ->GetURLLoaderFactoryForBrowserProcess();
  loader_ptr->DownloadToString(
      factory.get(),
      base::BindOnce(&CloudChromeLoginHandler::OnNativeTransferResponse,
                     weak_factory_.GetWeakPtr(), request_id),
      64 * 1024);
}

void CloudChromeLoginHandler::OnNativeTransferResponse(
    uint32_t request_id,
    std::optional<std::string> response_body) {
  const auto it = native_transfer_requests_.find(request_id);
  if (it == native_transfer_requests_.end()) {
    return;
  }
  PendingNativeTransferRequest pending = std::move(it->second);
  native_transfer_requests_.erase(it);
  const auto* response = pending.loader->ResponseInfo();
  const int status = response && response->headers
                         ? response->headers->response_code()
                         : 0;
  std::move(pending.callback).Run(status,
                                  response_body.value_or(std::string()));
}

void CloudChromeLoginHandler::CancelNativeTransferRequests() {
  auto pending = std::move(native_transfer_requests_);
  native_transfer_requests_.clear();
  for (auto& [request_id, request] : pending) {
    std::move(request.callback).Run(0, "");
  }
}

void CloudChromeLoginHandler::ViewerRequest(uint32_t request_id,
                                            mojom::ViewerOperation operation,
                                            const std::string& transfer_id,
                                            const std::string& body,
                                            ViewerRequestCallback callback) {
  constexpr size_t kMaxJsonBytes = 512 * 1024;
  const auto origin = CurrentProductOrigin();
  if (!origin || url::Origin::Create(*origin).Serialize() != product_origin_ ||
      session_id_.empty() || sign_out_callback_ ||
      viewer_requests_.size() >= 16 || viewer_requests_.contains(request_id) ||
      body.size() > kMaxJsonBytes) {
    std::move(callback).Run(0, "");
    return;
  }
  std::string path;
  bool post = false;
  switch (operation) {
    case mojom::ViewerOperation::kOpenViewer:
      path = "/viewer/session";
      post = true;
      break;
    case mojom::ViewerOperation::kViewerCommand:
      path = "/viewer/command";
      post = true;
      break;
    case mojom::ViewerOperation::kListSpaces:
      path = "/product/spaces";
      break;
    case mojom::ViewerOperation::kMoveTab:
      path = "/transfers";
      post = true;
      break;
    case mojom::ViewerOperation::kReadMove: {
      const auto id = base::Uuid::ParseLowercase(transfer_id);
      if (!id.is_valid()) {
        std::move(callback).Run(0, "");
        return;
      }
      path = "/transfers/" + id.AsLowercaseString();
      break;
    }
  }
  if ((operation != mojom::ViewerOperation::kReadMove &&
       !transfer_id.empty()) ||
      (post
           ? !base::JSONReader::ReadDict(body, base::JSON_PARSE_RFC).has_value()
           : !body.empty())) {
    std::move(callback).Run(0, "");
    return;
  }

  std::string open_space_id;
  if (operation == mojom::ViewerOperation::kOpenViewer) {
    const auto parsed = base::JSONReader::ReadDict(body, base::JSON_PARSE_RFC);
    const std::string* space = parsed ? parsed->FindString("spaceId") : nullptr;
    if (space && !space->empty() && space->size() <= 128) {
      open_space_id = *space;
    }
  }

  auto request = std::make_unique<network::ResourceRequest>();
  request->url = origin->Resolve(path);
  request->method = post ? "POST" : "GET";
  request->credentials_mode = network::mojom::CredentialsMode::kOmit;
  request->redirect_mode = network::mojom::RedirectMode::kError;
  request->load_flags = net::LOAD_DISABLE_CACHE;
  request->headers.SetHeader("Authorization", "Bearer " + session_id_);
  constexpr auto annotation =
      net::DefineNetworkTrafficAnnotation("cloud_chrome_remote_viewer", R"(
      semantics {
        sender: "Cloud Chromium remote tab viewer"
        description: "Displays and controls the selected remote browser tab."
        trigger: "A signed-in user connects a viewer, interacts with the remote tab or moves a tab."
        data: "Product session, selected Space and page, control input and explicitly selected file data."
        destination: OTHER
        destination_other: "The product worker origin configured by the browser operator."
      }
      policy {
        cookies_allowed: NO
        setting: "Disconnect the viewer or sign out to stop viewer requests."
        policy_exception_justification: "Access requires explicit product configuration and user sign-in."
      })");
  auto loader =
      network::SimpleURLLoader::Create(std::move(request), annotation);
  loader->SetAllowHttpErrorResults(true);
  loader->SetTimeoutDuration(base::Seconds(32));
  if (post) {
    loader->AttachStringForUpload(body, "application/json");
  }
  auto* raw_loader = loader.get();
  viewer_requests_.emplace(
      request_id, PendingViewerRequest{std::move(loader), std::move(callback),
                                       std::move(open_space_id)});
  auto factory = web_ui_->GetWebContents()
                     ->GetBrowserContext()
                     ->GetDefaultStoragePartition()
                     ->GetURLLoaderFactoryForBrowserProcess();
  raw_loader->DownloadToString(
      factory.get(),
      base::BindOnce(&CloudChromeLoginHandler::OnViewerResponse,
                     weak_factory_.GetWeakPtr(), request_id),
      kMaxJsonBytes);
}

void CloudChromeLoginHandler::OnViewerResponse(
    uint32_t request_id,
    std::optional<std::string> body) {
  auto it = viewer_requests_.find(request_id);
  if (it == viewer_requests_.end()) {
    return;
  }
  auto pending = std::move(it->second);
  viewer_requests_.erase(it);
  const auto* response = pending.loader->ResponseInfo();
  const int status = body && response && response->headers
                         ? response->headers->response_code()
                         : 0;
  if (status == 200 && !pending.open_space_id.empty() &&
      agent_control_space_id_.empty()) {
    // The window now shows a cloud Space: follow who is in control of it.
    StartAgentControl(pending.open_space_id);
  }
  std::move(pending.callback).Run(status, body.value_or(""));
}

void CloudChromeLoginHandler::CancelViewerRequest(uint32_t request_id) {
  auto it = viewer_requests_.find(request_id);
  if (it == viewer_requests_.end()) {
    return;
  }
  auto callback = std::move(it->second.callback);
  viewer_requests_.erase(it);
  std::move(callback).Run(0, "");
}

void CloudChromeLoginHandler::SignIn(SignInCallback callback) {
  if (sign_in_callback_ || !session_id_.empty()) {
    return;
  }
  sign_in_callback_ = std::move(callback);
  last_sign_in_message_.clear();
  message_names_sender_ = false;
  const auto origin = CurrentProductOrigin();
  if (!origin) {
    // No launch switches: this install's own sandbox from the launcher (D6).
    auto* client = cloud_chrome::launcher::CloudLauncherClient::Get();
    auto* profile = web_ui_ && web_ui_->GetWebContents()
                        ? Profile::FromBrowserContext(
                              web_ui_->GetWebContents()->GetBrowserContext())
                        : nullptr;
    if (!client || !profile || !cloud_chrome::IsCloudBrowsingEnabled(profile)) {
      last_sign_in_message_ =
          "Turn on Cloud browsing in Settings > Labs to use the cloud.";
      RejectLogin("Product sign-in is not configured");
      return;
    }
    client->EnsureSandbox(base::BindOnce(
        &CloudChromeLoginHandler::OnLauncherSandbox,
        weak_factory_.GetWeakPtr()));
    return;
  }
  // A pinned worker: the browser-wide account signs in (or is already signed
  // in from an earlier page or run) and this page uses that session.
  auto* account = cloud_chrome::account::CloudAccountService::Get();
  if (!account) {
    RejectLogin("Product sign-in is not configured");
    return;
  }
  product_origin_ = url::Origin::Create(*origin).Serialize();
  account->WhenLoaded(base::BindOnce(&CloudChromeLoginHandler::OnAccountLoaded,
                                     weak_factory_.GetWeakPtr()));
}

void CloudChromeLoginHandler::OnAccountLoaded() {
  auto* account = cloud_chrome::account::CloudAccountService::Get();
  if (!sign_in_callback_ || !account) {
    return;  // Canceled meanwhile.
  }
  if (account->session_valid() &&
      url::Origin::Create(account->product_origin()).Serialize() ==
          product_origin_) {
    OnAccountSignIn(true, std::string());
    return;
  }
  account_sign_in_pending_ = true;
  account->SignIn(
      base::BindOnce(
          [](base::WeakPtr<CloudChromeLoginHandler> handler,
             const GURL& authorization) {
            if (handler && handler->web_ui_ &&
                handler->web_ui_->GetWebContents()) {
              handler->web_ui_->GetWebContents()->OpenURL(
                  content::OpenURLParams(
                      authorization, content::Referrer(),
                      WindowOpenDisposition::kNewForegroundTab,
                      ui::PAGE_TRANSITION_LINK, false),
                  /*navigation_handle_callback=*/{});
            }
          },
          weak_factory_.GetWeakPtr()),
      base::BindOnce(&CloudChromeLoginHandler::OnAccountSignIn,
                     weak_factory_.GetWeakPtr()));
}

void CloudChromeLoginHandler::OnAccountSignIn(bool success,
                                              const std::string& message) {
  account_sign_in_pending_ = false;
  auto* account = cloud_chrome::account::CloudAccountService::Get();
  if (!sign_in_callback_) {
    return;
  }
  if (!success || !account || !account->session_valid()) {
    last_sign_in_message_ = message;
    RejectLogin(message.empty() ? "Product sign-in could not be completed"
                                : message);
    return;
  }
  session_id_ = account->session_token();
  subject_id_ = account->subject_id();
  auto session = mojom::ProductSession::New();
  session->subject_id = subject_id_;
  session->expires_at_ms = account->expires_at().InMillisecondsFSinceUnixEpoch();
  session->credential_type = "product-session";
  std::move(sign_in_callback_).Run(std::move(session));
  ReattachNativeSpace();
}

void CloudChromeLoginHandler::SignOut(SignOutCallback callback) {
  if (sign_out_callback_) {
    return;
  }
  sign_out_callback_ = std::move(callback);
  while (!viewer_requests_.empty()) {
    CancelViewerRequest(viewer_requests_.begin()->first);
  }
  if (session_id_.empty()) {
    std::move(sign_out_callback_).Run(true);
    return;
  }
  if (launcher_mode_) {
    // The install token stays valid; this page just disconnects.
    native_control_poll_timer_.Stop();
    StopAgentControl();
    native_control_poll_in_flight_ = false;
    CancelNativeTransferRequests();
    CancelJsonRequests();
    session_id_.clear();
    subject_id_.clear();
    launcher_mode_ = false;
    launcher_worker_origin_ = GURL();
    launcher_bridge_token_.clear();
    std::move(sign_out_callback_).Run(true);
    return;
  }
  native_control_poll_timer_.Stop();
  native_control_poll_in_flight_ = false;
  StopAgentControl();
  CancelNativeTransferRequests();
  CancelJsonRequests();
  // The account service revokes the session; the page's own state is cleared
  // once that is confirmed.
  auto* account = cloud_chrome::account::CloudAccountService::Get();
  if (!account) {
    OnLogout(false);
    return;
  }
  account->SignOut(base::BindOnce(&CloudChromeLoginHandler::OnLogout,
                                  weak_factory_.GetWeakPtr()));
}

void CloudChromeLoginHandler::CreateAndPairNativeSpace(
    CreateAndPairNativeSpaceCallback callback) {
  if (session_id_.empty() || pairing_callback_ || loader_) {
    std::move(callback).Run(mojom::NativePairingResult::New(
        false, "not_signed_in_or_pairing_busy", "", "", "", false));
    return;
  }
  const std::optional<std::string> bridge_token = CurrentBridgeToken();
  auto* profile = web_ui_ && web_ui_->GetWebContents()
                      ? Profile::FromBrowserContext(
                            web_ui_->GetWebContents()->GetBrowserContext())
                      : nullptr;
  auto* service =
      g_browser_process && g_browser_process->GetFeatures()
          ? g_browser_process->GetFeatures()->space_browser_service()
          : nullptr;
  const std::optional<std::string> local_space_id =
      service ? service->GetSpaceForWebContents(
                    web_ui_ ? web_ui_->GetWebContents() : nullptr)
              : std::nullopt;
  if (!bridge_token || !profile || !local_space_id ||
      CurrentProductOrigin() == std::nullopt) {
    std::move(callback).Run(mojom::NativePairingResult::New(
        false, "native_pairing_unavailable", "", "", "", false));
    return;
  }
  native_bridge_token_ = *bridge_token;
  pairing_callback_ = std::move(callback);
  RequestJson("POST", "/product/native-spaces/create", base::DictValue(), 201,
              base::BindOnce(&CloudChromeLoginHandler::OnCreateNativeSpace,
                             weak_factory_.GetWeakPtr()));
}

void CloudChromeLoginHandler::OnCreateNativeSpace(
    std::optional<std::string> response_body) {
  const auto response =
      response_body
          ? base::JSONReader::ReadDict(*response_body, base::JSON_PARSE_RFC)
          : std::nullopt;
  const std::string* space_id =
      response ? response->FindString("spaceId") : nullptr;
  const std::string* location =
      response ? response->FindString("location") : nullptr;
  const std::optional<int> generation =
      response ? response->FindInt("runtimeGeneration") : std::nullopt;
  if (!space_id || !SpaceControlLeaseRegistry::IsValidSpaceId(*space_id) ||
      !location || *location != "local" || !generation || *generation < 1) {
    ResolvePairing("local_space_creation_failed", false);
    return;
  }
  pairing_product_space_id_ = *space_id;
  RequestJson("GET", "/product/spaces", base::DictValue(), 200,
              base::BindOnce(&CloudChromeLoginHandler::OnPairSpaceList,
                             weak_factory_.GetWeakPtr(), *space_id));
}

void CloudChromeLoginHandler::CancelSignIn() {
  if (account_sign_in_pending_) {
    account_sign_in_pending_ = false;
    if (auto* account = cloud_chrome::account::CloudAccountService::Get()) {
      account->CancelSignIn();
    }
  }
  RejectLogin("Sign-in canceled");
}

void CloudChromeLoginHandler::ListNativeSpaces(
    ListNativeSpacesCallback callback) {
  if (session_id_.empty() || sign_out_callback_ || list_spaces_callback_) {
    std::move(callback).Run({});
    return;
  }
  list_spaces_callback_ = std::move(callback);
  RequestJson("GET", "/product/spaces", base::DictValue(), 200,
              base::BindOnce(&CloudChromeLoginHandler::OnListSpaces,
                             weak_factory_.GetWeakPtr()),
              0, JsonRequestKind::kSidebarList);
}

void CloudChromeLoginHandler::OnListSpaces(
    std::optional<std::string> response_body) {
  std::vector<mojom::ProductSpaceOptionPtr> result;
  const auto response =
      response_body
          ? base::JSONReader::Read(*response_body, base::JSON_PARSE_RFC)
          : std::nullopt;
  const base::ListValue* spaces = response ? response->GetIfList() : nullptr;
  if (spaces) {
    for (const base::Value& value : *spaces) {
      const base::DictValue* space = value.GetIfDict();
      const std::string* id = space ? space->FindString("id") : nullptr;
      const std::string* name = space ? space->FindString("name") : nullptr;
      const std::string* location =
          space ? space->FindString("location") : nullptr;
      const std::string* lifecycle =
          space ? space->FindString("lifecycleState") : nullptr;
      const std::optional<int> generation =
          space ? space->FindInt("runtimeGeneration") : std::nullopt;
      const base::DictValue* lease = space ? space->FindDict("lease") : nullptr;
      const std::string* holder = lease ? lease->FindString("holder") : nullptr;
      const bool held_by_you =
          lease && lease->FindBool("heldByYou").value_or(false);
      const std::optional<int> epoch =
          lease ? lease->FindInt("epoch") : std::nullopt;
      const std::optional<double> expiry =
          lease ? lease->FindDouble("expiresAtMs") : std::nullopt;
      if (!id || id->empty() || id->size() > 128 || !location ||
          *location != "local" || !generation || *generation < 1 ||
          !lifecycle || *lifecycle != "active" || !holder ||
          *holder != "human" || !held_by_you || !epoch || *epoch < 1 ||
          !expiry || !std::isfinite(*expiry) ||
          *expiry <= base::Time::Now().InMillisecondsSinceUnixEpoch()) {
        continue;
      }
      const std::optional<int> lease_generation =
          lease->FindInt("runtimeGeneration");
      if (!lease_generation || *lease_generation != *generation) {
        continue;
      }
      result.push_back(mojom::ProductSpaceOption::New(
          *id, name ? *name : *id, base::NumberToString(*generation),
          base::NumberToString(*epoch), *expiry));
    }
  }
  if (list_spaces_callback_) {
    std::move(list_spaces_callback_).Run(std::move(result));
  }
}

void CloudChromeLoginHandler::ReattachNativeSpace(bool force_rebind) {
  if (session_id_.empty()) {
    return;
  }
  const std::optional<std::string> bridge_token = CurrentBridgeToken();
  auto* profile = web_ui_ && web_ui_->GetWebContents()
                      ? Profile::FromBrowserContext(
                            web_ui_->GetWebContents()->GetBrowserContext())
                      : nullptr;
  auto* service =
      g_browser_process && g_browser_process->GetFeatures()
          ? g_browser_process->GetFeatures()->space_browser_service()
          : nullptr;
  const std::optional<std::string> local_space_id =
      service ? service->GetSpaceForWebContents(
                    web_ui_ ? web_ui_->GetWebContents() : nullptr)
              : std::nullopt;
  if (!bridge_token || !profile || !service || !local_space_id) {
    return;
  }
  const auto binding = service->GetNativeSpaceBinding(*local_space_id);
  if (!binding || binding->profile_ref != profile->GetPath().AsUTF8Unsafe() ||
      binding->channel_token.empty()) {
    return;
  }
  native_bridge_token_ = *bridge_token;
  paired_local_space_id_ = binding->local_space_id;
  paired_product_space_id_ = binding->product_space_id;
  paired_channel_token_ = binding->channel_token;
  paired_profile_ref_ = binding->profile_ref;
  paired_runtime_generation_ = binding->runtime_generation;
  RequestJson(
      "GET", "/product/spaces", base::DictValue(), 200,
      base::BindOnce(&CloudChromeLoginHandler::OnReattachSpaceList,
                     weak_factory_.GetWeakPtr(), binding->local_space_id,
                     binding->product_space_id, binding->profile_ref,
                     (force_rebind || binding->native_instance_id !=
                                          service->native_instance_id()
                          ? 0
                          : binding->runtime_generation)));
}

void CloudChromeLoginHandler::OnReattachSpaceList(
    std::string local_space_id,
    std::string product_space_id,
    std::string profile_ref,
    uint64_t previous_runtime_generation,
    std::optional<std::string> response_body) {
  const auto response =
      response_body
          ? base::JSONReader::Read(*response_body, base::JSON_PARSE_RFC)
          : std::nullopt;
  const base::ListValue* spaces = response ? response->GetIfList() : nullptr;
  const base::DictValue* selected = nullptr;
  if (spaces) {
    for (const base::Value& value : *spaces) {
      const base::DictValue* space = value.GetIfDict();
      const std::string* id = space ? space->FindString("id") : nullptr;
      if (id && *id == product_space_id) {
        selected = space;
        break;
      }
    }
  }
  const std::optional<int> generation =
      selected ? selected->FindInt("runtimeGeneration") : std::nullopt;
  const std::string* location =
      selected ? selected->FindString("location") : nullptr;
  const std::string* lifecycle =
      selected ? selected->FindString("lifecycleState") : nullptr;
  if (!selected || !location || *location != "local" || !generation ||
      *generation < 1 || !lifecycle || *lifecycle != "active") {
    return;
  }
  auto* service =
      g_browser_process && g_browser_process->GetFeatures()
          ? g_browser_process->GetFeatures()->space_browser_service()
          : nullptr;
  if (!service) {
    return;
  }
  const auto current_generation = static_cast<uint64_t>(*generation);
  if (current_generation != previous_runtime_generation) {
    base::DictValue body;
    body.Set("spaceId", product_space_id);
    body.Set("localSpaceId", local_space_id);
    body.Set("profileRef", profile_ref);
    body.Set("nativeInstanceId", service->native_instance_id());
    body.Set("expectedChannelToken", paired_channel_token_);
    body.Set("runtimeGeneration", *generation);
    RequestJson(
        "POST", "/product/native-spaces/bind", std::move(body), 201,
        base::BindOnce(&CloudChromeLoginHandler::OnReattachBindResponse,
                       weak_factory_.GetWeakPtr(), local_space_id,
                       product_space_id, profile_ref, current_generation),
        200);
    return;
  }
  auto* profile = web_ui_ && web_ui_->GetWebContents()
                      ? Profile::FromBrowserContext(
                            web_ui_->GetWebContents()->GetBrowserContext())
                      : nullptr;
  const base::DictValue* lease = selected->FindDict("lease");
  const std::string* holder = lease ? lease->FindString("holder") : nullptr;
  const bool held_by_you =
      lease && lease->FindBool("heldByYou").value_or(false);
  const std::optional<int> epoch =
      lease ? lease->FindInt("epoch") : std::nullopt;
  const std::optional<int> lease_generation =
      lease ? lease->FindInt("runtimeGeneration") : std::nullopt;
  const std::optional<double> expiry =
      lease ? lease->FindDouble("expiresAtMs") : std::nullopt;
  bool control_ready = false;
  if (profile && service && holder && *holder == "human" && held_by_you &&
      epoch && *epoch > 0 && lease_generation &&
      static_cast<uint64_t>(*lease_generation) == current_generation &&
      expiry && std::isfinite(*expiry) &&
      *expiry > base::Time::Now().InMillisecondsSinceUnixEpoch()) {
    const auto applied = service->ApplyProductControlLease(
        profile, product_space_id, "human", subject_id_,
        static_cast<uint64_t>(*epoch),
        base::Time::FromMillisecondsSinceUnixEpoch(
            static_cast<int64_t>(*expiry)),
        current_generation);
    control_ready =
        applied == SpaceControlLeaseRegistry::ApplyResult::kApplied ||
        applied == SpaceControlLeaseRegistry::ApplyResult::kIdempotent;
  }
  native_control_poll_timer_.Start(
      FROM_HERE, kNativeControlPollInterval,
      base::BindRepeating(&CloudChromeLoginHandler::PollNativeControl,
                          weak_factory_.GetWeakPtr()));
  StartAgentControl(paired_product_space_id_);
  PollNativeControl();
  if (pairing_callback_ && pairing_product_space_id_ == product_space_id) {
    ResolvePairing("paired", true, control_ready);
  }
}

void CloudChromeLoginHandler::OnReattachBindResponse(
    std::string local_space_id,
    std::string product_space_id,
    std::string profile_ref,
    uint64_t runtime_generation,
    std::optional<std::string> response_body) {
  const auto response =
      response_body
          ? base::JSONReader::ReadDict(*response_body, base::JSON_PARSE_RFC)
          : std::nullopt;
  const std::string* channel_token =
      response ? response->FindString("channelToken") : nullptr;
  const std::optional<int> response_generation =
      response ? response->FindInt("runtimeGeneration") : std::nullopt;
  auto* profile = web_ui_ && web_ui_->GetWebContents()
                      ? Profile::FromBrowserContext(
                            web_ui_->GetWebContents()->GetBrowserContext())
                      : nullptr;
  auto* service =
      g_browser_process && g_browser_process->GetFeatures()
          ? g_browser_process->GetFeatures()->space_browser_service()
          : nullptr;
  if (!channel_token || channel_token->empty() || !response_generation ||
      *response_generation < 1 ||
      static_cast<uint64_t>(*response_generation) < runtime_generation ||
      !profile || !service ||
      profile->GetPath().AsUTF8Unsafe() != profile_ref ||
      service->GetSpaceForWebContents(
          web_ui_ ? web_ui_->GetWebContents() : nullptr) != local_space_id ||
      // SP-05: bind this page's own window Space, never the profile's first.
      !service->BindProductSpaceForWindow(
          service->GetWindowForWebContents(
              web_ui_ ? web_ui_->GetWebContents() : nullptr),
          product_space_id, *channel_token,
          static_cast<uint64_t>(*response_generation))) {
    return;
  }
  native_page_runtime_.reset();
  native_move_sources_.clear();
  native_move_source_order_.clear();
  local_moves_.clear();
  local_move_order_.clear();
  completed_local_move_closes_.clear();
  completed_local_move_close_order_.clear();
  paired_local_space_id_ = local_space_id;
  paired_product_space_id_ = product_space_id;
  paired_channel_token_ = *channel_token;
  paired_profile_ref_ = profile_ref;
  paired_runtime_generation_ = static_cast<uint64_t>(*response_generation);
  EnsureNativePageRuntime();
  RequestJson("GET", "/product/spaces", base::DictValue(), 200,
              base::BindOnce(&CloudChromeLoginHandler::OnReattachSpaceList,
                             weak_factory_.GetWeakPtr(), local_space_id,
                             product_space_id, profile_ref,
                             paired_runtime_generation_));
}

void CloudChromeLoginHandler::PairNativeSpace(
    const std::string& product_space_id,
    PairNativeSpaceCallback callback) {
  if (session_id_.empty() || pairing_callback_) {
    std::move(callback).Run(
        mojom::NativePairingResult::New(false, "not_signed_in_or_pairing_busy",
                                        "", product_space_id, "", false));
    return;
  }
  if (!SpaceControlLeaseRegistry::IsValidSpaceId(product_space_id)) {
    std::move(callback).Run(mojom::NativePairingResult::New(
        false, "invalid_space_id", "", product_space_id, "", false));
    return;
  }
  const std::optional<std::string> bridge_token = CurrentBridgeToken();
  if (!bridge_token) {
    std::move(callback).Run(mojom::NativePairingResult::New(
        false, "native_pairing_unavailable", "", product_space_id, "", false));
    return;
  }
  auto* profile = web_ui_ && web_ui_->GetWebContents()
                      ? Profile::FromBrowserContext(
                            web_ui_->GetWebContents()->GetBrowserContext())
                      : nullptr;
  auto* service =
      g_browser_process && g_browser_process->GetFeatures()
          ? g_browser_process->GetFeatures()->space_browser_service()
          : nullptr;
  const std::optional<std::string> local_space_id =
      service ? service->GetSpaceForWebContents(
                    web_ui_ ? web_ui_->GetWebContents() : nullptr)
              : std::nullopt;
  if (!profile || !local_space_id || CurrentProductOrigin() == std::nullopt) {
    std::move(callback).Run(
        mojom::NativePairingResult::New(false, "current_profile_not_pairable",
                                        "", product_space_id, "", false));
    return;
  }
  native_bridge_token_ = *bridge_token;
  pairing_callback_ = std::move(callback);
  pairing_product_space_id_ = product_space_id;
  RequestJson("GET", "/product/spaces", base::DictValue(), 200,
              base::BindOnce(&CloudChromeLoginHandler::OnPairSpaceList,
                             weak_factory_.GetWeakPtr(), product_space_id));
}

void CloudChromeLoginHandler::OnPairSpaceList(
    std::string product_space_id,
    std::optional<std::string> response_body) {
  const auto response =
      response_body
          ? base::JSONReader::Read(*response_body, base::JSON_PARSE_RFC)
          : std::nullopt;
  const base::ListValue* spaces = response ? response->GetIfList() : nullptr;
  const base::DictValue* selected = nullptr;
  if (spaces) {
    for (const base::Value& value : *spaces) {
      const base::DictValue* space = value.GetIfDict();
      const std::string* id = space ? space->FindString("id") : nullptr;
      if (id && *id == product_space_id) {
        selected = space;
        break;
      }
    }
  }
  const std::optional<int> generation =
      selected ? selected->FindInt("runtimeGeneration") : std::nullopt;
  const std::string* location =
      selected ? selected->FindString("location") : nullptr;
  const std::string* lifecycle =
      selected ? selected->FindString("lifecycleState") : nullptr;
  const base::DictValue* lease =
      selected ? selected->FindDict("lease") : nullptr;
  const std::string* lease_holder =
      lease ? lease->FindString("holder") : nullptr;
  const bool held_by_you =
      lease && lease->FindBool("heldByYou").value_or(false);
  const std::optional<int> lease_epoch =
      lease ? lease->FindInt("epoch") : std::nullopt;
  const std::optional<double> lease_expiry =
      lease ? lease->FindDouble("expiresAtMs") : std::nullopt;
  const std::optional<int> lease_generation =
      lease ? lease->FindInt("runtimeGeneration") : std::nullopt;
  auto* profile = web_ui_ && web_ui_->GetWebContents()
                      ? Profile::FromBrowserContext(
                            web_ui_->GetWebContents()->GetBrowserContext())
                      : nullptr;
  auto* service =
      g_browser_process && g_browser_process->GetFeatures()
          ? g_browser_process->GetFeatures()->space_browser_service()
          : nullptr;
  const std::optional<std::string> local_space_id =
      service ? service->GetSpaceForWebContents(
                    web_ui_ ? web_ui_->GetWebContents() : nullptr)
              : std::nullopt;
  if (!selected || !location || *location != "local" || !generation ||
      *generation < 1 || !lifecycle || *lifecycle != "active" ||
      !lease_holder || *lease_holder != "human" || !held_by_you ||
      !lease_epoch || *lease_epoch < 1 || !lease_expiry ||
      !std::isfinite(*lease_expiry) ||
      *lease_expiry <= base::Time::Now().InMillisecondsSinceUnixEpoch() ||
      !lease_generation || *lease_generation != *generation || !profile ||
      !service || !local_space_id) {
    ResolvePairing("product_space_not_active_or_not_owned", false);
    return;
  }
  const std::string profile_ref = profile->GetPath().AsUTF8Unsafe();
  const auto current_binding = service->GetNativeSpaceBinding(*local_space_id);
  base::DictValue body;
  body.Set("spaceId", product_space_id);
  body.Set("localSpaceId", *local_space_id);
  body.Set("profileRef", profile_ref);
  body.Set("nativeInstanceId", service->native_instance_id());
  body.Set("expectedChannelToken",
           current_binding ? current_binding->channel_token : std::string());
  body.Set("runtimeGeneration", *generation);
  RequestJson(
      "POST", "/product/native-spaces/bind", std::move(body), 201,
      base::BindOnce(&CloudChromeLoginHandler::OnPairBindResponse,
                     weak_factory_.GetWeakPtr(), product_space_id,
                     *local_space_id, static_cast<uint64_t>(*generation)),
      200);
}

void CloudChromeLoginHandler::OnPairBindResponse(
    std::string product_space_id,
    std::string local_space_id,
    uint64_t runtime_generation,
    std::optional<std::string> response_body) {
  const auto response =
      response_body
          ? base::JSONReader::ReadDict(*response_body, base::JSON_PARSE_RFC)
          : std::nullopt;
  const std::string* channel_token =
      response ? response->FindString("channelToken") : nullptr;
  const std::optional<int> response_generation =
      response ? response->FindInt("runtimeGeneration") : std::nullopt;
  auto* profile = web_ui_ && web_ui_->GetWebContents()
                      ? Profile::FromBrowserContext(
                            web_ui_->GetWebContents()->GetBrowserContext())
                      : nullptr;
  auto* service =
      g_browser_process && g_browser_process->GetFeatures()
          ? g_browser_process->GetFeatures()->space_browser_service()
          : nullptr;
  if (!channel_token || channel_token->empty() || channel_token->size() > 256 ||
      !response_generation || *response_generation < 1 ||
      static_cast<uint64_t>(*response_generation) < runtime_generation ||
      !profile || !service ||
      // SP-05: bind this page's own window Space, never the profile's first.
      !service->BindProductSpaceForWindow(
          service->GetWindowForWebContents(
              web_ui_ ? web_ui_->GetWebContents() : nullptr),
          product_space_id, *channel_token,
          static_cast<uint64_t>(*response_generation))) {
    ResolvePairing("native_binding_rejected", false);
    return;
  }
  native_page_runtime_.reset();
  const auto binding = service->GetNativeSpaceBinding(local_space_id);
  if (!binding || binding->product_space_id != product_space_id ||
      binding->profile_ref != profile->GetPath().AsUTF8Unsafe() ||
      binding->native_instance_id != service->native_instance_id() ||
      binding->channel_token != *channel_token ||
      binding->runtime_generation !=
          static_cast<uint64_t>(*response_generation)) {
    ResolvePairing("native_binding_mismatch", false);
    return;
  }
  paired_local_space_id_ = local_space_id;
  paired_product_space_id_ = product_space_id;
  paired_channel_token_ = *channel_token;
  paired_profile_ref_ = binding->profile_ref;
  paired_runtime_generation_ = static_cast<uint64_t>(*response_generation);
  EnsureNativePageRuntime();
  pairing_product_space_id_ = product_space_id;
  RequestJson("GET", "/product/spaces", base::DictValue(), 200,
              base::BindOnce(&CloudChromeLoginHandler::OnReattachSpaceList,
                             weak_factory_.GetWeakPtr(), local_space_id,
                             product_space_id, paired_profile_ref_,
                             paired_runtime_generation_));
}

void CloudChromeLoginHandler::ResolvePairing(std::string status,
                                             bool success,
                                             bool control_ready) {
  if (!pairing_callback_) {
    return;
  }
  auto result = mojom::NativePairingResult::New(
      success, std::move(status), paired_local_space_id_,
      success ? paired_product_space_id_ : pairing_product_space_id_,
      success ? base::NumberToString(paired_runtime_generation_)
              : std::string(),
      control_ready);
  pairing_product_space_id_.clear();
  std::move(pairing_callback_).Run(std::move(result));
}

void CloudChromeLoginHandler::StartAgentControl(
    const std::string& product_space_id) {
  if (session_id_.empty() || product_space_id.empty() ||
      product_origin_.empty() || !web_ui_ || !web_ui_->GetWebContents() ||
      !g_browser_process || !g_browser_process->GetFeatures()) {
    return;
  }
  auto* service = g_browser_process->GetFeatures()->space_browser_service();
  auto* control = service ? service->agent_control() : nullptr;
  if (!control) {
    return;
  }
  if (!agent_control_space_id_.empty() &&
      agent_control_space_id_ != product_space_id) {
    StopAgentControl();
  }
  agent_control::AgentControlSession* session =
      control->GetSession(product_space_id);
  if (!session) {
    agent_control::AgentControlClient::Config config;
    config.origin = GURL(product_origin_);
    config.bearer = session_id_;
    config.space_id = product_space_id;
    config.viewer_id = native_command_consumer_id_;
    session = control->StartWatching(std::move(config), nullptr);
  }
  if (!session) {
    return;
  }
  agent_control_space_id_ = product_space_id;
  agent_control_phase_subscription_ = session->RegisterOnPhaseChanged(
      base::BindRepeating(
          [](base::WeakPtr<CloudChromeLoginHandler> self,
             agent_control::Phase) {
            if (self) {
              self->PollNativeControl();
            }
          },
          weak_factory_.GetWeakPtr()));
  if (auto* window =
          service->GetWindowForWebContents(web_ui_->GetWebContents())) {
    control->AttachWindow(window, agent_control_space_id_);
  }
}

void CloudChromeLoginHandler::StopAgentControl() {
  agent_control_phase_subscription_ = {};
  if (agent_control_space_id_.empty()) {
    return;
  }
  const std::string space_id = std::move(agent_control_space_id_);
  agent_control_space_id_.clear();
  if (g_browser_process && g_browser_process->GetFeatures()) {
    if (auto* service =
            g_browser_process->GetFeatures()->space_browser_service()) {
      if (auto* control = service->agent_control()) {
        control->StopWatching(space_id);
      }
    }
  }
}

void CloudChromeLoginHandler::PollNativeControl() {
  if (session_id_.empty() || native_bridge_token_.empty() ||
      paired_channel_token_.empty() || native_control_poll_in_flight_ ||
      loader_) {
    return;
  }
  auto* service =
      g_browser_process && g_browser_process->GetFeatures()
          ? g_browser_process->GetFeatures()->space_browser_service()
          : nullptr;
  if (!service) {
    return;
  }
  native_control_poll_in_flight_ = true;
  base::DictValue body;
  body.Set("channelToken", paired_channel_token_);
  body.Set("localSpaceId", paired_local_space_id_);
  body.Set("profileRef", paired_profile_ref_);
  body.Set("nativeInstanceId", service->native_instance_id());
  RequestJson("POST", "/product/native-spaces/pending", std::move(body), 200,
              base::BindOnce(&CloudChromeLoginHandler::OnNativeControlPoll,
                             weak_factory_.GetWeakPtr()),
              409);
}

void CloudChromeLoginHandler::OnNativeControlPoll(
    std::optional<std::string> response_body) {
  native_control_poll_in_flight_ = false;
  const auto response =
      response_body
          ? base::JSONReader::ReadDict(*response_body, base::JSON_PARSE_RFC)
          : std::nullopt;
  const std::string* error_code =
      response ? response->FindString("errorCode") : nullptr;
  if (error_code && *error_code == "RUNTIME_REPLACED") {
    auto* profile = web_ui_ && web_ui_->GetWebContents()
                        ? Profile::FromBrowserContext(
                              web_ui_->GetWebContents()->GetBrowserContext())
                        : nullptr;
    auto* service =
        g_browser_process && g_browser_process->GetFeatures()
            ? g_browser_process->GetFeatures()->space_browser_service()
            : nullptr;
    if (profile && service) {
      // The old lease must stop authorizing local input before asking the
      // product service to bind this profile to the replacement runtime.
      service->ClearProductControlLeaseForLocalSpace(paired_local_space_id_);
      native_page_runtime_.reset();
      completed_native_commands_.clear();
      completed_native_command_order_.clear();
      active_native_request_id_.clear();
      ReattachNativeSpace(/*force_rebind=*/true);
    }
    return;
  }
  // `/pending` is authenticated against the exact channel, profile, process,
  // and product Space. Its committed lease snapshot restores native authority
  // after a WebUI handler reload, before any newer queued transition is
  // applied.
  {
    const base::DictValue* lease =
        response ? response->FindDict("lease") : nullptr;
    if (lease) {
      auto* profile = web_ui_ && web_ui_->GetWebContents()
                          ? Profile::FromBrowserContext(
                                web_ui_->GetWebContents()->GetBrowserContext())
                          : nullptr;
      auto* service =
          g_browser_process && g_browser_process->GetFeatures()
              ? g_browser_process->GetFeatures()->space_browser_service()
              : nullptr;
      const auto binding =
          service ? service->GetNativeSpaceBinding(paired_local_space_id_)
                  : std::nullopt;
      const std::string* lease_space_id = lease->FindString("spaceId");
      const std::string* holder = lease->FindString("holder");
      const std::string* principal_id = lease->FindString("principalId");
      const std::optional<int> epoch = lease->FindInt("epoch");
      const std::optional<int> generation = lease->FindInt("runtimeGeneration");
      const std::optional<double> expiry = lease->FindDouble("expiresAtMs");
      if (!profile || !service || !binding ||
          binding->local_space_id != paired_local_space_id_ ||
          binding->product_space_id != paired_product_space_id_ ||
          binding->profile_ref != paired_profile_ref_ ||
          binding->channel_token != paired_channel_token_ ||
          binding->native_instance_id != service->native_instance_id() ||
          binding->runtime_generation != paired_runtime_generation_ ||
          profile->GetPath().AsUTF8Unsafe() != paired_profile_ref_ ||
          service->GetSpaceForWebContents(
              web_ui_ ? web_ui_->GetWebContents() : nullptr) !=
              paired_local_space_id_ ||
          !lease_space_id || *lease_space_id != paired_product_space_id_ ||
          !holder ||
          (*holder != "human" && *holder != "agent" && *holder != "unowned") ||
          !principal_id || !epoch || *epoch < 1 || !generation ||
          static_cast<uint64_t>(*generation) != paired_runtime_generation_ ||
          !expiry || !std::isfinite(*expiry) ||
          *expiry <= base::Time::Now().InMillisecondsSinceUnixEpoch()) {
        return;
      }
      const auto applied = service->ApplyProductControlLease(
          profile, *lease_space_id, *holder, *principal_id,
          static_cast<uint64_t>(*epoch),
          base::Time::FromMillisecondsSinceUnixEpoch(
              static_cast<int64_t>(*expiry)),
          static_cast<uint64_t>(*generation));
      if (applied != SpaceControlLeaseRegistry::ApplyResult::kApplied &&
          applied != SpaceControlLeaseRegistry::ApplyResult::kIdempotent &&
          applied != SpaceControlLeaseRegistry::ApplyResult::kStaleEpoch) {
        return;
      }
    }
  }
  const base::ListValue* transitions =
      response ? response->FindList("transitions") : nullptr;
  if (!transitions || transitions->empty()) {
    if (transitions) {
      PollNativeCommand();
    }
    return;
  }
  const base::DictValue* transition = transitions->front().GetIfDict();
  const std::string* transition_id =
      transition ? transition->FindString("transitionId") : nullptr;
  const std::string* space_id =
      transition ? transition->FindString("spaceId") : nullptr;
  const std::string* holder =
      transition ? transition->FindString("holder") : nullptr;
  const std::string* principal_id =
      transition ? transition->FindString("principalId") : nullptr;
  const std::optional<int> epoch =
      transition ? transition->FindInt("epoch") : std::nullopt;
  const std::optional<int> generation =
      transition ? transition->FindInt("runtimeGeneration") : std::nullopt;
  const std::optional<double> expiry =
      transition ? transition->FindDouble("expiresAtMs") : std::nullopt;
  if (!transition_id || transition_id->empty() || !space_id ||
      *space_id != paired_product_space_id_ || !holder || !epoch ||
      *epoch < 1 || !generation || *generation < 1 ||
      static_cast<uint64_t>(*generation) != paired_runtime_generation_ ||
      !expiry || !std::isfinite(*expiry) ||
      *expiry <= base::Time::Now().InMillisecondsSinceUnixEpoch()) {
    return;
  }
  auto* profile = web_ui_ && web_ui_->GetWebContents()
                      ? Profile::FromBrowserContext(
                            web_ui_->GetWebContents()->GetBrowserContext())
                      : nullptr;
  auto* service =
      g_browser_process && g_browser_process->GetFeatures()
          ? g_browser_process->GetFeatures()->space_browser_service()
          : nullptr;
  if (!profile || !service) {
    return;
  }
  const auto applied = service->ApplyProductControlLease(
      profile, *space_id, *holder, principal_id ? *principal_id : std::string(),
      static_cast<uint64_t>(*epoch),
      base::Time::FromMillisecondsSinceUnixEpoch(static_cast<int64_t>(*expiry)),
      static_cast<uint64_t>(*generation));
  if (applied != SpaceControlLeaseRegistry::ApplyResult::kApplied &&
      applied != SpaceControlLeaseRegistry::ApplyResult::kIdempotent) {
    return;
  }
  base::DictValue body;
  body.Set("channelToken", paired_channel_token_);
  body.Set("localSpaceId", paired_local_space_id_);
  body.Set("profileRef", paired_profile_ref_);
  body.Set("nativeInstanceId", service->native_instance_id());
  body.Set("transitionId", *transition_id);
  RequestJson("POST", "/product/native-spaces/ack", std::move(body), 200,
              base::BindOnce(&CloudChromeLoginHandler::OnNativeControlAck,
                             weak_factory_.GetWeakPtr()));
}

void CloudChromeLoginHandler::OnNativeControlAck(std::optional<std::string>) {
  PollNativeCommand();
}

void CloudChromeLoginHandler::EnsureNativePageRuntime() {
  if (paired_local_space_id_.empty() || paired_product_space_id_.empty() ||
      paired_channel_token_.empty() || paired_profile_ref_.empty() ||
      !web_ui_ || !web_ui_->GetWebContents() || !g_browser_process ||
      !g_browser_process->GetFeatures()) {
    native_page_runtime_.reset();
    return;
  }
  auto* profile = Profile::FromBrowserContext(
      web_ui_->GetWebContents()->GetBrowserContext());
  auto* service = g_browser_process->GetFeatures()->space_browser_service();
  if (!profile || !service ||
      profile->GetPath().AsUTF8Unsafe() != paired_profile_ref_ ||
      service->GetSpaceForWebContents(
          web_ui_ ? web_ui_->GetWebContents() : nullptr) !=
          paired_local_space_id_) {
    if (service) {
      service->ReleaseNativeCommandConsumer(paired_local_space_id_,
                                            native_command_consumer_id_);
    }
    native_page_runtime_.reset();
    return;
  }
  const auto binding = service->GetNativeSpaceBinding(paired_local_space_id_);
  if (!binding || binding->product_space_id != paired_product_space_id_ ||
      binding->profile_ref != paired_profile_ref_ ||
      binding->channel_token != paired_channel_token_ ||
      binding->runtime_generation != paired_runtime_generation_) {
    service->ReleaseNativeCommandConsumer(paired_local_space_id_,
                                          native_command_consumer_id_);
    native_page_runtime_.reset();
    return;
  }
  if (!service->ClaimNativeCommandConsumer(paired_local_space_id_,
                                           native_command_consumer_id_)) {
    native_page_runtime_.reset();
    return;
  }
  if (!native_page_runtime_) {
    native_page_runtime_ =
        std::make_unique<cloud_chrome::automation::NativePageRuntime>(
            service->GetWeakPtr(), paired_local_space_id_,
            paired_product_space_id_, paired_channel_token_,
            paired_profile_ref_, paired_runtime_generation_);
  }
}

void CloudChromeLoginHandler::PollNativeCommand() {
  EnsureNativePageRuntime();
  if (!active_native_request_id_.empty() && !loader_ &&
      !native_command_execution_in_flight_) {
    auto completed = completed_native_commands_.find(active_native_request_id_);
    if (completed != completed_native_commands_.end()) {
      SendNativeCommandResult(active_native_request_id_,
                              completed->second.Clone());
      return;
    }
  }
  if (session_id_.empty() || native_bridge_token_.empty() ||
      paired_channel_token_.empty() || native_command_poll_in_flight_ ||
      native_command_execution_in_flight_ || loader_ || !native_page_runtime_) {
    return;
  }
  base::DictValue body;
  body.Set("channelToken", paired_channel_token_);
  body.Set("localSpaceId", paired_local_space_id_);
  body.Set("profileRef", paired_profile_ref_);
  auto* service =
      g_browser_process && g_browser_process->GetFeatures()
          ? g_browser_process->GetFeatures()->space_browser_service()
          : nullptr;
  if (!service) {
    return;
  }
  body.Set("nativeInstanceId", service->native_instance_id());
  native_command_poll_in_flight_ = true;
  RequestJson("POST", "/product/native-spaces/commands/next", std::move(body),
              200,
              base::BindOnce(&CloudChromeLoginHandler::OnNativeCommandPoll,
                             weak_factory_.GetWeakPtr()),
              0, JsonRequestKind::kCommandPoll);
}

void CloudChromeLoginHandler::OnNativeCommandPoll(
    std::optional<std::string> response_body) {
  native_command_poll_in_flight_ = false;
  const auto response =
      response_body
          ? base::JSONReader::ReadDict(*response_body, base::JSON_PARSE_RFC)
          : std::nullopt;
  const base::DictValue* queued =
      response ? response->FindDict("command") : nullptr;
  if (!queued) {
    return;
  }
  const std::string* request_id = queued->FindString("requestId");
  const std::string* principal_id = queued->FindString("principalId");
  const base::DictValue* command = queued->FindDict("command");
  if (!request_id || request_id->empty() || request_id->size() > 128 ||
      !principal_id || principal_id->empty() || !command) {
    // A malformed queue item cannot be safely acknowledged or executed.
    return;
  }
  active_native_request_id_ = *request_id;
  auto cached = completed_native_commands_.find(*request_id);
  if (cached != completed_native_commands_.end()) {
    SendNativeCommandResult(*request_id, cached->second.Clone());
    return;
  }
  if (!web_ui_ || !web_ui_->GetWebContents()) {
    return;
  }
  auto* profile = Profile::FromBrowserContext(
      web_ui_->GetWebContents()->GetBrowserContext());
  EnsureNativePageRuntime();
  if (!profile || !native_page_runtime_) {
    active_native_request_id_.clear();
    return;
  }
  native_command_execution_in_flight_ = true;
  if (ExecuteNativeTransferCommand(*request_id, *principal_id, *command)) {
    return;
  }
  native_page_runtime_->Execute(
      profile, *principal_id, command->Clone(),
      base::BindOnce(&CloudChromeLoginHandler::OnNativeCommandExecuted,
                     weak_factory_.GetWeakPtr(), *request_id));
}

bool CloudChromeLoginHandler::ExecuteNativeTransferCommand(
    std::string request_id,
    std::string principal_id,
    const base::DictValue& command) {
  const std::string* method = command.FindString("method");
  if (!method || (*method != "transfer.sourceSnapshot" &&
                  *method != "transfer.closeIfUnchanged")) {
    return false;
  }
  using Runtime = cloud_chrome::automation::NativePageRuntime;
  Runtime::Result result = base::unexpected(Runtime::Error{
      .code = "NOT_AUTHORIZED", .message = "native transfer is unavailable"});
  const std::string* space_id = command.FindString("spaceId");
  const std::string* source_handle = nullptr;
  const std::string* transfer_id = nullptr;
  const std::string* destination_id = nullptr;
  const base::DictValue* params = command.FindDict("params");
  if (params) {
    source_handle = params->FindString("sourceHandle");
    transfer_id = params->FindString("transferId");
    destination_id = params->FindString("destinationSpaceId");
  }
  const std::optional<uint64_t> epoch =
      ReadSafeUnsigned(command.Find("expectedEpoch"));
  const std::optional<uint64_t> generation =
      ReadSafeUnsigned(command.Find("expectedRuntimeGeneration"));
  const std::optional<uint64_t> deadline_ms =
      ReadSafeUnsigned(command.Find("deadlineMs"));
  const uint64_t now_ms = static_cast<uint64_t>(
      base::Time::Now().InMillisecondsSinceUnixEpoch());
  const bool valid_deadline =
      deadline_ms && *deadline_ms > now_ms &&
      *deadline_ms <= now_ms + 120'000 &&
      *deadline_ms <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
  const bool deadline_expired = deadline_ms && *deadline_ms <= now_ms;
  const auto move = transfer_id ? local_moves_.find(*transfer_id)
                                : local_moves_.end();
  const auto source = source_handle ? native_move_sources_.find(*source_handle)
                                    : native_move_sources_.end();
  Profile* const profile = web_ui_ && web_ui_->GetWebContents()
                               ? Profile::FromBrowserContext(
                                     web_ui_->GetWebContents()
                                         ->GetBrowserContext())
                               : nullptr;
  if (!space_id || !params || !source_handle || !transfer_id ||
      !destination_id || move == local_moves_.end() ||
      source == native_move_sources_.end() ||
      move->second.source_handle != *source_handle ||
      move->second.destination_space_id != *destination_id ||
      *space_id != source->second.product_space_id || !epoch || !generation ||
      *epoch != source->second.epoch ||
      *generation != source->second.runtime_generation ||
      !valid_deadline ||
      !ValidateCurrentHumanLease(source->second.product_space_id, *epoch) ||
      !native_page_runtime_ || !profile) {
    const bool malformed_deadline =
        !deadline_ms || *deadline_ms > now_ms + 120'000 ||
        *deadline_ms >
            static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
    result = base::unexpected(Runtime::Error{
        .code = malformed_deadline
                    ? "INVALID_ARGUMENT"
                    : deadline_expired ? "DEADLINE_EXCEEDED" : "NOT_AUTHORIZED",
        .message = deadline_expired
                       ? "native transfer deadline expired"
                       : malformed_deadline
                             ? "native transfer deadline is invalid"
                             : "native transfer binding or human lease changed"});
  } else if (*method == "transfer.sourceSnapshot") {
    const auto proof = completed_local_move_closes_.find(*transfer_id);
    if (proof != completed_local_move_closes_.end()) {
      result = base::ok(base::DictValue().Set(
          "result", proof->second.Clone()));
    } else {
      if (*deadline_ms <= static_cast<uint64_t>(
                              base::Time::Now().InMillisecondsSinceUnixEpoch())) {
        result = base::unexpected(Runtime::Error{
            .code = "DEADLINE_EXCEEDED",
            .message = "native transfer deadline expired"});
        OnNativeCommandExecuted(std::move(request_id), std::move(result));
        return true;
      }
      result = native_page_runtime_->SnapshotTransferSource(
          profile, principal_id, *epoch, source->second.page_id,
          source->second.tab_generation, source->second.document_identity,
          source->second.url);
    }
  } else {
    const std::string* page_id = params->FindString("pageId");
    const std::string* document_identity =
        params->FindString("documentIdentity");
    const std::string* url = params->FindString("url");
    const std::optional<uint64_t> tab_generation =
        ReadSafeUnsigned(params->Find("tabGeneration"));
    if (!page_id || !document_identity || !url || !tab_generation ||
        *page_id != source->second.page_id ||
        *document_identity != source->second.document_identity ||
        *url != source->second.url ||
        *tab_generation != source->second.tab_generation) {
      result = base::unexpected(Runtime::Error{
          .code = "REF_STALE",
          .message = "native transfer source identity changed"});
    } else if (const auto proof =
                   completed_local_move_closes_.find(*transfer_id);
               proof != completed_local_move_closes_.end()) {
      result = base::ok(base::DictValue().Set(
          "result", base::DictValue().Set("closed", true)));
    } else {
      if (*deadline_ms <= static_cast<uint64_t>(
                              base::Time::Now().InMillisecondsSinceUnixEpoch())) {
        result = base::unexpected(Runtime::Error{
            .code = "DEADLINE_EXCEEDED",
            .message = "native transfer deadline expired"});
      } else {
        const base::Time deadline = base::Time::FromMillisecondsSinceUnixEpoch(
            static_cast<int64_t>(*deadline_ms));
        const base::WeakPtr<CloudChromeLoginHandler> weak =
            weak_factory_.GetWeakPtr();
        native_page_runtime_->CloseTransferSourceIfUnchanged(
            profile, principal_id, *epoch, source->second.page_id,
            source->second.tab_generation, source->second.document_identity,
            source->second.url, deadline,
            base::BindOnce(&CloudChromeLoginHandler::OnNativeCommandExecuted,
                           weak, std::move(request_id)),
            base::BindRepeating(
                &CloudChromeLoginHandler::RememberConfirmedLocalMoveClose,
                weak, *transfer_id, *source_handle));
        return true;
      }
    }
  }
  OnNativeCommandExecuted(std::move(request_id), std::move(result));
  return true;
}

void CloudChromeLoginHandler::RememberConfirmedLocalMoveClose(
    std::string transfer_id,
    std::string source_handle) {
  const auto move = local_moves_.find(transfer_id);
  const auto source = native_move_sources_.find(source_handle);
  if (move == local_moves_.end() || move->second.terminal ||
      move->second.source_handle != source_handle ||
      source == native_move_sources_.end() ||
      !ValidateCurrentHumanLease(source->second.product_space_id,
                                 source->second.epoch)) {
    return;
  }
  base::DictValue proof;
  proof.Set("lifecycleState", "closed");
  proof.Set("pageId", source->second.page_id);
  proof.Set("tabGeneration",
            static_cast<double>(source->second.tab_generation));
  proof.Set("documentIdentity", source->second.document_identity);
  proof.Set("url", source->second.url);
  if (!completed_local_move_closes_.contains(transfer_id)) {
    completed_local_move_close_order_.push_back(transfer_id);
  }
  completed_local_move_closes_.insert_or_assign(transfer_id, std::move(proof));
}

void CloudChromeLoginHandler::OnNativeCommandExecuted(
    std::string request_id,
    cloud_chrome::automation::NativePageRuntime::Result result) {
  if (request_id.empty() || request_id != active_native_request_id_) {
    return;
  }
  native_command_execution_in_flight_ = false;
  base::DictValue result_body;
  if (result.has_value()) {
    const base::Value* payload = result->Find("result");
    if (!payload) {
      result_body.Set("error", base::DictValue()
                                   .Set("code", "OUTCOME_UNKNOWN")
                                   .Set("message", "native result was empty"));
    } else {
      result_body.Set("result",
                      base::DictValue().Set("result", payload->Clone()));
    }
  } else {
    std::string code = result.error().code;
    static constexpr std::string_view kCodes[] = {
        "NOT_AUTHORIZED",   "LEASE_STALE",       "RUNTIME_REPLACED",
        "REF_STALE",        "DEADLINE_EXCEEDED", "OUTCOME_UNKNOWN",
        "INVALID_ARGUMENT", "RESYNC_REQUIRED"};
    if (std::find(std::begin(kCodes), std::end(kCodes), code) ==
        std::end(kCodes)) {
      code = "OUTCOME_UNKNOWN";
    }
    result_body.Set("error", base::DictValue()
                                 .Set("code", std::move(code))
                                 .Set("message", result.error().message));
  }
  completed_native_commands_.insert_or_assign(request_id, result_body.Clone());
  completed_native_command_order_.push_back(request_id);
  while (completed_native_command_order_.size() > 32) {
    const std::string expired = completed_native_command_order_.front();
    completed_native_command_order_.erase(
        completed_native_command_order_.begin());
    if (expired != request_id) {
      completed_native_commands_.erase(expired);
    }
  }
  SendNativeCommandResult(std::move(request_id), std::move(result_body));
}

void CloudChromeLoginHandler::SendNativeCommandResult(
    std::string request_id,
    base::DictValue result_body) {
  base::DictValue body;
  body.Set("channelToken", paired_channel_token_);
  body.Set("localSpaceId", paired_local_space_id_);
  body.Set("profileRef", paired_profile_ref_);
  auto* service =
      g_browser_process && g_browser_process->GetFeatures()
          ? g_browser_process->GetFeatures()->space_browser_service()
          : nullptr;
  if (!service) {
    return;
  }
  body.Set("nativeInstanceId", service->native_instance_id());
  body.Set("requestId", request_id);
  for (auto [key, value] : result_body) {
    body.Set(key, std::move(value));
  }
  RequestJson("POST", "/product/native-spaces/commands/result", std::move(body),
              200,
              base::BindOnce(&CloudChromeLoginHandler::OnNativeCommandResult,
                             weak_factory_.GetWeakPtr(), std::move(request_id)),
              409);
}

void CloudChromeLoginHandler::OnNativeCommandResult(
    std::string request_id,
    std::optional<std::string> response_body) {
  if (request_id != active_native_request_id_) {
    return;
  }
  const auto response =
      response_body
          ? base::JSONReader::ReadDict(*response_body, base::JSON_PARSE_RFC)
          : std::nullopt;
  const std::string* status =
      response ? response->FindString("status") : nullptr;
  const std::string* error = response ? response->FindString("errorCode") : nullptr;
  // A stale delivery can never regain authority. Retrying its result would
  // prevent the next holder from issuing any native commands.
  if ((status && *status == "accepted") ||
      (error && (*error == "LEASE_STALE" || *error == "RUNTIME_REPLACED"))) {
    completed_native_commands_.clear();
    completed_native_command_order_.clear();
    active_native_request_id_.clear();
    native_command_execution_in_flight_ = false;
    PollNativeControl();
  }
}

void CloudChromeLoginHandler::OnLogout(bool revoked) {
  if (!revoked) {
    // Keep the existing session and native binding alive when logout fails.
    // Resume lease delivery so the local gate cannot get stuck with an
    // obsolete lease while the UI still reports that the user is signed in.
    if (!paired_channel_token_.empty() && !native_bridge_token_.empty()) {
      native_control_poll_timer_.Start(
          FROM_HERE, kNativeControlPollInterval,
          base::BindRepeating(&CloudChromeLoginHandler::PollNativeControl,
                              weak_factory_.GetWeakPtr()));
      PollNativeControl();
    }
    std::move(sign_out_callback_).Run(false);
    return;
  }
  native_control_poll_timer_.Stop();
  native_control_poll_in_flight_ = false;
  StopAgentControl();
  if (web_ui_ && web_ui_->GetWebContents() && g_browser_process &&
      g_browser_process->GetFeatures()) {
    if (auto* service =
            g_browser_process->GetFeatures()->space_browser_service()) {
      service->ClearProductControlLeaseForLocalSpace(paired_local_space_id_);
    }
  }
  if (g_browser_process && g_browser_process->GetFeatures()) {
    if (auto* service =
            g_browser_process->GetFeatures()->space_browser_service()) {
      service->ReleaseNativeCommandConsumer(paired_local_space_id_,
                                            native_command_consumer_id_);
    }
  }
  native_bridge_token_.clear();
  paired_local_space_id_.clear();
  paired_product_space_id_.clear();
  paired_channel_token_.clear();
  paired_profile_ref_.clear();
  paired_runtime_generation_ = 0;
  native_page_runtime_.reset();
  native_move_sources_.clear();
  native_move_source_order_.clear();
  local_moves_.clear();
  local_move_order_.clear();
  completed_local_move_closes_.clear();
  completed_local_move_close_order_.clear();
  completed_native_commands_.clear();
  completed_native_command_order_.clear();
  active_native_request_id_.clear();
  native_command_poll_in_flight_ = false;
  native_command_execution_in_flight_ = false;
  session_id_.clear();
  subject_id_.clear();
  std::move(sign_out_callback_).Run(true);
}

void CloudChromeLoginHandler::CancelJsonRequests() {
  ++loader_generation_;
  loader_.reset();
  sidebar_list_loader_.reset();
  command_poll_loader_.reset();
  native_command_poll_in_flight_ = false;
  if (list_spaces_callback_) {
    std::move(list_spaces_callback_).Run({});
  }
}

std::unique_ptr<network::SimpleURLLoader>& CloudChromeLoginHandler::LoaderFor(
    JsonRequestKind kind) {
  switch (kind) {
    case JsonRequestKind::kSession:
      return loader_;
    case JsonRequestKind::kSidebarList:
      return sidebar_list_loader_;
    case JsonRequestKind::kCommandPoll:
      // A held command must not delay a human takeover and its native ACK.
      return command_poll_loader_;
  }
}

void CloudChromeLoginHandler::RequestJson(
    std::string method,
    std::string path,
    base::DictValue body,
    int expected_status,
    base::OnceCallback<void(std::optional<std::string>)> callback,
    int alternate_status,
    JsonRequestKind kind) {
  auto& loader = LoaderFor(kind);
  if (loader) {
    std::move(callback).Run(std::nullopt);
    return;
  }
  const uint64_t request_generation = loader_generation_;
  std::string body_json;
  if (method != "GET" && !base::JSONWriter::Write(body, &body_json)) {
    std::move(callback).Run(std::nullopt);
    return;
  }
  const bool native_bridge_request =
      path.starts_with("/product/native-spaces/");
  if (native_bridge_request && native_bridge_token_.empty()) {
    std::move(callback).Run(std::nullopt);
    return;
  }
  auto request = std::make_unique<network::ResourceRequest>();
  request->url = GURL(product_origin_ + path);
  request->redirect_mode = network::mojom::RedirectMode::kError;
  request->credentials_mode = network::mojom::CredentialsMode::kOmit;
  request->method = method;
  if (!session_id_.empty()) {
    request->headers.SetHeader("Authorization", "Bearer " + session_id_);
  }
  if (native_bridge_request) {
    request->headers.SetHeader("x-cloud-chrome-native-bridge",
                               native_bridge_token_);
  }
  if (method != "GET") {
    request->headers.SetHeader("Content-Type", "application/json");
  }
  loader = network::SimpleURLLoader::Create(std::move(request),
                                             kLoginTrafficAnnotation);
  loader->SetAllowHttpErrorResults(true);
  if (method != "GET") {
    loader->AttachStringForUpload(std::move(body_json), "application/json");
  }
  auto factory = web_ui_->GetWebContents()
                     ->GetBrowserContext()
                     ->GetDefaultStoragePartition()
                     ->GetURLLoaderFactoryForBrowserProcess();
  auto* factory_ptr = factory.get();
  loader->DownloadToString(
      factory_ptr,
      base::BindOnce(
          [](base::WeakPtr<CloudChromeLoginHandler> handler,
             uint64_t request_generation, JsonRequestKind kind,
             scoped_refptr<network::SharedURLLoaderFactory> keep_factory,
             int expected_status, int alternate_status,
             base::OnceCallback<void(std::optional<std::string>)> callback,
             std::optional<std::string> body) {
            // A newer request may replace this one after cancellation. Ignore
            // stale callbacks so they cannot reset its loader or alter state.
            if (!handler || handler->loader_generation_ != request_generation) {
              return;
            }
            auto& current_loader = handler->LoaderFor(kind);
            if (!current_loader) {
              return;
            }
            const auto* response = current_loader->ResponseInfo();
            if (!response || !response->headers ||
                (response->headers->response_code() != expected_status &&
                 response->headers->response_code() != alternate_status)) {
              body.reset();
            }
            current_loader.reset();
            std::move(callback).Run(std::move(body));
          },
          weak_factory_.GetWeakPtr(), request_generation, kind, std::move(factory),
          expected_status, alternate_status, std::move(callback)),
      64 * 1024);
}

void CloudChromeLoginHandler::OnLauncherSandbox(
    const cloud_chrome::launcher::SandboxStatus& status) {
  using Kind = cloud_chrome::launcher::SandboxStatus::Kind;
  last_system_id_ = status.install_id;
  // The waitlist message already says what to send the operator.
  message_names_sender_ = status.kind == Kind::kWaitlist;
  if (!sign_in_callback_) {
    return;  // Cancelled meanwhile.
  }
  if (status.kind != Kind::kRunning) {
    last_sign_in_message_ = status.message;
    RejectLogin(status.message);
    return;
  }
  launcher_mode_ = true;
  launcher_worker_origin_ = status.worker_origin;
  launcher_bridge_token_ = status.bridge_token;
  product_origin_ = url::Origin::Create(status.worker_origin).Serialize();
  session_id_ = status.session_token;
  subject_id_ = status.subject_id;
  auto session = mojom::ProductSession::New();
  session->subject_id = subject_id_;
  // The install token does not expire; the page re-checks within a day.
  session->expires_at_ms =
      (base::Time::Now() + base::Hours(24)).InMillisecondsFSinceUnixEpoch();
  session->credential_type = "product-session";
  session->worker_origin = product_origin_;
  std::move(sign_in_callback_).Run(std::move(session));
  ReattachNativeSpace();
}

void CloudChromeLoginHandler::GetAccount(GetAccountCallback callback) {
  auto* account = cloud_chrome::account::CloudAccountService::Get();
  if (!account) {
    std::move(callback).Run(nullptr);
    return;
  }
  account->WhenLoaded(base::BindOnce(
      [](GetAccountCallback callback) {
        auto* account = cloud_chrome::account::CloudAccountService::Get();
        if (!account || !account->signed_in()) {
          std::move(callback).Run(nullptr);
          return;
        }
        std::move(callback).Run(mojom::AccountInfo::New(
            account->email(), account->display_name(), account->linked()));
      },
      std::move(callback)));
}

void CloudChromeLoginHandler::LastSignInMessage(
    LastSignInMessageCallback callback) {
  auto* client = cloud_chrome::launcher::CloudLauncherClient::Get();
  std::move(callback).Run(
      last_sign_in_message_,
      message_names_sender_     ? std::string()
      : !last_system_id_.empty() ? last_system_id_
                                 : (client ? client->install_id() : ""));
}

std::optional<GURL> CloudChromeLoginHandler::CurrentProductOrigin() const {
  if (launcher_mode_) {
    return launcher_worker_origin_;
  }
  return ProductOrigin();
}

std::optional<std::string> CloudChromeLoginHandler::CurrentBridgeToken()
    const {
  if (launcher_mode_) {
    return launcher_bridge_token_;
  }
  return ReadNativeBridgeToken();
}

void CloudChromeLoginHandler::RejectLogin(const std::string& reason) {
  CancelJsonRequests();
  if (!sign_in_callback_) {
    return;
  }
  std::move(sign_in_callback_).Run(nullptr);
}

}  // namespace cloud_chrome::remote
