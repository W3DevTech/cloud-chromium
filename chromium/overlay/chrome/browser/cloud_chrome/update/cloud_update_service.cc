// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/update/cloud_update_service.h"

#include <utility>
#include <vector>

#include "base/base64.h"
#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/path_service.h"
#include "base/rand_util.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_recorder.h"
#include "base/task/thread_pool.h"
#include "build/build_config.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/update/update_public_key.h"
#include "chrome/browser/global_features.h"
#include "components/prefs/pref_registry_simple.h"
#include "components/prefs/pref_service.h"
#include "net/base/load_flags.h"
#include "net/http/http_response_headers.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "services/network/public/mojom/fetch_api.mojom.h"
#include "services/network/public/mojom/url_response_head.mojom.h"

#if BUILDFLAG(IS_MAC)
#include "base/apple/bundle_locations.h"
#endif

namespace cloud_chrome::update {
namespace {

constexpr char kReleaseFileName[] = "cloudchromium-release.json";
constexpr char kLatestDownloadBase[] =
    "https://github.com/W3DevTech/cloud-chromium/releases/latest/download/";
constexpr char kLastCheckPref[] = "cloud_chrome.update.last_check";
constexpr char kAvailableTagPref[] = "cloud_chrome.update.available_tag";

constexpr char kDisableSwitch[] = "disable-cloudchromium-update";
// Test-only: a stand-in for GitHub, its signing key and a release identity.
constexpr char kBaseUrlSwitch[] = "cloudchromium-update-base-url-for-testing";
constexpr char kPublicKeySwitch[] =
    "cloudchromium-update-public-key-for-testing";
constexpr char kReleaseFileSwitch[] =
    "cloudchromium-update-release-file-for-testing";

// Launches that are cloud workers, test guests or automation never update:
// they run the same Linux build as users.
constexpr const char* kWorkerSwitches[] = {
    "disable-background-networking", "headless", "remote-debugging-port",
    "remote-debugging-pipe", "enable-automation", "cloud-chrome-frame",
    "cloud-chrome-native-bridge-token-file",
};

constexpr base::TimeDelta kFirstCheckDelay = base::Minutes(5);
constexpr base::TimeDelta kCheckInterval = base::Hours(5);
constexpr base::TimeDelta kCheckJitter = base::Minutes(30);
constexpr size_t kMaxManifestBytes = 16 * 1024;

constexpr net::NetworkTrafficAnnotationTag kUpdateTrafficAnnotation =
    net::DefineNetworkTrafficAnnotation("cloudchromium_update_check", R"(
        semantics {
          sender: "CloudChromium updates"
          description:
            "Fetches the signed update manifest of the newest CloudChromium "
            "release from GitHub Releases to tell the user about updates."
          trigger:
            "Five minutes after startup, then about every five hours, and "
            "when the user asks to check."
          data: "None. A plain GET for a public file."
          destination: OTHER
          destination_other: "github.com release downloads"
        }
        policy {
          cookies_allowed: NO
          setting:
            "Launch with --disable-cloudchromium-update or "
            "--disable-background-networking."
          policy_exception_justification:
            "CloudChromium development builds have no update policy yet."
        })");

base::FilePath ReleaseFilePath() {
  const base::CommandLine& command_line =
      *base::CommandLine::ForCurrentProcess();
  if (command_line.HasSwitch(kReleaseFileSwitch)) {
    return command_line.GetSwitchValuePath(kReleaseFileSwitch);
  }
#if BUILDFLAG(IS_MAC)
  return base::apple::OuterBundlePath()
      .Append("Contents")
      .Append("Resources")
      .Append(kReleaseFileName);
#else
  base::FilePath exe_dir;
  if (!base::PathService::Get(base::DIR_EXE, &exe_dir)) {
    return base::FilePath();
  }
  return exe_dir.Append(kReleaseFileName);
#endif
}

std::optional<std::string> ReadReleaseFile(base::FilePath path) {
  std::string contents;
  if (path.empty() || !base::ReadFileToStringWithMaxSize(path, &contents,
                                                         4 * 1024)) {
    return std::nullopt;
  }
  return contents;
}

// Why updates are off for this launch, or empty.
std::string OffReason() {
  const base::CommandLine& command_line =
      *base::CommandLine::ForCurrentProcess();
  if (CurrentUpdatePlatform().empty()) {
    return "Updates are not published for this platform.";
  }
  if (command_line.HasSwitch(kDisableSwitch)) {
    return "Turned off with --disable-cloudchromium-update.";
  }
  for (const char* name : kWorkerSwitches) {
    if (command_line.HasSwitch(name)) {
      return std::string("Off for automated launches (--") + name + ").";
    }
  }
  if (command_line.HasSwitch("test-type") &&
      !command_line.HasSwitch(kBaseUrlSwitch)) {
    return "Off in tests.";
  }
  return std::string();
}

}  // namespace

CloudUpdateService::CloudUpdateService()
    : base_url_(kLatestDownloadBase),
      public_key_(kUpdatePublicKey),
      first_check_delay_(kFirstCheckDelay) {
  const base::CommandLine& command_line =
      *base::CommandLine::ForCurrentProcess();
  if (command_line.HasSwitch(kBaseUrlSwitch)) {
    base_url_ = GURL(command_line.GetSwitchValueASCII(kBaseUrlSwitch));
    first_check_delay_ = base::TimeDelta();
  }
  if (command_line.HasSwitch(kPublicKeySwitch)) {
    std::optional<std::vector<uint8_t>> key =
        base::Base64Decode(command_line.GetSwitchValueASCII(kPublicKeySwitch));
    if (key && key->size() == public_key_.size()) {
      std::ranges::copy(*key, public_key_.begin());
    }
  }
}

CloudUpdateService::~CloudUpdateService() = default;

// static
CloudUpdateService* CloudUpdateService::Get() {
  if (!g_browser_process || !g_browser_process->GetFeatures()) {
    return nullptr;
  }
  return g_browser_process->GetFeatures()->cloud_update_service();
}

// static
void CloudUpdateService::RegisterLocalStatePrefs(
    PrefRegistrySimple* registry) {
  registry->RegisterTimePref(kLastCheckPref, base::Time());
  registry->RegisterStringPref(kAvailableTagPref, std::string());
}

void CloudUpdateService::Start() {
  std::string off_reason = OffReason();
  if (!off_reason.empty()) {
    status_.state = State::kOff;
    status_.off_reason = std::move(off_reason);
    return;
  }
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::BEST_EFFORT},
      base::BindOnce(&ReadReleaseFile, ReleaseFilePath()),
      base::BindOnce(&CloudUpdateService::OnIdentityRead,
                     weak_factory_.GetWeakPtr()));
}

