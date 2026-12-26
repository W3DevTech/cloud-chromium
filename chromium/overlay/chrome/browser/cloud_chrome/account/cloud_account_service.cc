// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/account/cloud_account_service.h"

#include <utility>

#include "base/base64.h"
#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/task/single_thread_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/values.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/account/loopback_callback_server.h"
#include "chrome/browser/global_features.h"
#include "components/os_crypt/async/browser/os_crypt_async.h"
#include "components/os_crypt/async/common/encryptor.h"
#include "components/prefs/pref_registry_simple.h"
#include "components/prefs/pref_service.h"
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

namespace cloud_chrome::account {
namespace {

constexpr char kDefaultProductOrigin[] = "https://cloudchromium.w3dev.app";
constexpr char kProductOriginSwitch[] = "cloud-chrome-product-origin";
constexpr char kProductIssuerSwitch[] = "cloud-chrome-product-issuer";

// The session, email and subject, as one OSCrypt-encrypted JSON blob.
constexpr char kSessionPref[] = "cloud_chrome.account.session_encrypted";
// Whether this install is linked to the account. Not secret.
constexpr char kLinkedPref[] = "cloud_chrome.account.linked";

constexpr size_t kMaxBodyBytes = 64 * 1024;

constexpr net::NetworkTrafficAnnotationTag kAccountTrafficAnnotation =
    net::DefineNetworkTrafficAnnotation("cloudchromium_account", R"(
        semantics {
          sender: "CloudChromium account"
          description:
            "Signs the user in to their CloudChromium account with a PKCE "
            "loopback flow, links this installation to the account and "
            "revokes the session on sign-out."
          trigger:
            "The user chooses sign in or sign out, or the browser starts "
            "while this installation is signed in but not yet linked."
          data:
            "An OAuth authorization code, the account session and the "
            "installation's cloud token. No browsing data."
          destination: OTHER
          destination_other: "The CloudChromium service at cloudchromium.w3dev.app"
        }
        policy {
          cookies_allowed: NO
          setting: "Sign-in is optional and only starts on an explicit user action."
          policy_exception_justification:
            "CloudChromium development builds have no policy for this yet."
        })");

bool IsLoopback(const GURL& url) {
  return url.SchemeIs("http") && url.host() == "127.0.0.1" && url.has_port();
}

// The origin named by --cloud-chrome-product-origin, when it is valid.
std::optional<GURL> CustomProductOrigin() {
  const base::CommandLine& command_line =
      *base::CommandLine::ForCurrentProcess();
  if (!command_line.HasSwitch(kProductOriginSwitch)) {
    return std::nullopt;
  }
  const std::string configured =
      command_line.GetSwitchValueASCII(kProductOriginSwitch);
  if (configured.empty() ||
      configured.find_first_of("@\\ \t\r\n?#") != std::string::npos) {
    return std::nullopt;
  }
  const GURL url(configured);
  if (!url.is_valid() || url.has_username() || url.has_password() ||
      url.has_query() || url.has_ref() || url.path() != "/") {
    return std::nullopt;
  }
  if ((url.SchemeIs("https") && url.has_host()) || IsLoopback(url)) {
    return GURL(url::Origin::Create(url).Serialize());
  }
  return std::nullopt;
}

std::optional<GURL> ProductIssuer() {
  const std::string configured =
      base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
          kProductIssuerSwitch);
  if (configured.empty() ||
      configured.find_first_of("@\\ \t\r\n?#") != std::string::npos) {
    return std::nullopt;
  }
  const GURL issuer(configured);
  if (!issuer.is_valid() || !issuer.SchemeIs("https") ||
      issuer.has_username() || issuer.has_password() || issuer.has_query() ||
      issuer.has_ref() || !issuer.has_host()) {
    return std::nullopt;
  }
  return issuer;
}

bool IsIssuerAuthorizationUrl(const GURL& authorization) {
  const auto issuer = ProductIssuer();
  if (!issuer || !authorization.is_valid() ||
      !authorization.SchemeIs("https") || authorization.has_username() ||
      authorization.has_password() || authorization.has_ref() ||
      !authorization.has_query() ||
      url::Origin::Create(*issuer) != url::Origin::Create(authorization)) {
    return false;
  }
  std::string issuer_path(issuer->path());
  if (base::EndsWith(issuer_path, "/", base::CompareCase::SENSITIVE)) {
    issuer_path.pop_back();
  }
  return base::StartsWith(authorization.path(), issuer_path + "/",
                          base::CompareCase::SENSITIVE);
}

std::optional<base::DictValue> ParseDict(
    const std::optional<std::string>& body) {
  if (!body) {
    return std::nullopt;
  }
  return base::JSONReader::ReadDict(*body, base::JSON_PARSE_RFC);
}

std::string ToJson(const base::DictValue& dict) {
  std::string json;
  base::JSONWriter::Write(dict, &json);
  return json;
}

bool IsSuccess(int status) {
  return status >= 200 && status < 300;
}

}  // namespace

