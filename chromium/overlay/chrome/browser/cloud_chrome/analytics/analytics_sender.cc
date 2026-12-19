// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/analytics/analytics_sender.h"

#include <optional>
#include <utility>

#include "base/functional/bind.h"
#include "base/time/time.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_allowlist.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_batch.h"
#include "net/base/load_flags.h"
#include "net/http/http_response_headers.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "services/network/public/mojom/fetch_api.mojom.h"
#include "services/network/public/mojom/url_response_head.mojom.h"

namespace cloud_chrome::analytics {
namespace {

constexpr size_t kMaxResponseBytes = 1024;
constexpr base::TimeDelta kTimeout = base::Seconds(15);

constexpr net::NetworkTrafficAnnotationTag kTrafficAnnotation =
    net::DefineNetworkTrafficAnnotation("cloudchromium_usage_statistics", R"(
        semantics {
          sender: "CloudChromium usage statistics"
          description:
            "Sends anonymous usage statistics to the CloudChromium launcher, "
            "which passes them on to its analytics service. Each event is one "
            "of a fixed list (CloudChromium started or updated, a Space was "
            "created, the command bar was used, a tab was moved to the cloud, "
            "an agent task finished or was stopped, you took over from an "
            "agent, or a fixed error code), with the CloudChromium version "
            "and the operating system family. A random identifier made when "
            "you agreed, and not linked to your account or System ID, groups "
            "the events. Web addresses, page titles, searches, names, "
            "prompts, page content, screenshots and error messages are "
            "never part of it."
          trigger:
            "Shortly after startup and a few seconds after one of the listed "
            "things happens, only after you answered yes to the prompt or "
            "turned on Settings > CloudChromium account > Usage statistics."
          data:
            "The event names listed at /privacy/ on the CloudChromium site, "
            "the version, the operating system family and the random "
            "identifier."
          destination: OTHER
          destination_other: "The CloudChromium launcher at cloudchromium.w3dev.app"
        }
        policy {
          cookies_allowed: NO
          setting:
            "Off until you agree. Turn it off in Settings > CloudChromium "
            "account > Usage statistics."
          policy_exception_justification:
            "CloudChromium development builds have no policy for this yet."
        })");

}  // namespace

AnalyticsSender::AnalyticsSender(
    scoped_refptr<network::SharedURLLoaderFactory> factory,
    const GURL& ingest_url)
    : factory_(std::move(factory)),
      url_(IsAllowedIngestUrl(ingest_url) ? ingest_url : GURL()) {}

AnalyticsSender::~AnalyticsSender() = default;

void AnalyticsSender::Send(std::string body, Callback callback) {
  if (!factory_ || !url_.is_valid() || loader_ || body.empty() ||
      body.size() > kMaxBodyBytes) {
    std::move(callback).Run(SendOutcome::kRefused);
    return;
  }
  auto request = std::make_unique<network::ResourceRequest>();
  request->url = url_;
  request->method = "POST";
  request->credentials_mode = network::mojom::CredentialsMode::kOmit;
  request->redirect_mode = network::mojom::RedirectMode::kError;
  request->referrer_policy = net::ReferrerPolicy::NO_REFERRER;
  // credentials_mode kOmit sends and stores no cookie and no auth data.
  request->load_flags = net::LOAD_DISABLE_CACHE | net::LOAD_DO_NOT_SAVE_COOKIES;
  request->headers.SetHeader(kContextHeader, kContextUser);
  loader_ = network::SimpleURLLoader::Create(std::move(request),
                                             kTrafficAnnotation);
  loader_->AttachStringForUpload(std::move(body), "application/json");
  loader_->SetAllowHttpErrorResults(true);
  loader_->SetTimeoutDuration(kTimeout);
  loader_->DownloadToString(
      factory_.get(),
      base::BindOnce(&AnalyticsSender::OnComplete, weak_factory_.GetWeakPtr(),
                     std::move(callback)),
      kMaxResponseBytes);
}

void AnalyticsSender::Cancel() {
  loader_.reset();
  weak_factory_.InvalidateWeakPtrs();
}

void AnalyticsSender::OnComplete(Callback callback,
                                 std::optional<std::string> body) {
  int status = -1;
  if (loader_ && loader_->ResponseInfo() && loader_->ResponseInfo()->headers) {
    status = loader_->ResponseInfo()->headers->response_code();
  }
  loader_.reset();
  SendOutcome outcome = SendOutcome::kFailed;
  if (status >= 200 && status < 300) {
    outcome = SendOutcome::kSent;
  } else if (status == 429) {
    outcome = SendOutcome::kRateLimited;
  } else if (status >= 400 && status < 500) {
    outcome = SendOutcome::kRejected;
  }
  std::move(callback).Run(outcome);
}

}  // namespace cloud_chrome::analytics