void CloudUpdateService::OnIdentityRead(std::optional<std::string> contents) {
  if (contents) {
    identity_ = ReleaseIdentity::Parse(*contents);
  }
  if (!identity_ || identity_->platform != CurrentUpdatePlatform()) {
    identity_.reset();
    status_.state = State::kOff;
    status_.off_reason =
        "This build has no release identity (not installed from a release).";
    Notify();
    return;
  }
  status_.current_tag = identity_->tag.ToString();
  if (PrefService* local_state = g_browser_process->local_state()) {
    status_.last_check = local_state->GetTime(kLastCheckPref);
  }
  Notify();
  ScheduleCheck(first_check_delay_);
}

void CloudUpdateService::ScheduleCheck(base::TimeDelta delay) {
  timer_.Start(FROM_HERE, delay,
               base::BindOnce(&CloudUpdateService::CheckNow,
                              weak_factory_.GetWeakPtr()));
}

void CloudUpdateService::CheckNow() {
  if (!identity_ || status_.state == State::kChecking) {
    return;
  }
  timer_.Stop();
  status_.state = State::kChecking;
  status_.error.clear();
  Notify();
  Fetch(base_url_.Resolve("update-" + std::string(CurrentUpdatePlatform()) +
                          ".json"),
        base::BindOnce(&CloudUpdateService::OnManifestFetched,
                       weak_factory_.GetWeakPtr()));
}

void CloudUpdateService::OnManifestFetched(std::optional<std::string> body) {
  if (!body) {
    Finish(State::kError, "Could not download the update manifest.");
    return;
  }
  Fetch(base_url_.Resolve("update-" + std::string(CurrentUpdatePlatform()) +
                          ".json.sig"),
        base::BindOnce(&CloudUpdateService::OnSignatureFetched,
                       weak_factory_.GetWeakPtr(), std::move(*body)));
}