CloudAccountService::CloudAccountService() = default;
CloudAccountService::~CloudAccountService() {
  if (callback_cancelled_) {
    callback_cancelled_->store(true);
  }
}

// static
CloudAccountService* CloudAccountService::Get() {
  if (!g_browser_process || !g_browser_process->GetFeatures()) {
    return nullptr;
  }
  return g_browser_process->GetFeatures()->cloud_account_service();
}

// static
void CloudAccountService::RegisterLocalStatePrefs(
    PrefRegistrySimple* registry) {
  registry->RegisterStringPref(kSessionPref, std::string());
  registry->RegisterBooleanPref(kLinkedPref, false);
}

GURL CloudAccountService::product_origin() const {
  if (std::optional<GURL> custom = CustomProductOrigin()) {
    return *custom;
  }
  if (launcher::CloudLauncherClient* client =
          launcher::CloudLauncherClient::Get()) {
    return client->launcher_origin();
  }
  return GURL(kDefaultProductOrigin);
}

bool CloudAccountService::uses_launcher() const {
  return !CustomProductOrigin().has_value();
}

bool CloudAccountService::session_valid() const {
  return !session_token_.empty() && expires_at_ > base::Time::Now();
}

bool CloudAccountService::signed_in() const {
  return linked_ || session_valid();
}

std::string CloudAccountService::display_name() const {
  if (!email_.empty()) {
    return email_;
  }
  return subject_id_.empty() ? "CloudChromium account" : subject_id_;
}

std::string CloudAccountService::LoginPath(const std::string& step) const {
  // The site serves every launcher route with a trailing slash (Astro
  // trailingSlash: "always"); the bare path is a 308 this client refuses.
  return uses_launcher() ? "/api/product/" + step + "/"
                         : "/product/" + step;
}

void CloudAccountService::AddObserver(Observer* observer) {
  observers_.AddObserver(observer);
}

void CloudAccountService::RemoveObserver(Observer* observer) {
  observers_.RemoveObserver(observer);
}

void CloudAccountService::Notify() {
  for (Observer& observer : observers_) {
    observer.OnCloudAccountChanged();
  }
}

void CloudAccountService::BumpGeneration() {
  ++generation_;
  loader_.reset();
  link_in_flight_ = false;
}

// --- Loading and saving the encrypted session ---

void CloudAccountService::Start() {
  if (launcher::CloudLauncherClient* client =
          launcher::CloudLauncherClient::Get()) {
    // The waitlist message names the account the operator has to approve.
    client->SetAccountNameCallback(base::BindRepeating(
        [](base::WeakPtr<CloudAccountService> service) {
          launcher::CloudLauncherClient::AccountName account;
          if (service && service->signed_in()) {
            account.name = service->email();
            account.linked = service->linked();
          }
          return account;
        },
        weak_factory_.GetWeakPtr()));
  }
  if (loading_ || loaded_) {
    return;
  }
  if (!g_browser_process || !g_browser_process->os_crypt_async() ||
      !g_browser_process->local_state()) {
    FinishLoading();
    return;
  }
  loading_ = true;
  g_browser_process->os_crypt_async()->GetInstance(base::BindOnce(
      &CloudAccountService::OnEncryptor, weak_factory_.GetWeakPtr()));
}

void CloudAccountService::OnEncryptor(
    scoped_refptr<os_crypt_async::Encryptor> encryptor) {
  encryptor_ = std::move(encryptor);
  FinishLoading();
}

