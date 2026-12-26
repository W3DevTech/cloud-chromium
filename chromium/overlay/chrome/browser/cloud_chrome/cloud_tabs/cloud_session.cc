// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_session.h"

#include <cmath>
#include <utility>

#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/strings/strcat.h"
#include "base/task/sequenced_task_runner.h"
#include "base/uuid.h"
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
// Cloud pages that wait to be closed, and how many are asked for at once.
constexpr size_t kMaxClosing = 256;
constexpr size_t kMaxClosesSent = 4;
// Added to a command's time limit for the answer to travel back.
constexpr base::TimeDelta kTransportMargin = base::Seconds(2);
// An own computer whose browser is being started again is asked again.
constexpr base::TimeDelta kReplacedRetry = base::Milliseconds(500);
constexpr base::TimeDelta kReplacedFor = base::Seconds(5);

constexpr net::NetworkTrafficAnnotationTag kTrafficAnnotation =
    net::DefineNetworkTrafficAnnotation("cloudchromium_cloud_tab", R"(
        semantics {
          sender: "CloudChromium cloud tabs"
          description:
            "Opens and follows a tab in this installation's cloud browser, or "
            "on a computer the user paired."
          trigger: "The user moves a tab to the cloud or views a cloud tab."
          data:
            "The install token, the address of the moved tab and the size of "
            "the tab."
          destination: OTHER
          destination_other:
            "This installation's cloud sandbox, or the user's own computer."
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
  std::string bearer;  // What it was last built with.
  bool resent = false;
  bool refreshed = false;
  // It went unanswered once, so it may have been done.
  bool lost = false;
  int connection = 0;  // The connection it was last sent on.
  base::TimeTicks replaced_until;
  // For a state request that an own computer may hold open.
  std::optional<base::ScopedClosureRunner> hold;
  bool not_held = false;
};

struct CloudSession::Loader {
  scoped_refptr<network::SharedURLLoaderFactory> factory;
  std::unique_ptr<network::SimpleURLLoader> loader;
  HttpCallback callback;
};

CloudSession::CloudSession(
    std::unique_ptr<machines::CredentialSource> credentials,
    std::optional<MachineProfile> profile)
    : credentials_(std::move(credentials)), profile_(std::move(profile)) {}

CloudSession::~CloudSession() = default;

network::mojom::NetworkContext* CloudSession::network_context() {
  return credentials_->network_context();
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
  // An own computer that is paired again has the same key, so the same Spaces:
  // the pages still to close are still this browser's.
  if (!own_computer()) {
    space_id_.clear();
    closing_.clear();
  }
}

void CloudSession::Close(const std::string& reason) {
  closed_ = true;
  closed_reason_ = reason;
  ready_ = false;
  retry_timer_.Stop();
  closing_.clear();
  std::map<int, std::unique_ptr<Loader>> loaders;
  loaders.swap(loaders_);
  base::WeakPtr<CloudSession> self = weak_factory_.GetWeakPtr();
  for (auto& [id, loader] : loaders) {
    if (self) {
      std::move(loader->callback).Run(-1, std::string());
    }
  }
  if (self) {
    replaced_timer_.Stop();
    RetryReplaced();  // Each gets the reason.
  }
  if (self) {
    FinishReady(reason);
  }
}

void CloudSession::EnsureReady(ReadyCallback callback) {
  if (closed_) {
    std::move(callback).Run(closed_reason_);
    return;
  }
  // An own computer's bearer ends, also while this computer sleeps.
  if (ready_ && !credentials_->IsCurrent(token_)) {
    ready_ = false;
  }
  if (ready_) {
    std::move(callback).Run(std::string());
    return;
  }
  waiting_.push_back(std::move(callback));
  if (connecting_) {
    return;
  }
  connecting_ = true;
  reauthorized_ = false;
  replaced_until_ = base::TimeTicks::Now() + kReplacedFor;
  Connect();
}

void CloudSession::Connect() {
  credentials_->Get(base::BindOnce(&CloudSession::OnCredentials,
                                   weak_factory_.GetWeakPtr()));
}

void CloudSession::OnCredentials(machines::Credentials credentials) {
  if (closed_) {
    return;
  }
  if (abandoned_) {
    FinishReady(std::string());
    return;
  }
  if (!credentials.error.empty()) {
    FinishReady(credentials.error);
    return;
  }
  worker_origin_ = credentials.origin;
  token_ = credentials.bearer;
  if (!own_computer()) {
    RequestSpaces(/*opened=*/false, /*took_over=*/false);
    return;
  }
  // The computer keeps one Space, with its own sign-ins, for each profile.
  base::DictValue request;
  request.Set("profileId", profile_->id);
  request.Set("name", profile_->name);
  request.Set("color", profile_->color);
  Fetch("/product/profiles", base::WriteJson(request).value_or("{}"),
        base::Seconds(30),
        base::BindOnce(&CloudSession::OnProfile, weak_factory_.GetWeakPtr()));
}

void CloudSession::OnProfile(int status, std::string body) {
  if (abandoned_) {
    FinishReady(std::string());
    return;
  }
  if (status != 200 && ConnectRefused(status, body)) {
    return;
  }
  const std::optional<base::Value> parsed = Parse(body);
  const std::string* id = parsed && parsed->is_dict()
                              ? parsed->GetDict().FindString("spaceId")
                              : nullptr;
  if (status != 200 || !id) {
    FinishReady(base::StrCat({"Could not reach ", credentials_->name(), "."}));
    return;
  }
  space_id_ = *id;
  base::DictValue request;
  request.Set("spaceId", space_id_);
  request.Set("action", "open");
  Fetch("/product/runtime", base::WriteJson(request).value_or("{}"),
        base::Seconds(60),
        base::BindOnce(&CloudSession::OnRuntimeOpened,
                       weak_factory_.GetWeakPtr()));
}

bool CloudSession::ConnectRefused(int status, const std::string& body) {
  if (!own_computer() || closed_) {
    return false;
  }
  const std::optional<base::Value> parsed = Parse(body);
  const std::string* code = parsed && parsed->is_dict()
                                ? parsed->GetDict().FindString("errorCode")
                                : nullptr;
  if (code && *code == "NOT_AUTHORIZED" &&
      !std::exchange(reauthorized_, true)) {
    // It restarted or forgot the session: sign in once more.
    credentials_->Refused(token_);
    Connect();
    return true;
  }
  if (code && *code == "RUNTIME_REPLACED" &&
      base::TimeTicks::Now() < replaced_until_) {
    retry_timer_.Start(FROM_HERE, kReplacedRetry,
                       base::BindOnce(&CloudSession::Connect,
                                      base::Unretained(this)));
    return true;
  }
  if (code && *code == "CALLER_REFUSED") {
    FinishReady(base::StrCat(
        {credentials_->name(),
         " does not accept this computer. Check that both are in the same "
         "Tailscale network."}));
    return true;
  }
  if (status == -1) {
    FinishReady(credentials_->NoAnswerText());
    return true;
  }
  return false;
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
  if (status != 200 && ConnectRefused(status, body)) {
    return;
  }
  const std::string name = credentials_->name();
  std::optional<base::Value> spaces = Parse(body);
  if (status != 200 || !spaces || !spaces->is_list()) {
    FinishReady(own_computer()
                    ? base::StrCat({"Could not reach ", name, "."})
                    : "Could not reach your cloud browser.");
    return;
  }
  // The profile's Space on an own computer. In the cloud the worker's own
  // Space; else the only cloud Space not hosted by a client.
  const base::DictValue* selected = nullptr;
  const base::DictValue* only_cloud = nullptr;
  int cloud_spaces = 0;
  for (const base::Value& value : spaces->GetList()) {
    const base::DictValue* space = value.GetIfDict();
    if (!space) {
      continue;
    }
    if (own_computer()) {
      const std::string* id = space->FindString("id");
      if (id && *id == space_id_) {
        selected = space;
      }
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
    FinishReady(own_computer()
                    ? base::StrCat({name, " has no Space for this tab."})
                    : "Your cloud browser has no Space for this tab.");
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
                   credentials_->NowMs();
  const bool mine = lease && lease->FindBool("heldByYou").value_or(false);
  const bool agent = holder && *holder == "agent";
  if (holder && !agent && mine && live) {
    epoch_ = lease->FindInt("epoch").value_or(0);
    runtime_generation_ = selected->FindInt("runtimeGeneration").value_or(0);
    FinishReady(std::string());
    return;
  }
  const std::string computer = own_computer() ? name : "your cloud browser";
  if (live && (agent || !mine)) {
    FinishReady(agent ? base::StrCat({"An agent is using ", computer,
                                      ". Try again when it finishes."})
                      : base::StrCat({"Someone else is using ", computer, "."}));
    return;
  }
  if (took_over) {
    FinishReady(base::StrCat({"Could not take control of ", computer, "."}));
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
            [](base::WeakPtr<CloudSession> self, int status,
               std::string body) {
              if (self && (status == 200 ||
                           !self->ConnectRefused(status, body))) {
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
  if (status != 200 && ConnectRefused(status, body)) {
    return;
  }
  if (status != 200) {
    FinishReady(own_computer()
                    ? base::StrCat({"Could not start the browser on ",
                                    credentials_->name(), "."})
                    : "Could not start your cloud browser.");
    return;
  }
  RequestSpaces(/*opened=*/true, /*took_over=*/false);
}

void CloudSession::FinishReady(const std::string& result) {
  const bool abandoned = std::exchange(abandoned_, false);
  const std::string error =
      closed_ ? closed_reason_
      : !abandoned ? result
      : own_computer()
          ? base::StrCat({credentials_->name(),
                          " was paired again. Try once more."})
          : "The CloudChromium account changed.";
  retry_timer_.Stop();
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
  // A computer that names pages without end does not fill this browser.
  if (closing_.size() < kMaxClosing && closing_.insert(page_id).second) {
    SendCloses();
  }
}

void CloudSession::SendCloses() {
  std::vector<std::string> pages;
  for (const std::string& page_id : closing_) {
    if (closes_sent_.size() + pages.size() >= kMaxClosesSent) {
      break;
    }
    if (!closes_sent_.contains(page_id)) {
      pages.push_back(page_id);
    }
  }
  for (const std::string& page_id : pages) {
    if (!ready_) {
      return;
    }
    closes_sent_.insert(page_id);
    Command command;
    command.route = "/product/commands";
    command.method = "page.close";
    command.page_id = page_id;
    command.once = true;
    Send(std::move(command),
         base::BindOnce(&CloudSession::OnClosed, weak_factory_.GetWeakPtr(),
                        page_id, connection_));
  }
}

void CloudSession::OnClosed(const std::string& page_id,
                            int connection,
                            Reply reply) {
  closes_sent_.erase(page_id);
  // Any answer from the worker about the page itself settles it; a lost
  // session keeps it for the next one.
  const bool settled =
      ready_ && connection_ == connection && reply.status != -1;
  if (settled) {
    closing_.erase(page_id);
  }
  // Without an answer from this connection, the next one asks again.
  if (ready_ && (settled || connection_ != connection)) {
    SendCloses();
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
  pending->bearer = token_;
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
  base::DictValue params = command.params.Clone();
  if (own_computer() && params.contains("waitMs") && !pending->hold) {
    pending->hold = credentials_->HoldLongPoll();
    pending->not_held = !pending->hold;
    if (pending->not_held) {
      params.Remove("waitMs");
    }
  }
  envelope.Set("params", std::move(params));
  if (command.document_generation) {
    envelope.Set("expectedDocumentGeneration", *command.document_generation);
  }
  envelope.Set("expectedEpoch", epoch_);
  envelope.Set("expectedRuntimeGeneration", runtime_generation_);
  // By the clock of the computer that checks it.
  envelope.Set("deadlineMs", std::floor(credentials_->NowMs() +
                                        command.timeout.InMillisecondsF()));
  pending->body = base::WriteJson(envelope).value_or("{}");
  pending->connection = connection_;
  Transmit(std::move(pending));
}

void CloudSession::Transmit(std::unique_ptr<Pending> pending) {
  const std::string route = pending->command.route;
  const std::string bearer = pending->bearer;
  const std::string body = pending->body;
  const base::TimeDelta timeout = pending->command.timeout + kTransportMargin;
  Fetch(route, bearer, body, timeout,
        base::BindOnce(&CloudSession::OnSent, weak_factory_.GetWeakPtr(),
                       std::move(pending)));
}

void CloudSession::OnSent(std::unique_ptr<Pending> pending,
                          int status,
                          std::string body) {
  Reply reply;
  if (closed_) {
    reply.session_error = closed_reason_;
    std::move(pending->callback).Run(std::move(reply));
    return;
  }
  const bool own = own_computer();
  if (status == -1) {
    pending->lost = own;
    // The same body, which the computer does not run a second time. An own
    // computer remembers that only for the bearer that sent it.
    if (!pending->resent && !pending->command.once &&
        (!own || credentials_->IsCurrent(pending->bearer))) {
      pending->resent = true;
      Transmit(std::move(pending));
      return;
    }
  }
  reply.status = status;
  reply.not_held = pending->not_held;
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
  if (own && code == "DEADLINE_EXCEEDED") {
    credentials_->RefreshClock();
  }
  // An own computer that is starting the Space's browser again says so for a
  // moment.
  if (own && !pending->lost && !pending->command.once &&
      code == "RUNTIME_REPLACED") {
    if (pending->replaced_until.is_null()) {
      pending->replaced_until = base::TimeTicks::Now() + kReplacedFor;
    }
    if (base::TimeTicks::Now() < pending->replaced_until) {
      Invalidate(pending->connection);
      pending->request_id.clear();
      pending->resent = false;
      replaced_.push_back(std::move(pending));
      if (!replaced_timer_.IsRunning()) {
        replaced_timer_.Start(FROM_HERE, kReplacedRetry,
                              base::BindOnce(&CloudSession::RetryReplaced,
                                             base::Unretained(this)));
      }
      return;
    }
  }
  if (!from_worker || status == 401 || code == "LEASE_STALE" ||
      code == "RUNTIME_REPLACED" || not_authorized) {
    Invalidate(pending->connection);
    if (!pending->refreshed && !pending->command.once && !pending->lost) {
      pending->refreshed = true;
      pending->resent = false;
      if (from_worker) {
        // The worker refused this ID and remembers that. Without its answer
        // the ID stays, so a command it did apply is not applied again.
        pending->request_id.clear();
      }
      Retry(std::move(pending));
      return;
    }
  }
  if (own && status == -1) {
    reply.session_error = credentials_->NoAnswerText();
  }
  std::move(pending->callback).Run(std::move(reply));
}

void CloudSession::RetryReplaced() {
  std::vector<std::unique_ptr<Pending>> replaced;
  replaced.swap(replaced_);
  base::WeakPtr<CloudSession> self = weak_factory_.GetWeakPtr();
  for (std::unique_ptr<Pending>& pending : replaced) {
    if (self) {
      Retry(std::move(pending));
    }
  }
}

void CloudSession::Retry(std::unique_ptr<Pending> pending) {
  EnsureReady(base::BindOnce(&CloudSession::SendReady,
                             weak_factory_.GetWeakPtr(), std::move(pending)));
}

void CloudSession::Fetch(const std::string& path,
                         std::optional<std::string> body,
                         base::TimeDelta timeout,
                         HttpCallback callback) {
  Fetch(path, token_, std::move(body), timeout, std::move(callback));
}

void CloudSession::Fetch(const std::string& path,
                         const std::string& bearer,
                         std::optional<std::string> body,
                         base::TimeDelta timeout,
                         HttpCallback callback) {
  auto entry = std::make_unique<Loader>();
  entry->factory = credentials_->loader_factory();
  if (!entry->factory) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(std::move(callback), -1, std::string()));
    return;
  }
  auto request = std::make_unique<network::ResourceRequest>();
  request->url = worker_origin_.Resolve(path);
  request->method = body ? "POST" : "GET";
  request->credentials_mode = network::mojom::CredentialsMode::kOmit;
  request->redirect_mode = network::mojom::RedirectMode::kError;
  request->load_flags = net::LOAD_DISABLE_CACHE;
  request->headers.SetHeader(net::HttpRequestHeaders::kAuthorization,
                             base::StrCat({"Bearer ", bearer}));
  auto loader =
      network::SimpleURLLoader::Create(std::move(request), kTrafficAnnotation);
  loader->SetAllowHttpErrorResults(true);
  loader->SetTimeoutDuration(timeout);
  if (body) {
    loader->AttachStringForUpload(std::move(*body), "application/json");
  }
  network::SimpleURLLoader* raw = loader.get();
  network::SharedURLLoaderFactory* factory = entry->factory.get();
  entry->loader = std::move(loader);
  entry->callback = std::move(callback);
  const int id = ++next_id_;
  loaders_[id] = std::move(entry);
  raw->DownloadToString(
      factory,
      base::BindOnce(&CloudSession::OnFetched, weak_factory_.GetWeakPtr(), id),
      kMaxBodyBytes);
}

void CloudSession::OnFetched(int id, std::optional<std::string> body) {
  auto it = loaders_.find(id);
  if (it == loaders_.end()) {
    return;
  }
  int status = -1;
  const auto* head = it->second->loader->ResponseInfo();
  if (body && head && head->headers) {
    status = head->headers->response_code();
  }
  credentials_->Completed(it->second->loader->NetError());
  HttpCallback callback = std::move(it->second->callback);
  loaders_.erase(it);
  std::move(callback).Run(status, std::move(body).value_or(std::string()));
}

}  // namespace cloud_chrome::cloud_tabs