void CloudUpdateService::OnSignatureFetched(std::string manifest,
                                            std::optional<std::string> body) {
  if (!body) {
    Finish(State::kError, "Could not download the update signature.");
    return;
  }
  base::expected<UpdateManifest, ManifestError> result =
      VerifyUpdateManifest(manifest, *body, public_key_, *identity_);
  if (!result.has_value()) {
    switch (result.error()) {
      case ManifestError::kNotNewer:
        status_.available_tag.clear();
        status_.notes_url = GURL();
        status_.update_required = false;
        Finish(State::kUpToDate, std::string());
        return;
      case ManifestError::kBadSignature:
        Finish(State::kError, "The update manifest's signature is not valid.");
        return;
      case ManifestError::kWrongPlatform:
        Finish(State::kError, "The update manifest is for another platform.");
        return;
      case ManifestError::kUntrustedUrl:
        Finish(State::kError, "The update manifest points outside releases.");
        return;
      case ManifestError::kMalformed:
        Finish(State::kError, "The update manifest is malformed.");
        return;
    }
  }
  status_.available_tag = result->tag.ToString();
  status_.notes_url = GURL(result->notes_url);
  if (!status_.notes_url.is_valid()) {
    status_.notes_url = GURL(std::string(kReleasePagePrefix) +
                             status_.available_tag);
  }
  status_.update_required = IsUpdateRequired(*result, *identity_);
  Finish(State::kUpdateAvailable, std::string());
}

void CloudUpdateService::Fetch(
    const GURL& url,
    base::OnceCallback<void(std::optional<std::string>)> callback) {
  auto request = std::make_unique<network::ResourceRequest>();
  request->url = url;
  request->method = "GET";
  request->credentials_mode = network::mojom::CredentialsMode::kOmit;
  request->load_flags = net::LOAD_DISABLE_CACHE;
  loader_ = network::SimpleURLLoader::Create(std::move(request),
                                             kUpdateTrafficAnnotation);
  loader_->SetTimeoutDuration(base::Seconds(30));
  loader_->SetRetryOptions(
      1, network::SimpleURLLoader::RETRY_ON_NETWORK_CHANGE);
  loader_->DownloadToString(
      g_browser_process->shared_url_loader_factory().get(),
      base::BindOnce(&CloudUpdateService::OnFetchComplete,
                     weak_factory_.GetWeakPtr(), std::move(callback)),
      kMaxManifestBytes);
}

void CloudUpdateService::OnFetchComplete(
    base::OnceCallback<void(std::optional<std::string>)> callback,
    std::optional<std::string> body) {
  int status = -1;
  if (loader_ && loader_->ResponseInfo() && loader_->ResponseInfo()->headers) {
    status = loader_->ResponseInfo()->headers->response_code();
  }
  loader_.reset();
  if (status != 200) {
    body.reset();
  }
  std::move(callback).Run(std::move(body));
}

void CloudUpdateService::Finish(State state, std::string error) {
  if (state == State::kError) {
    // Usage statistics, if the person agreed: the fixed code, not the error.
    analytics::RecordError(analytics::ErrorCode::kUpdateFailed);
  }
  status_.state = state;
  status_.error = std::move(error);
  status_.last_check = base::Time::Now();
  if (PrefService* local_state = g_browser_process->local_state()) {
    local_state->SetTime(kLastCheckPref, status_.last_check);
    local_state->SetString(kAvailableTagPref, status_.available_tag);
  }
  Notify();
  ScheduleCheck(kCheckInterval + base::RandTimeDelta(-kCheckJitter,
                                                     kCheckJitter));
}

void CloudUpdateService::AddObserver(Observer* observer) {
  observers_.AddObserver(observer);
}

void CloudUpdateService::RemoveObserver(Observer* observer) {
  observers_.RemoveObserver(observer);
}

void CloudUpdateService::Notify() {
  for (Observer& observer : observers_) {
    observer.OnUpdateStatusChanged();
  }
}

}  // namespace cloud_chrome::update