void CloudAccountService::FinishLoading() {
  loading_ = false;
  PrefService* local_state =
      g_browser_process ? g_browser_process->local_state() : nullptr;
  bool leftover_link = false;
  if (local_state && encryptor_) {
    const std::string stored = local_state->GetString(kSessionPref);
    std::string ciphertext;
    std::string plaintext;
    bool foreign_origin = false;
    bool restored = false;
    if (!stored.empty()) {
      std::optional<base::DictValue> blob;
      if (base::Base64Decode(stored, &ciphertext) &&
          encryptor_->DecryptString(ciphertext, &plaintext)) {
        blob = base::JSONReader::ReadDict(plaintext, base::JSON_PARSE_RFC);
      }
      const std::string* token = blob ? blob->FindString("token") : nullptr;
      const std::string* origin = blob ? blob->FindString("origin") : nullptr;
      const std::string* subject = blob ? blob->FindString("subject") : nullptr;
      const std::string* email = blob ? blob->FindString("email") : nullptr;
      const std::optional<double> expiry =
          blob ? blob->FindDouble("expiresAtMs") : std::nullopt;
      const bool current_origin =
          origin && *origin == url::Origin::Create(product_origin()).Serialize();
      const bool readable = token && !token->empty() && subject &&
                            !subject->empty() && expiry && current_origin;
      if (readable) {
        // An expired session is kept while the install is linked: the link
        // (and the install token) outlive it, and the account stays shown.
        const bool expired = base::Time::FromMillisecondsSinceUnixEpoch(
                                 *expiry) <= base::Time::Now();
        const bool linked = local_state->GetBoolean(kLinkedPref);
        if (!expired || linked) {
          session_token_ = *token;
          subject_id_ = *subject;
          email_ = email ? *email : std::string();
          session_origin_ = *origin;
          expires_at_ = base::Time::FromMillisecondsSinceUnixEpoch(*expiry);
          linked_ = linked;
          restored = true;
        }
      } else if (!current_origin && origin) {
        // Another product origin's session: keep it, but it is not ours.
        foreign_origin = true;
      }
      if (!restored && !foreign_origin) {
        // Unreadable, or expired and never linked: nothing on the server to
        // undo through the session, so forget it.
        local_state->ClearPref(kSessionPref);
      }
    }
    // The saved session could not be read but the install is still linked on
    // the server: unlink it with the install token rather than leave the
    // account's sandbox and tabs reachable from a browser that shows nothing.
    // The flag stays until that succeeds, so a failure is retried next start.
    leftover_link = !restored && !foreign_origin &&
                    local_state->GetBoolean(kLinkedPref) && uses_launcher();
    if (!restored && !foreign_origin && !leftover_link) {
      local_state->ClearPref(kLinkedPref);
    }
  }
  if (leftover_link) {
    linked_ = true;
    forgetting_ = true;
  }
  loaded_ = true;
  // Not from inside the OSCrypt callback that got us here: waiters and
  // observers (tab sync, the launcher client, sync) ask OSCrypt for its
  // instance, which CHECKs if done re-entrantly.
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(&CloudAccountService::OnLoadedDeferred,
                                weak_factory_.GetWeakPtr()));
}

void CloudAccountService::OnLoadedDeferred() {
  std::vector<base::OnceClosure> waiters;
  waiters.swap(load_waiters_);
  for (base::OnceClosure& waiter : waiters) {
    std::move(waiter).Run();
  }
  Notify();
  ResumePendingWork();
}

void CloudAccountService::ResumePendingWork() {
  if (forgetting_) {
    BeginUnlink();
    return;
  }
  Link();
}

void CloudAccountService::WhenLoaded(base::OnceClosure callback) {
  if (loaded_) {
    std::move(callback).Run();
    return;
  }
  load_waiters_.push_back(std::move(callback));
}

bool CloudAccountService::SaveSession() {
  PrefService* local_state =
      g_browser_process ? g_browser_process->local_state() : nullptr;
  if (!local_state || !encryptor_) {
    return false;
  }
  base::DictValue blob;
  blob.Set("origin", session_origin_);
  blob.Set("token", session_token_);
  blob.Set("subject", subject_id_);
  blob.Set("email", email_);
  blob.Set("expiresAtMs", expires_at_.InMillisecondsFSinceUnixEpoch());
  std::string ciphertext;
  if (!encryptor_->EncryptString(ToJson(blob), &ciphertext)) {
    return false;
  }
  local_state->SetString(kSessionPref, base::Base64Encode(ciphertext));
  return true;
}

