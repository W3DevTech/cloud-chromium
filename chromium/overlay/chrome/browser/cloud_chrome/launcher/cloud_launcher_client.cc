// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/launcher/cloud_launcher_client.h"

#include <algorithm>
#include <utility>

#include "base/base64.h"
#include "base/command_line.h"
#include "base/compiler_specific.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/rand_util.h"
#include "base/strings/string_number_conversions.h"
#include "base/json/json_reader.h"
#include "base/strings/string_util.h"
#include "base/uuid.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_recorder.h"
#include "base/values.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/global_features.h"
#include "components/os_crypt/async/browser/os_crypt_async.h"
#include "components/os_crypt/async/common/encryptor.h"
#include "components/prefs/pref_registry_simple.h"
#include "components/prefs/pref_service.h"
#include "content/public/browser/network_service_instance.h"
#include "net/base/net_errors.h"
#include "net/base/network_change_notifier.h"
#include "services/network/public/cpp/network_connection_tracker.h"
#include "net/base/load_flags.h"
#include "net/http/http_request_headers.h"
#include "net/http/http_response_headers.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "services/network/public/mojom/fetch_api.mojom.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "url/origin.h"

namespace cloud_chrome::launcher {
namespace {

constexpr char kDefaultLauncherOrigin[] = "https://cloudchromium.w3dev.app";
constexpr char kInstallIdPref[] = "cloud_chrome.install.id";
constexpr char kInstallTokenPref[] = "cloud_chrome.install.token_encrypted";
// Test-only: a stand-in launcher; worker origins on loopback are then allowed.
constexpr char kLauncherOriginSwitch[] =
    "cloudchromium-launcher-origin-for-testing";
constexpr char kWorkerHostSuffix[] = ".on.boat.dev";

// Waits between failed attempts, in retry units (seconds); the last repeats.
constexpr int kBackoff[] = {1, 2, 4, 8, 15};
constexpr size_t kMaxBodyBytes = 16 * 1024;

constexpr net::NetworkTrafficAnnotationTag kLauncherTrafficAnnotation =
    net::DefineNetworkTrafficAnnotation("cloudchromium_launcher", R"(
        semantics {
          sender: "CloudChromium cloud browsing"
          description:
            "Registers this installation with the CloudChromium launcher and "
            "asks it for this installation's cloud browser sandbox."
          trigger:
            "The user opens the cloud page or moves a tab to the cloud while "
            "Cloud browsing is on in Labs."
          data:
            "A random install token created by the launcher. No browsing "
            "data."
          destination: OTHER
          destination_other: "The CloudChromium launcher at cloudchromium.w3dev.app"
        }
        policy {
          cookies_allowed: NO
          setting: "Turn off Cloud browsing in Settings > Labs."
          policy_exception_justification:
            "CloudChromium development builds have no policy for this yet."
        })");

bool IsRetryableStatus(int status) {
  return status == -1 || status == 408 || status == 425 || status >= 500;
}

// The connection was never made, so the launcher did not see the request.
bool NeverSent(int net_error) {
  switch (net_error) {
    case net::ERR_ADDRESS_UNREACHABLE:
    case net::ERR_CONNECTION_FAILED:
    case net::ERR_CONNECTION_REFUSED:
    case net::ERR_CONNECTION_TIMED_OUT:
    case net::ERR_INTERNET_DISCONNECTED:
    case net::ERR_NAME_NOT_RESOLVED:
    case net::ERR_NAME_RESOLUTION_FAILED:
    case net::ERR_PROXY_CONNECTION_FAILED:
    case net::ERR_TUNNEL_CONNECTION_FAILED:
      return true;
    default:
      return net::IsCertificateError(net_error);
  }
}

bool IsLoopback(const GURL& url) {
  return url.SchemeIs("http") && (url.host() == "127.0.0.1" ||
                                  url.host() == "localhost");
}

// Exact `https://host[:port]` (or loopback for tests): no path or credentials.
bool IsBareOrigin(const GURL& url) {
  return url.is_valid() && !url.has_username() && !url.has_password() &&
         (url.path().empty() || url.path() == "/") && !url.has_query() &&
         !url.has_ref();
}

}  // namespace

CloudLauncherClient::CloudLauncherClient()
    : launcher_origin_(kDefaultLauncherOrigin) {
  const base::CommandLine& command_line =
      *base::CommandLine::ForCurrentProcess();
  if (command_line.HasSwitch(kLauncherOriginSwitch)) {
    GURL origin(command_line.GetSwitchValueASCII(kLauncherOriginSwitch));
    if (IsBareOrigin(origin) &&
        (origin.SchemeIs("https") || IsLoopback(origin))) {
      launcher_origin_ = origin.GetWithEmptyPath();
      test_origins_ = true;
    }
  }
}

CloudLauncherClient::~CloudLauncherClient() = default;

// static
CloudLauncherClient* CloudLauncherClient::Get() {
  if (!g_browser_process || !g_browser_process->GetFeatures()) {
    return nullptr;
  }
  return g_browser_process->GetFeatures()->cloud_launcher_client();
}

// static
void CloudLauncherClient::RegisterLocalStatePrefs(
    PrefRegistrySimple* registry) {
  registry->RegisterStringPref(kInstallIdPref, std::string());
  registry->RegisterStringPref(kInstallTokenPref, std::string());
}

std::string CloudLauncherClient::install_id() const {
  PrefService* local_state = g_browser_process->local_state();
  return local_state ? local_state->GetString(kInstallIdPref) : std::string();
}

bool CloudLauncherClient::IsAllowedWorkerOrigin(const GURL& origin) const {
  if (!IsBareOrigin(origin)) {
    return false;
  }
  if (test_origins_ && IsLoopback(origin)) {
    return true;
  }
  return origin.SchemeIs("https") &&
         base::EndsWith(origin.host(), kWorkerHostSuffix) &&
         origin.host().size() > sizeof(kWorkerHostSuffix) - 1;
}

void CloudLauncherClient::EnsureSandbox(Callback callback) {
  callbacks_.push_back(std::move(callback));
  if (step_ != Step::kIdle) {
    return;  // The running request answers every waiting caller.
  }
  register_only_ = false;
  StartRun();
}

void CloudLauncherClient::EnsureRegistered(RegisteredCallback callback) {
  registered_callbacks_.push_back(std::move(callback));
  if (step_ != Step::kIdle) {
    if (!install_token_.empty() && !install_id().empty()) {
      FlushRegistered(true);  // A sandbox request is already past registration.
    }
    return;  // Otherwise answered once the running request knows the token.
  }
  register_only_ = true;
  StartRun();
}

void CloudLauncherClient::StartRun() {
  reregistered_ = false;
  registration_unsure_ = false;
  failures_ = 0;
  cause_ = Cause::kUnreachable;
  deadline_ = base::TimeTicks::Now() + run_budget_;
  if (encryptor_) {
    Continue();
    return;
  }
  step_ = Step::kLoading;
  g_browser_process->os_crypt_async()->GetInstance(base::BindOnce(
      &CloudLauncherClient::OnEncryptor, weak_factory_.GetWeakPtr()));
}

void CloudLauncherClient::FlushRegistered(bool ok) {
  std::vector<RegisteredCallback> callbacks;
  callbacks.swap(registered_callbacks_);
  for (RegisteredCallback& callback : callbacks) {
    if (ok) {
      std::move(callback).Run(InstallCredentials{install_id(), install_token_});
    } else {
      std::move(callback).Run(std::nullopt);
    }
  }
}

void CloudLauncherClient::OnEncryptor(
    scoped_refptr<os_crypt_async::Encryptor> encryptor) {
  encryptor_ = std::move(encryptor);
  Continue();
}

void CloudLauncherClient::Continue() {
  PrefService* local_state = g_browser_process->local_state();
  if (install_token_.empty() && local_state && encryptor_) {
    const std::string stored = local_state->GetString(kInstallTokenPref);
    std::string ciphertext;
    std::string plaintext;
    if (!stored.empty() && base::Base64Decode(stored, &ciphertext) &&
        encryptor_->DecryptString(ciphertext, &plaintext) &&
        base::StartsWith(plaintext, "cci_")) {
      install_token_ = plaintext;
    }
  }
  if (install_token_.empty() || install_id().empty()) {
    Register();
  } else {
    ContinueWithToken();
  }
}

void CloudLauncherClient::ContinueWithToken() {
  FlushRegistered(true);
  if (callbacks_.empty() && register_only_) {
    step_ = Step::kIdle;
    register_only_ = false;
    return;
  }
  register_only_ = false;
  RequestSandbox();
}

void CloudLauncherClient::Register() {
  step_ = Step::kRegistering;
  if (FailIfOffline()) {
    return;
  }
  // The site serves every route with a trailing slash (Astro
  // trailingSlash: "always"); the bare path is a 308 this client refuses.
  Post("/api/installs/", std::string(),
       base::BindOnce(&CloudLauncherClient::OnRegistered,
                      weak_factory_.GetWeakPtr()));
}

void CloudLauncherClient::OnRegistered(Reply reply) {
  if (reply.status == 429) {
    Fail("The cloud service is not taking new installs today. Try tomorrow.");
    return;
  }
  // Registering is not idempotent and has a daily cap. After a timeout, a
  // dropped connection or a server error the launcher may have made the
  // install already, so that is tried only once more in a run.
  if (IsRetryableStatus(reply.status)) {
    if (reply.maybe_handled && std::exchange(registration_unsure_, true)) {
      FailForCause();
      return;
    }
    Retry(Cause::kUnreachable, reply.retry_after_seconds,
          base::BindOnce(&CloudLauncherClient::Register,
                         weak_factory_.GetWeakPtr()));
    return;
  }
  std::optional<base::DictValue> dict =
      reply.body
          ? base::JSONReader::ReadDict(*reply.body, base::JSON_PARSE_RFC)
          : std::nullopt;
  const std::string* id = dict ? dict->FindString("installId") : nullptr;
  const std::string* token = dict ? dict->FindString("installToken") : nullptr;
  std::string ciphertext;
  if (reply.status != 201 || !id || !token ||
      !base::Uuid::ParseLowercase(*id).is_valid() ||
      !base::StartsWith(*token, "cci_") || !encryptor_ ||
      !encryptor_->EncryptString(*token, &ciphertext)) {
    Fail("Could not register this browser with the cloud service.");
    return;
  }
  if (PrefService* local_state = g_browser_process->local_state()) {
    local_state->SetString(kInstallIdPref, *id);
    local_state->SetString(kInstallTokenPref, base::Base64Encode(ciphertext));
  }
  install_token_ = *token;
  failures_ = 0;
  ContinueWithToken();
}

void CloudLauncherClient::RequestSandbox() {
  step_ = Step::kRequesting;
  if (FailIfOffline()) {
    return;
  }
  Post("/api/sandbox/", install_token_,
       base::BindOnce(&CloudLauncherClient::OnSandbox,
                      weak_factory_.GetWeakPtr()));
}

void CloudLauncherClient::OnSandbox(Reply reply) {
  if (reply.status == 401 && !reregistered_) {
    // The launcher no longer knows this install; start over once.
    reregistered_ = true;
    ClearCredentials();
    Register();
    return;
  }
  auto again = base::BindOnce(&CloudLauncherClient::RequestSandbox,
                              weak_factory_.GetWeakPtr());
  // The body's state counts whatever the status: "busy" arrives as a 503.
  std::optional<base::DictValue> dict =
      reply.body
          ? base::JSONReader::ReadDict(*reply.body, base::JSON_PARSE_RFC)
          : std::nullopt;
  const std::string* state = dict ? dict->FindString("state") : nullptr;
  if (!state) {
    if (IsRetryableStatus(reply.status) || reply.status == 429 ||
        reply.status == 200) {
      Retry(Cause::kUnreachable, reply.retry_after_seconds, std::move(again));
      return;
    }
    Fail("The cloud service refused this request. Try again later.");
    return;
  }
  if (*state == "waitlist") {
    SandboxStatus result;
    result.kind = SandboxStatus::Kind::kWaitlist;
    result.install_id = install_id();
    result.message = WaitlistMessage();
    Finish(std::move(result));
    return;
  }
  if (*state == "running") {
    const std::string* origin = dict->FindString("workerOrigin");
    const std::string* bridge = dict->FindString("nativeBridgeToken");
    const std::string* subject = dict->FindString("subjectId");
    GURL worker_origin(origin ? *origin : std::string());
    if (!origin || !bridge || !subject || bridge->size() < 32 ||
        subject->empty() || !IsAllowedWorkerOrigin(worker_origin)) {
      Fail("The cloud service returned an unexpected sandbox.");
      return;
    }
    SandboxStatus result;
    result.kind = SandboxStatus::Kind::kRunning;
    result.install_id = install_id();
    result.worker_origin = worker_origin.GetWithEmptyPath();
    result.session_token = install_token_;
    result.bridge_token = *bridge;
    result.subject_id = *subject;
    Finish(std::move(result));
    return;
  }
  // starting, busy, stopped: ask again (a POST also starts a stopped one).
  failures_ = 0;
  Retry(*state == "busy" ? Cause::kBusy : Cause::kStarting,
        std::clamp(dict->FindInt("retryAfterSeconds").value_or(2), 1, 30),
        std::move(again));
}

void CloudLauncherClient::Retry(Cause cause,
                                std::optional<int> retry_after_seconds,
                                base::OnceClosure attempt) {
  cause_ = cause;
  base::TimeDelta delay;
  if (retry_after_seconds) {
    delay = retry_unit_ * std::clamp(*retry_after_seconds, 1, 30);
  } else {
    const int step = std::min<int>(failures_++, std::size(kBackoff) - 1);
    // Jitter of 20% either way, so many browsers do not return at once.
    delay = retry_unit_ * UNSAFE_TODO(kBackoff[step]) *
            (0.8 + 0.4 * base::RandDouble());
  }
  if (base::TimeTicks::Now() + delay >= deadline_) {
    FailForCause();
    return;
  }
  retry_timer_.Start(FROM_HERE, delay, std::move(attempt));
}

void CloudLauncherClient::FailForCause() {
  switch (cause_) {
    case Cause::kUnreachable:
      Fail("Could not reach the cloud service. Try again in a moment.");
      return;
    case Cause::kBusy:
      Fail("The cloud service is busy. Try again in a few minutes.");
      return;
    case Cause::kStarting:
      Fail("Your cloud browser is taking too long to start. Try again.");
      return;
  }
}

bool CloudLauncherClient::FailIfOffline() {
  auto type = net::NetworkChangeNotifier::CONNECTION_UNKNOWN;
  // Answers at once when the type is known; an unknown one is not offline.
  if (content::GetNetworkConnectionTracker()->GetConnectionType(
          &type, base::DoNothing()) &&
      type == net::NetworkChangeNotifier::CONNECTION_NONE) {
    Fail("You are offline.");
    return true;
  }
  return false;
}

std::string CloudLauncherClient::WaitlistMessage() const {
  const AccountName account = account_name_callback_
                                  ? account_name_callback_.Run()
                                  : AccountName();
  if (account.name.empty()) {
    return "This browser is waiting for approval. Send its system ID " +
           install_id() + " to the CloudChromium operator.";
  }
  if (account.linked) {
    return "Your account " + account.name +
           " is waiting for approval. Send this email address to the "
           "CloudChromium operator.";
  }
  return "Your account " + account.name +
         " is waiting for approval. Send this email address and the system "
         "ID " +
         install_id() + " to the CloudChromium operator.";
}

void CloudLauncherClient::Post(const std::string& path,
                               const std::string& bearer,
                               ReplyCallback done) {
  auto request = std::make_unique<network::ResourceRequest>();
  request->url = launcher_origin_.Resolve(path);
  request->method = "POST";
  request->credentials_mode = network::mojom::CredentialsMode::kOmit;
  request->redirect_mode = network::mojom::RedirectMode::kError;
  request->load_flags = net::LOAD_DISABLE_CACHE;
  // The launcher checks Origin on POSTs; this request speaks for its own site.
  request->headers.SetHeader(net::HttpRequestHeaders::kOrigin,
                             url::Origin::Create(launcher_origin_).Serialize());
  if (!bearer.empty()) {
    request->headers.SetHeader(net::HttpRequestHeaders::kAuthorization,
                               "Bearer " + bearer);
  }
  loader_ = network::SimpleURLLoader::Create(std::move(request),
                                             kLauncherTrafficAnnotation);
  loader_->AttachStringForUpload("{}", "application/json");
  loader_->SetAllowHttpErrorResults(true);
  loader_->SetTimeoutDuration(std::clamp(deadline_ - base::TimeTicks::Now(),
                                         base::Milliseconds(1),
                                         request_timeout_));
  loader_->DownloadToString(
      g_browser_process->shared_url_loader_factory().get(),
      base::BindOnce(&CloudLauncherClient::OnPostComplete,
                     weak_factory_.GetWeakPtr(), std::move(done)),
      kMaxBodyBytes);
}

void CloudLauncherClient::OnPostComplete(ReplyCallback done,
                                         std::optional<std::string> body) {
  Reply reply;
  const auto* head = loader_->ResponseInfo();
  reply.maybe_handled = head || !NeverSent(loader_->NetError());
  // Headers without a whole body count as no response.
  if (head && head->headers && body) {
    reply.status = head->headers->response_code();
    int seconds = 0;
    if (std::optional<std::string> value =
            head->headers->GetNormalizedHeader("retry-after");
        value && base::StringToInt(*value, &seconds) && seconds > 0) {
      reply.retry_after_seconds = seconds;
    }
  }
  reply.body = std::move(body);
  loader_.reset();
  std::move(done).Run(std::move(reply));
}

void CloudLauncherClient::Fail(std::string message) {
  FlushRegistered(false);
  if (register_only_ && callbacks_.empty()) {
    // Nobody asked for a sandbox, so there is no sandbox status to report.
    step_ = Step::kIdle;
    register_only_ = false;
    return;
  }
  register_only_ = false;
  SandboxStatus result;
  result.kind = SandboxStatus::Kind::kError;
  result.install_id = install_id();
  result.message = std::move(message);
  Finish(std::move(result));
}

void CloudLauncherClient::Finish(SandboxStatus status) {
  step_ = Step::kIdle;
  if (status.kind == SandboxStatus::Kind::kError) {
    // Usage statistics, if the person agreed: the fixed code, not the message.
    analytics::RecordError(analytics::ErrorCode::kCloudSandboxUnavailable);
  }
  last_status_ = status;
  last_status_->session_token.clear();
  last_status_->bridge_token.clear();
  std::vector<Callback> callbacks;
  callbacks.swap(callbacks_);
  for (Callback& callback : callbacks) {
    std::move(callback).Run(status);
  }
}

void CloudLauncherClient::ClearCredentials() {
  install_token_.clear();
  if (PrefService* local_state = g_browser_process->local_state()) {
    local_state->ClearPref(kInstallIdPref);
    local_state->ClearPref(kInstallTokenPref);
  }
}

}  // namespace cloud_chrome::launcher
