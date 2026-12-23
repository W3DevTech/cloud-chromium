// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_session.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/strings/strcat.h"
#include "base/uuid.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/launcher/cloud_launcher_client.h"
#include "chrome/browser/global_features.h"
#include "net/base/load_flags.h"
#include "net/http/http_request_headers.h"
#include "net/http/http_response_headers.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "services/network/public/mojom/fetch_api.mojom.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "url/url_constants.h"

namespace cloud_chrome::cloud_tabs {
namespace {

constexpr size_t kMaxBodyBytes = 1024 * 1024;
// Added to a command's time limit for the answer to travel back.
constexpr base::TimeDelta kTransportMargin = base::Seconds(2);

constexpr net::NetworkTrafficAnnotationTag kTrafficAnnotation =
    net::DefineNetworkTrafficAnnotation("cloudchromium_cloud_tab", R"(
        semantics {
          sender: "CloudChromium cloud tabs"
          description:
            "Opens and follows a tab in this installation's cloud browser."
          trigger: "The user moves a tab to the cloud or views a cloud tab."
          data:
            "The install token, the address of the moved tab and the size of "
            "the tab."
          destination: OTHER
          destination_other: "This installation's cloud sandbox."
        }
        policy {
          cookies_allowed: NO
          setting: "Turn off Cloud browsing in Settings > Labs."
          policy_exception_justification:
            "CloudChromium development builds have no policy for this yet."
        })");

std::optional<base::Value> Parse(const std::string& body) {
  return base::JSONReader::Read(body, base::JSON_PARSE_RFC);
}

}  // namespace

CloudSession::Command::Command() = default;
CloudSession::Command::Command(Command&&) = default;
CloudSession::Command& CloudSession::Command::operator=(Command&&) = default;
CloudSession::Command::~Command() = default;

CloudSession::Reply::Reply() = default;
CloudSession::Reply::Reply(Reply&&) = default;
CloudSession::Reply& CloudSession::Reply::operator=(Reply&&) = default;
CloudSession::Reply::~Reply() = default;

bool CloudSession::Reply::applied() const {
  const std::string* value = body.FindString("status");
  return status == 200 && value && *value == "applied";
}

std::string CloudSession::Reply::error_code() const {
  const std::string* value = body.FindString("errorCode");
  return value ? *value : std::string();
}

struct CloudSession::Pending {
  Command command;
  ReplyCallback callback;
  std::string request_id;
  std::string body;  // The envelope, once built.
  bool resent = false;
  bool refreshed = false;
  int connection = 0;  // The connection it was last sent on.
};

CloudSession::CloudSession() = default;
CloudSession::~CloudSession() = default;

// static
CloudSession* CloudSession::Get() {
  if (!g_browser_process || !g_browser_process->GetFeatures()) {
    return nullptr;
  }
  return g_browser_process->GetFeatures()->cloud_session();
}

GURL CloudSession::viewer_socket_url() const {
  if (!ready_) {
    return GURL();
  }
  GURL::Replacements replacements;
  replacements.SetSchemeStr(worker_origin_.SchemeIs(url::kHttpsScheme)
                                ? url::kWssScheme
                                : url::kWsScheme);
  replacements.SetPathStr("/viewer/ws");
  return worker_origin_.ReplaceComponents(replacements);
}

void CloudSession::Reset() {
  ready_ = false;
  abandoned_ = connecting_;
  ++connection_;
  token_.clear();
  space_id_.clear();
  closing_.clear();
}

void CloudSession::EnsureReady(ReadyCallback callback) {
  if (ready_) {
    std::move(callback).Run(std::string());
    return;
  }
  waiting_.push_back(std::move(callback));
  if (connecting_) {
    return;
  }
  connecting_ = true;
  launcher::CloudLauncherClient* client = launcher::CloudLauncherClient::Get();
  if (!client) {
    FinishReady("Cloud browsing is not available.");
    return;
  }
  client->EnsureSandbox(
      base::BindOnce(&CloudSession::OnSandbox, weak_factory_.GetWeakPtr()));
}

void CloudSession::OnSandbox(const launcher::SandboxStatus& status) {
  if (abandoned_) {
    FinishReady(std::string());
    return;
  }
  if (status.kind != launcher::SandboxStatus::Kind::kRunning) {
    FinishReady(status.message);
    return;
  }
  worker_origin_ = status.worker_origin;
  token_ = status.session_token;
  RequestSpaces(/*opened=*/false, /*took_over=*/false);
}

void CloudSession::RequestSpaces(bool opened, bool took_over) {
  Fetch("/product/spaces", std::nullopt, base::Seconds(30),
        base::BindOnce(&CloudSession::OnSpaces, weak_factory_.GetWeakPtr(),
                       opened, took_over));
}

void CloudSession::OnSpaces(bool opened,
                            bool took_over,
                            int status,
                            std::string body) {
  if (abandoned_) {
    FinishReady(std::string());
    return;
  }
  std::optional<base::Value> spaces = Parse(body);
  if (status != 200 || !spaces || !spaces->is_list()) {
    FinishReady("Could not reach your cloud browser.");
    return;
  }
  // The worker's own Space; else the only cloud Space not hosted by a client.
  const base::DictValue* selected = nullptr;
  const base::DictValue* only_cloud = nullptr;
  int cloud_spaces = 0;
  for (const base::Value& value : spaces->GetList()) {
    const base::DictValue* space = value.GetIfDict();
    if (!space) {
      continue;
    }
    if (space->FindBool("isDefault").value_or(false)) {
      selected = space;
    }
    const std::string* location = space->FindString("location");
    if (location && *location == "cloud") {
      only_cloud = space;
      ++cloud_spaces;
    }
  }
  if (!selected && cloud_spaces == 1) {
    selected = only_cloud;
  }
  const std::string* id = selected ? selected->FindString("id") : nullptr;
  if (!id) {
    FinishReady("Your cloud browser has no Space for this tab.");
    return;
  }
  space_id_ = *id;
  if (!opened) {
    // Restores a worker that restarted; safe when it already runs.
    base::DictValue request;
    request.Set("spaceId", space_id_);
    request.Set("action", "open");
    Fetch("/product/runtime", base::WriteJson(request).value_or("{}"),
          base::Seconds(60),
          base::BindOnce(&CloudSession::OnRuntimeOpened,
                         weak_factory_.GetWeakPtr()));
    return;
  }
  const base::DictValue* lease = selected->FindDict("lease");
  const std::string* holder = lease ? lease->FindString("holder") : nullptr;
  const bool live =
      lease && lease->FindDouble("expiresAtMs").value_or(0) >
                   base::Time::Now().InMillisecondsFSinceUnixEpoch();
  const bool mine = lease && lease->FindBool("heldByYou").value_or(false);
  const bool agent = holder && *holder == "agent";
  if (holder && !agent && mine && live) {
    epoch_ = lease->FindInt("epoch").value_or(0);
    runtime_generation_ = selected->FindInt("runtimeGeneration").value_or(0);
    FinishReady(std::string());
    return;
  }
  if (live && (agent || !mine)) {
    FinishReady(agent
                    ? "An agent is using your cloud browser. Try again when it "
                      "finishes."
                    : "Someone else is using your cloud browser.");
    return;
  }
  if (took_over) {
    FinishReady("Could not take control of your cloud browser.");
    return;
  }
  base::DictValue request;
  request.Set("spaceId", space_id_);
  request.Set("operation", "takeover");
  // The worker refuses a takeover that does not name the lease it replaces.
  request.Set("expectedEpoch", lease ? lease->FindInt("epoch").value_or(0) : 0);
  request.Set("expectedRuntimeGeneration",
              selected->FindInt("runtimeGeneration").value_or(0));
  Fetch("/product/control", base::WriteJson(request).value_or("{}"),
        base::Seconds(30),
        base::BindOnce(
            [](base::WeakPtr<CloudSession> self, int, std::string) {
              if (self) {
                self->RequestSpaces(/*opened=*/true, /*took_over=*/true);
              }
            },
            weak_factory_.GetWeakPtr()));
}

void CloudSession::OnRuntimeOpened(int status, std::string body) {
  if (abandoned_) {
    FinishReady(std::string());
    return;
  }
  if (status != 200) {
    FinishReady("Could not start your cloud browser.");
    return;
  }
  RequestSpaces(/*opened=*/true, /*took_over=*/false);
}

void CloudSession::FinishReady(const std::string& result) {
  const std::string error = std::exchange(abandoned_, false)
                                ? "The CloudChromium account changed."
                                : result;
  connecting_ = false;
  ready_ = error.empty();
  connection_ += ready_ ? 1 : 0;
  std::vector<ReadyCallback> waiting;
  waiting.swap(waiting_);
  for (ReadyCallback& callback : waiting) {
    std::move(callback).Run(error);
  }
  SendCloses();
}

void CloudSession::Invalidate(int connection) {
  if (connection == connection_) {
    ready_ = false;
  }
}

void CloudSession::ClosePage(const std::string& page_id) {
  closing_.insert(page_id);
  SendCloses();
}

void CloudSession::SendCloses() {
  const std::set<std::string> pages = closing_;
  for (const std::string& page_id : pages) {
    if (!ready_) {
      return;
    }
    Command command;
    command.route = "/product/commands";
    command.method = "page.close";
    command.page_id = page_id;
    command.once = true;
    Send(std::move(command),
         base::BindOnce(
             [](base::WeakPtr<CloudSession> self, const std::string& page_id,
                int connection, Reply reply) {
               // Any answer from the worker about the page itself settles it;
               // a lost session keeps it for the next one.
               if (self && self->ready_ && self->connection_ == connection &&
                   reply.status != -1) {
                 self->closing_.erase(page_id);
               }
             },
             weak_factory_.GetWeakPtr(), page_id, connection_));
  }
}

void CloudSession::Send(Command command, ReplyCallback callback) {
  auto pending = std::make_unique<Pending>();
  pending->command = std::move(command);
  pending->callback = std::move(callback);
  EnsureReady(base::BindOnce(&CloudSession::SendReady,
                             weak_factory_.GetWeakPtr(), std::move(pending)));
}

void CloudSession::SendReady(std::unique_ptr<Pending> pending,
                             const std::string& error) {
  if (!error.empty()) {
    Reply reply;
    reply.session_error = error;
    std::move(pending->callback).Run(std::move(reply));
    return;
  }
  const Command& command = pending->command;
  base::DictValue envelope;
  envelope.Set("protocolVersion", "v1");
  if (pending->request_id.empty()) {
    pending->request_id = base::Uuid::GenerateRandomV4().AsLowercaseString();
  }
  envelope.Set("requestId", pending->request_id);
  envelope.Set("spaceId", space_id_);
  if (!command.page_id.empty()) {
    envelope.Set("pageId", command.page_id);
  }
  envelope.Set("method", command.method);
  envelope.Set("params", command.params.Clone());
  if (command.document_generation) {
    envelope.Set("expectedDocumentGeneration", *command.document_generation);
  }
  envelope.Set("expectedEpoch", epoch_);
  envelope.Set("expectedRuntimeGeneration", runtime_generation_);
  envelope.Set("deadlineMs",
               static_cast<double>((base::Time::Now() + command.timeout)
                                       .InMillisecondsSinceUnixEpoch()));
  pending->body = base::WriteJson(envelope).value_or("{}");
  pending->connection = connection_;
  Transmit(std::move(pending));
}

void CloudSession::Transmit(std::unique_ptr<Pending> pending) {
  const std::string route = pending->command.route;
  const std::string body = pending->body;
  const base::TimeDelta timeout = pending->command.timeout + kTransportMargin;
  Fetch(route, body, timeout,
        base::BindOnce(&CloudSession::OnSent, weak_factory_.GetWeakPtr(),
                       std::move(pending)));
}

void CloudSession::OnSent(std::unique_ptr<Pending> pending,
                          int status,
                          std::string body) {
  if (status == -1 && !pending->resent && !pending->command.once) {
    pending->resent = true;
    Transmit(std::move(pending));
    return;
  }
  Reply reply;
  reply.status = status;
  std::optional<base::Value> parsed = Parse(body);
  // Anything else is no answer, or a proxy's for a sandbox asleep or gone.
  const bool from_worker = parsed && parsed->is_dict();
  if (from_worker) {
    reply.body = std::move(*parsed).TakeDict();
  }
  const std::string code = reply.error_code();
  // Input can also be refused for what it is about, such as copying from a
  // password field; when it is the session, the next state request finds out.
  const bool not_authorized =
      code == "NOT_AUTHORIZED" && !pending->command.once;
  if (!from_worker || status == 401 || code == "LEASE_STALE" ||
      code == "RUNTIME_REPLACED" || not_authorized) {
    Invalidate(pending->connection);
    if (!pending->refreshed && !pending->command.once) {
      pending->refreshed = true;
      pending->resent = false;
      if (from_worker) {
        // The worker refused this ID and remembers that. Without its answer
        // the ID stays, so a command it did apply is not applied again.
        pending->request_id.clear();
      }
      EnsureReady(base::BindOnce(&CloudSession::SendReady,
                                 weak_factory_.GetWeakPtr(),
                                 std::move(pending)));
      return;
    }
  }
  std::move(pending->callback).Run(std::move(reply));
}

void CloudSession::Fetch(const std::string& path,
                         std::optional<std::string> body,
                         base::TimeDelta timeout,
                         HttpCallback callback) {
  auto request = std::make_unique<network::ResourceRequest>();
  request->url = worker_origin_.Resolve(path);
  request->method = body ? "POST" : "GET";
  request->credentials_mode = network::mojom::CredentialsMode::kOmit;
  request->redirect_mode = network::mojom::RedirectMode::kError;
  request->load_flags = net::LOAD_DISABLE_CACHE;
  request->headers.SetHeader(net::HttpRequestHeaders::kAuthorization,
                             base::StrCat({"Bearer ", token_}));
  auto loader =
      network::SimpleURLLoader::Create(std::move(request), kTrafficAnnotation);
  loader->SetAllowHttpErrorResults(true);
  loader->SetTimeoutDuration(timeout);
  if (body) {
    loader->AttachStringForUpload(std::move(*body), "application/json");
  }
  network::SimpleURLLoader* raw = loader.get();
  const int id = ++next_id_;
  loaders_[id] = std::move(loader);
  raw->DownloadToString(
      g_browser_process->shared_url_loader_factory().get(),
      base::BindOnce(&CloudSession::OnFetched, weak_factory_.GetWeakPtr(), id,
                     std::move(callback)),
      kMaxBodyBytes);
}

void CloudSession::OnFetched(int id,
                             HttpCallback callback,
                             std::optional<std::string> body) {
  int status = -1;
  const auto* head = loaders_[id]->ResponseInfo();
  if (body && head && head->headers) {
    status = head->headers->response_code();
  }
  loaders_.erase(id);
  std::move(callback).Run(status, std::move(body).value_or(std::string()));
}

}  // namespace cloud_chrome::cloud_tabs