void CloudAccountService::SaveLinked() {
  if (PrefService* local_state =
          g_browser_process ? g_browser_process->local_state() : nullptr) {
    local_state->SetBoolean(kLinkedPref, linked_);
  }
}

void CloudAccountService::ClearSession() {
  session_token_.clear();
  email_.clear();
  subject_id_.clear();
  session_origin_.clear();
  expires_at_ = base::Time();
  linked_ = false;
  link_error_.clear();
  if (PrefService* local_state =
          g_browser_process ? g_browser_process->local_state() : nullptr) {
    local_state->ClearPref(kSessionPref);
    local_state->ClearPref(kLinkedPref);
  }
}

// --- HTTP ---

void CloudAccountService::Post(const std::string& path,
                               const std::string& bearer,
                               std::string body,
                               PostCallback callback) {
  const GURL origin = product_origin();
  auto request = std::make_unique<network::ResourceRequest>();
  request->url = origin.Resolve(path);
  request->method = "POST";
  request->credentials_mode = network::mojom::CredentialsMode::kOmit;
  request->redirect_mode = network::mojom::RedirectMode::kError;
  request->load_flags = net::LOAD_DISABLE_CACHE;
  if (uses_launcher()) {
    // The launcher checks Origin on POSTs; this request speaks for its site.
    request->headers.SetHeader(net::HttpRequestHeaders::kOrigin,
                               url::Origin::Create(origin).Serialize());
  }
  if (!bearer.empty()) {
    request->headers.SetHeader(net::HttpRequestHeaders::kAuthorization,
                               "Bearer " + bearer);
  }
  loader_ = network::SimpleURLLoader::Create(std::move(request),
                                             kAccountTrafficAnnotation);
  loader_->AttachStringForUpload(std::move(body), "application/json");
  loader_->SetAllowHttpErrorResults(true);
  loader_->SetTimeoutDuration(base::Seconds(30));
  loader_->DownloadToString(
      g_browser_process->shared_url_loader_factory().get(),
      base::BindOnce(&CloudAccountService::OnPostComplete,
                     weak_factory_.GetWeakPtr(), generation_,
                     std::move(callback)),
      kMaxBodyBytes);
}

void CloudAccountService::OnPostComplete(uint64_t generation,
                                         PostCallback callback,
                                         std::optional<std::string> body) {
  if (generation != generation_) {
    return;  // Canceled while in flight.
  }
  int status = -1;
  if (loader_ && loader_->ResponseInfo() && loader_->ResponseInfo()->headers) {
    status = loader_->ResponseInfo()->headers->response_code();
  }
  loader_.reset();
  std::move(callback).Run(std::move(body), status);
}

// --- Sign-in ---

bool CloudAccountService::IsAuthorizationUrl(const GURL& url) const {
  if (!uses_launcher()) {
    return IsIssuerAuthorizationUrl(url);
  }
  // The launcher serves its own sign-in page.
  return url.is_valid() && !url.has_username() && !url.has_password() &&
         !url.has_ref() && url.has_query() &&
         url::Origin::Create(url) == url::Origin::Create(product_origin());
}

void CloudAccountService::SignIn(OpenUrlCallback open_url,
                                 SignInCallback callback) {
  if (!loaded_) {
    WhenLoaded(base::BindOnce(&CloudAccountService::SignIn,
                              weak_factory_.GetWeakPtr(), std::move(open_url),
                              std::move(callback)));
    Start();
    return;
  }
  if (sign_in_callback_) {
    std::move(callback).Run(false, "Sign-in is already in progress.");
    return;
  }
  if (session_valid()) {
    std::move(callback).Run(true, std::string());
    return;
  }
  if (!encryptor_) {
    std::move(callback).Run(false, "Secure storage is not available.");
    return;
  }
  sign_in_callback_ = std::move(callback);
  open_url_ = std::move(open_url);
  ++sign_in_id_;
  callback_cancelled_ = std::make_shared<std::atomic_bool>(false);
  // While a canceled sign-in's waiter still holds the port, its reply
  // (OnCallback) continues this one.
  if (!callback_waiter_running_) {
    ListenForCallback();
  }
}

void CloudAccountService::ListenForCallback() {
  base::ScopedFD listener = CreateCallbackSocket();
  if (!listener.is_valid()) {
    FailSignIn("Could not start the secure loopback callback.");
    return;
  }
  callback_listener_ = std::make_unique<base::ScopedFD>(std::move(listener));
  base::DictValue body;
  body.Set("redirectUri", kLoopbackRedirectUri);
  Post(LoginPath("login/start"), std::string(), ToJson(body),
       base::BindOnce(&CloudAccountService::OnLoginStart,
                      weak_factory_.GetWeakPtr()));
}

void CloudAccountService::OnLoginStart(std::optional<std::string> body,
                                       int status) {
  const std::optional<base::DictValue> response =
      status == 201 ? ParseDict(body) : std::nullopt;
  if (!response) {
    FailSignIn("The CloudChromium service did not start sign-in.");
    return;
  }
  const std::string* authorization_url =
      response->FindString("authorizationUrl");
  const std::string* flow_id = response->FindString("flowId");
  const std::string* state = response->FindString("state");
  const GURL authorization(authorization_url ? *authorization_url
                                             : std::string());
  if (!IsAuthorizationUrl(authorization) || !flow_id || flow_id->empty() ||
      !state || state->empty() || !callback_listener_) {
    FailSignIn("The CloudChromium service returned an invalid sign-in request.");
    return;
  }
  flow_id_ = *flow_id;
  state_ = *state;
  base::ScopedFD server = std::move(*callback_listener_);
  callback_listener_.reset();
  callback_waiter_running_ = true;
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&WaitForCallback, std::move(server), state_,
                     callback_cancelled_),
      base::BindOnce(&CloudAccountService::OnCallback,
                     weak_factory_.GetWeakPtr(), sign_in_id_));
  if (open_url_) {
    std::move(open_url_).Run(authorization);
  }
}

void CloudAccountService::OnCallback(
    uint64_t sign_in_id,
    std::optional<identity::LoginCallback> callback) {
  callback_waiter_running_ = false;
  if (sign_in_id != sign_in_id_ || !sign_in_callback_) {
    // Canceled or replaced, and the port is free again. A sign-in started
    // since then has been waiting for it.
    if (sign_in_callback_) {
      ListenForCallback();
    }
    return;
  }
  if (!callback || callback->state != state_) {
    FailSignIn("Sign-in was canceled or timed out.");
    return;
  }
  if (callback->error) {
    FailSignIn("Sign-in was declined.");
    return;
  }
  base::DictValue body;
  body.Set("flowId", flow_id_);
  body.Set("redirectUri", kLoopbackRedirectUri);
  body.Set("state", callback->state);
  body.Set("code", callback->code);
  if (callback->issuer) {
    body.Set("authorizationResponseIssuer", *callback->issuer);
  }
  Post(LoginPath("login/complete"), std::string(), ToJson(body),
       base::BindOnce(&CloudAccountService::OnLoginComplete,
                      weak_factory_.GetWeakPtr()));
}

void CloudAccountService::OnLoginComplete(std::optional<std::string> body,
                                          int status) {
  const std::optional<base::DictValue> response =
      status == 201 ? ParseDict(body) : std::nullopt;
  const std::string* session_id =
      response ? response->FindString("sessionId") : nullptr;
  const std::string* subject_id =
      response ? response->FindString("subjectId") : nullptr;
  const std::string* email = response ? response->FindString("email") : nullptr;
  const std::optional<double> expiry =
      response ? response->FindDouble("expiresAtMs") : std::nullopt;
  if (!response || !session_id || session_id->empty() || !subject_id ||
      subject_id->empty() || !expiry ||
      base::Time::FromMillisecondsSinceUnixEpoch(*expiry) <=
          base::Time::Now()) {
    FailSignIn("Sign-in could not be completed.");
    return;
  }
  // Signing in again as the account this browser is already linked to keeps
  // the link; another account cannot inherit it (its link then waits for the
  // old one to be released, see OnLinkResponse).
  const bool still_linked = linked_ && subject_id_ == *subject_id;
  session_token_ = *session_id;
  subject_id_ = *subject_id;
  email_ = email ? *email : std::string();
  session_origin_ = url::Origin::Create(product_origin()).Serialize();
  expires_at_ = base::Time::FromMillisecondsSinceUnixEpoch(*expiry);
  linked_ = still_linked;
  conflict_retried_ = false;
  link_error_.clear();
  SaveLinked();
  if (!SaveSession()) {
    ClearSession();
    FailSignIn("The sign-in could not be stored securely.");
    return;
  }
  SignInCallback callback = std::move(sign_in_callback_);
  sign_in_callback_.Reset();
  callback_cancelled_->store(true);
  Notify();
  std::move(callback).Run(true, std::string());
  Link();
}

void CloudAccountService::FailSignIn(const std::string& message) {
  BumpGeneration();
  if (callback_cancelled_) {
    callback_cancelled_->store(true);
  }
  callback_listener_.reset();
  open_url_.Reset();
  if (!sign_in_callback_) {
    return;
  }
  SignInCallback callback = std::move(sign_in_callback_);
  sign_in_callback_.Reset();
  std::move(callback).Run(false, message);
}

void CloudAccountService::CancelSignIn() {
  if (sign_in_callback_) {
    FailSignIn("Sign-in canceled.");
  }
}

// --- Linking this install to the account ---

void CloudAccountService::Link() {
  if (!session_valid() || linked_ || link_in_flight_ || !uses_launcher()) {
    return;
  }
  launcher::CloudLauncherClient* client = launcher::CloudLauncherClient::Get();
  if (!client) {
    return;
  }
  link_in_flight_ = true;
  link_error_.clear();
  client->EnsureRegistered(
      base::BindOnce(&CloudAccountService::OnInstallCredentials,
                     weak_factory_.GetWeakPtr(), generation_));
}

void CloudAccountService::OnInstallCredentials(
    uint64_t generation,
    std::optional<launcher::InstallCredentials> credentials) {
  if (generation != generation_ || !session_valid()) {
    return;
  }
  if (!credentials) {
    link_in_flight_ = false;
    link_error_ = "Could not register this browser with the cloud service.";
    Notify();
    return;
  }
  base::DictValue body;
  body.Set("installToken", credentials->install_token);
  Post("/api/installs/link/", session_token_, ToJson(body),
       base::BindOnce(&CloudAccountService::OnLinkResponse,
                      weak_factory_.GetWeakPtr()));
}

void CloudAccountService::OnLinkResponse(std::optional<std::string> body,
                                         int status) {
  link_in_flight_ = false;
  if (IsSuccess(status)) {
    linked_ = true;
    link_error_.clear();
    SaveLinked();
    if (const std::optional<base::DictValue> response = ParseDict(body)) {
      const std::string* email = response->FindString("email");
      if (email && !email->empty() && *email != email_) {
        email_ = *email;
        SaveSession();
      }
    }
  } else if (status == 401) {
    // The session was revoked or has expired on the server.
    ClearSession();
  } else if (status == 409 && !conflict_retried_) {
    // This install is still linked to another account (it signed in here
    // earlier and its session ran out). Whoever signs in here now takes the
    // install over: release the old link with the install token, then retry.
    conflict_retried_ = true;
    ReleaseConflictingLink();
    return;
  } else if (status == 409) {
    link_error_ =
        "This browser is linked to another CloudChromium account and could "
        "not be released. Sign out, then sign in again.";
  } else {
    link_error_ = status > 0
                      ? "The cloud service could not link this browser "
                        "(HTTP " + base::NumberToString(status) + ")."
                      : "The cloud service did not answer.";
  }
  Notify();
}

void CloudAccountService::ReleaseConflictingLink() {
  launcher::CloudLauncherClient* client = launcher::CloudLauncherClient::Get();
  if (!client) {
    link_in_flight_ = false;
    link_error_ = "This browser is linked to another CloudChromium account.";
    Notify();
    return;
  }
  link_in_flight_ = true;
  client->EnsureRegistered(
      base::BindOnce(&CloudAccountService::OnConflictCredentials,
                     weak_factory_.GetWeakPtr(), generation_));
}

void CloudAccountService::OnConflictCredentials(
    uint64_t generation,
    std::optional<launcher::InstallCredentials> credentials) {
  if (generation != generation_ || !session_valid()) {
    return;
  }
  if (!credentials) {
    link_in_flight_ = false;
    link_error_ = "This browser is linked to another CloudChromium account.";
    Notify();
    return;
  }
  Post("/api/installs/unlink/", credentials->install_token, "{}",
       base::BindOnce(&CloudAccountService::OnConflictReleased,
                      weak_factory_.GetWeakPtr()));
}

void CloudAccountService::OnConflictReleased(std::optional<std::string> body,
                                             int status) {
  link_in_flight_ = false;
  if (IsSuccess(status) || status == 404) {
    Link();
    return;
  }
  link_error_ =
      "This browser is linked to another CloudChromium account and could not "
      "be released.";
  Notify();
}

// --- Sign-out ---

void CloudAccountService::SignOut(SignOutCallback callback) {
  if (!loaded_) {
    WhenLoaded(base::BindOnce(&CloudAccountService::SignOut,
                              weak_factory_.GetWeakPtr(), std::move(callback)));
    Start();
    return;
  }
  CancelSignIn();
  if (!signed_in()) {
    const bool had_leftovers = !session_token_.empty();
    ClearSession();
    if (had_leftovers) {
      Notify();
    }
    std::move(callback).Run(true);
    return;
  }
  sign_out_callbacks_.push_back(std::move(callback));
  if (sign_out_callbacks_.size() > 1 || forgetting_) {
    return;  // The running sign-out answers every caller.
  }
  BumpGeneration();
  // Sync stops now, not when the unlink is answered.
  Notify();
  BeginUnlink();
}

void CloudAccountService::BeginUnlink() {
  launcher::CloudLauncherClient* client = launcher::CloudLauncherClient::Get();
  if (!linked_ || !uses_launcher()) {
    Revoke();
    return;
  }
  if (!client) {
    FinishSignOut(false);  // Still linked: do not forget what we cannot undo.
    return;
  }
  client->EnsureRegistered(
      base::BindOnce(&CloudAccountService::OnUnlinkCredentials,
                     weak_factory_.GetWeakPtr(), generation_));
}

void CloudAccountService::OnUnlinkCredentials(
    uint64_t generation,
    std::optional<launcher::InstallCredentials> credentials) {
  if (generation != generation_) {
    return;
  }
  if (!credentials) {
    FinishSignOut(false);
    return;
  }
  // The install token is this install's own authority to leave the account.
  Post("/api/installs/unlink/", credentials->install_token, "{}",
       base::BindOnce(&CloudAccountService::OnUnlinked,
                      weak_factory_.GetWeakPtr()));
}

void CloudAccountService::OnUnlinked(std::optional<std::string> body,
                                     int status) {
  // 401 and 404 mean the server no longer has the install: nothing to undo.
  if (!IsSuccess(status) && status != 401 && status != 404) {
    FinishSignOut(false);
    return;
  }
  linked_ = false;
  SaveLinked();
  Revoke();
}

void CloudAccountService::Revoke() {
  if (!session_valid()) {
    // Nothing to revoke: it has expired (or was never readable), and the
    // unlink above did not need it.
    ClearSession();
    FinishSignOut(true);
    return;
  }
  Post(LoginPath("logout"), session_token_, "{}",
       base::BindOnce(&CloudAccountService::OnRevoked,
                      weak_factory_.GetWeakPtr()));
}

void CloudAccountService::OnRevoked(std::optional<std::string> body,
                                    int status) {
  const std::optional<base::DictValue> response = ParseDict(body);
  const std::string* result =
      response ? response->FindString("status") : nullptr;
  // 401: already revoked or expired, which is what sign-out wants anyway.
  if (status == 401 || (status == 200 && result && *result == "revoked")) {
    ClearSession();
    FinishSignOut(true);
    return;
  }
  // Keep the session so the user can retry.
  FinishSignOut(false);
}

void CloudAccountService::FinishSignOut(bool success) {
  forgetting_ = false;
  std::vector<SignOutCallback> callbacks;
  callbacks.swap(sign_out_callbacks_);
  Notify();
  for (SignOutCallback& callback : callbacks) {
    std::move(callback).Run(success);
  }
}

}  // namespace cloud_chrome::account
